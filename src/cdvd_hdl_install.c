#include "launchelf.h"
#include "cdvd_rip.h"
#include "hdd_format.h"
#include "hdd_game_io.h"

#define HDL_METADATA_OFFSET (0x101000 - 8 * 512)

static const char *const extent_sizes[] = {"128M", "256M", "512M", "1G", "2G", "4G", "8G"};

static int getHdlExtent(int fd, unsigned index, unsigned remaining, RipHdlExtent *extent)
{
    int lba = fileXioIoctl2(fd, HIOCGETPARTSTART, &index, sizeof(index), NULL, 0);
    int size = fileXioIoctl2(fd, HIOCGETSIZE, &index, sizeof(index), NULL, 0);
    unsigned skip = index ? RIP_HDL_SUB_SKIP : RIP_HDL_MAIN_SKIP;
    if (lba < 0) return lba;
    if (size <= (int)skip || (lba & 255) || !lba) return -EIO;
    extent->lba = lba + skip;
    extent->sectors = ((unsigned)size - skip) / 4;
    if (extent->sectors > remaining) extent->sectors = remaining;
    return 0;
}

static int allocateHdlExtent(int fd, const char *pending, unsigned remaining, int maximum)
{
    int ret = -ENOSPC;
    unsigned skip = fd < 0 ? RIP_HDL_MAIN_SKIP : RIP_HDL_SUB_SKIP;
    for (int i = sizeof(extent_sizes) / sizeof(extent_sizes[0]) - 1; i >= 0; i--) {
        unsigned size = 262144u << i;
        if (size > (unsigned)maximum || (i && remaining * 4 + skip < size)) continue;
        ret = hddCheckAllocation(size);
        if (ret >= 0) {
            if (fd < 0) {
                char create[64];
                snprintf(create, sizeof(create), "%s,,,%s,HDL", pending, extent_sizes[i]);
                ret = fileXioOpen(create, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_EXCL, 0);
            } else {
                const char *label = extent_sizes[i];
                ret = fileXioIoctl2(fd, HIOCADDSUB, (void *)label, strlen(label) + 1, NULL, 0);
            }
        }
        if (ret != -ENOSPC) return ret;
    }
    return ret;
}

int ripInstallHdl(const RipLayout *layout, int dvd, const char *title, const char *id,
                  const char *name, RipHdlCopy copy, void *context,
                  const volatile int *cancel, int *cleanup)
{
    RipHdlExtent extents[65];
    unsigned remaining = layout->sectors, count = 0, lba = 0;
    uint8_t header[1024] __attribute__((aligned(64)));
    char pending[40], final[40];
    iox_stat_t stat;
    int maximum, ret, fd;
    *cleanup = 0;
    if (*cancel) return -ECANCELED;

    snprintf(final, sizeof(final), "hdd0:%s", name);
    snprintf(pending, sizeof(pending), "hdd0:LS.HDL.%s", id);
    ret = fileXioGetStat(final, &stat);
    if (ret != -ENOENT) return ret < 0 ? ret : -EEXIST;
    maximum = fileXioDevctl("hdd0:", HDIOC_MAXSECTOR, NULL, 0, NULL, 0);
    if (maximum < 0) return maximum;
    fd = allocateHdlExtent(-1, pending, remaining, maximum);
    if (fd < 0) return fd;

    do {
        if (*cancel) { ret = -ECANCELED; break; }
        if (count) {
            ret = allocateHdlExtent(fd, pending, remaining, maximum);
            if (ret < 0) break;
        }
        ret = getHdlExtent(fd, count, remaining, &extents[count]);
        if (ret < 0) break;
        remaining -= extents[count++].sectors;
    } while (remaining && count < 65);
    if (ret >= 0 && remaining) ret = -ENOSPC;
    if (ret >= 0) ret = ripHdlHeader(header, layout, dvd, title, id, extents, count);

    /* The regular APA file view starts at physical sector eight. Write
     * metadata before selecting the payload-only write view of the handle. */
    if (ret >= 0 && fileXioLseek(fd, HDL_METADATA_OFFSET, SEEK_SET) != HDL_METADATA_OFFSET) ret = -EIO;
    if (ret >= 0 && fileXioWrite(fd, header, sizeof(header)) != sizeof(header)) ret = -EIO;
    for (unsigned i = 0; ret >= 0 && i < count; i++) {
        ret = fileXioIoctl2(fd, HDD_IOC_HDL_DATA, &i, sizeof(i), NULL, 0);
        if (ret >= 0) ret = copy(context, fd, lba, extents[i].sectors);
        lba += extents[i].sectors;
    }
    if (ret >= 0) ret = fileXioIoctl2(fd, HIOCFLUSH, NULL, 0, NULL, 0);
    int closed = fileXioClose(fd);
    if (ret >= 0) ret = closed;
    if (ret >= 0) ret = *cancel ? -ECANCELED : fileXioRename(pending, final);
    if (ret < 0) *cleanup = fileXioRemove(pending);
    return ret;
}
