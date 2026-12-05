#include "launchelf.h"
#include "hdd_install_overlay.h"
#include <zlib.h>

#define BLOCK_SECTORS 8u
#define BLOCK_BYTES (BLOCK_SECTORS * 512u)
#define DATA_PATH HDD_INSTALL_UPDATE_STAGE "/EXT2.DAT"
#define INDEX_PATH HDD_INSTALL_UPDATE_STAGE "/EXT2.IDX"
#define INDEX_TEMP HDD_INSTALL_UPDATE_STAGE "/EXT2.NEW"

/* The index is only published once every block and the index itself are on
 * disk. It is retained until the resulting filesystems have been flushed. */
typedef struct {
    char magic[8];
    uint32_t disk_serial, count, data_crc, index_crc;
    uint32_t start[HDD_INSTALL_LINUX_PARTITIONS], sectors[HDD_INSTALL_LINUX_PARTITIONS];
} OverlayHeader;
typedef struct { uint32_t lba, slot; } OverlayEntry;

struct HddInstallOverlay {
    HddInstall *install;
    const HddFormatIo *disk;
    int fd;
    uint32_t count;
    uint32_t *map[HDD_INSTALL_LINUX_PARTITIONS];
};

static int transfer(int fd, void *data, unsigned size, int writing)
{
    unsigned char *p = data;
    while (size) {
        int n = writing ? genWrite(fd, p, size) : genRead(fd, p, size);
        if (n <= 0 || (unsigned)n > size) return n < 0 ? n : -EIO;
        p += n;
        size -= n;
    }
    return 0;
}

static int seekBlock(int fd, uint32_t slot)
{
    s64 pos = (s64)slot * BLOCK_BYTES;
    return genLseek(fd, pos, SEEK_SET) == pos ? 0 : -EIO;
}

static int extent(const HddInstall *in, uint32_t lba)
{
    if (lba % BLOCK_SECTORS) return -1;
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
        uint32_t start = in->linux[i].start, sectors = in->linux[i].sectors;
        if (sectors > 8192 && lba >= start + 8192 && lba - start <= sectors - BLOCK_SECTORS) return i;
    }
    return -1;
}

static int overlayIo(void *context, uint32_t lba, unsigned count, void *data, int writing)
{
    HddInstallOverlay *o = context;
    unsigned char *p = data;
    int volume = extent(o->install, lba);
    if (!count || count % BLOCK_SECTORS || volume < 0 ||
        count > o->install->linux[volume].sectors - (lba - o->install->linux[volume].start)) return -EINVAL;
    uint32_t block = (lba - o->install->linux[volume].start - 8192) / BLOCK_SECTORS;
    uint32_t *slots = o->map[volume] + block;
    for (unsigned offset = 0; offset < count;) {
        unsigned pos = offset / BLOCK_SECTORS, run = 1;
        unsigned remaining = (count - offset) / BLOCK_SECTORS;
        if (writing && !slots[pos]) {
            while (run < remaining && !slots[pos + run]) run++;
            for (unsigned i = 0; i < run; i++) slots[pos + i] = ++o->count;
        } else {
            unsigned first = slots[pos];
            while (run < remaining && slots[pos + run] == (first ? first + run : 0)) run++;
        }
        unsigned sectors = run * BLOCK_SECTORS;
        int ret;
        if (slots[pos]) {
            ret = seekBlock(o->fd, slots[pos] - 1);
            if (ret >= 0) ret = transfer(o->fd, p, run * BLOCK_BYTES, writing);
        } else ret = o->disk->read(o->disk->context, lba + offset, sectors, p);
        if (ret < 0) return ret;
        offset += sectors;
        p += run * BLOCK_BYTES;
    }
    return 0;
}

static int overlayRead(void *context, uint32_t lba, unsigned count, void *data)
{ return overlayIo(context, lba, count, data, 0); }
static int overlayWrite(void *context, uint32_t lba, unsigned count, const void *data)
{ return overlayIo(context, lba, count, (void *)data, 1); }
static int overlayFlush(void *context)
{ (void)context; return 0; }

void hddInstallOverlayFree(HddInstallOverlay *o)
{
    if (!o) return;
    if (o->fd >= 0 && !hddInstallRecoveryFault()) genClose(o->fd);
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) free(o->map[i]);
    free(o);
}

int hddInstallOverlayOpen(HddInstallOverlay **out, HddInstall *in,
                          const HddFormatIo *disk, HddFormatIo *io)
{
    HddInstallOverlay *o = calloc(1, sizeof(*o));
    if (!o) return -ENOMEM;
    o->fd = -1;
    o->install = in;
    o->disk = disk;
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
        if (!in->linux[i].sectors) continue;
        o->map[i] = calloc((in->linux[i].sectors - 8192) / BLOCK_SECTORS, sizeof(uint32_t));
        if (!o->map[i]) { hddInstallOverlayFree(o); return -ENOMEM; }
    }
    int ret = genOpen(DATA_PATH, FIO_O_RDWR | FIO_O_CREAT | FIO_O_TRUNC);
    if (ret < 0) { hddInstallOverlayFree(o); return ret; }
    o->fd = ret;
    *io = (HddFormatIo){o, overlayRead, overlayWrite, NULL, overlayFlush, NULL, NULL};
    *out = o;
    return 0;
}

static int dataCrc(int fd, uint32_t count, uint32_t *crc)
{
    unsigned char *buffer = malloc(32768);
    if (!buffer) return -ENOMEM;
    int ret = seekBlock(fd, 0);
    *crc = 0;
    for (uint32_t done = 0; ret >= 0 && done < count;) {
        unsigned blocks = count - done > 8 ? 8 : count - done;
        ret = transfer(fd, buffer, blocks * BLOCK_BYTES, 0);
        if (ret >= 0) *crc = crc32(*crc, buffer, blocks * BLOCK_BYTES);
        done += blocks;
    }
    free(buffer);
    return ret;
}

int hddInstallOverlaySeal(HddInstallOverlay *o)
{
    OverlayHeader header = {.magic = "LSEXT2", .disk_serial = o->install->update_serial, .count = o->count};
    int ret = genClose(o->fd);
    o->fd = -1;
    if (ret < 0 || !o->count) return ret;
    int data = genOpen(DATA_PATH, FIO_O_RDONLY);
    if (data < 0) return data;
    hddInstallStatus("Checking staged PSBBN filesystems", 0, 0);
    ret = dataCrc(data, o->count, &header.data_crc);
    int closed = hddInstallRecoveryFault() ? HDD_INSTALL_ATA_TIMEOUT : genClose(data);
    if (ret >= 0) ret = closed;
    if (ret < 0) return ret;
    OverlayEntry *entries = malloc((size_t)o->count * sizeof(*entries));
    if (!entries) return -ENOMEM;
    uint32_t next = 0;
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
        header.start[i] = o->install->linux[i].start;
        header.sectors[i] = o->install->linux[i].sectors;
        if (!o->map[i]) continue;
        for (uint32_t b = 0; b < (header.sectors[i] - 8192) / BLOCK_SECTORS; b++) {
            if (!o->map[i][b]) continue;
            entries[next++] = (OverlayEntry){header.start[i] + 8192 + b * BLOCK_SECTORS, o->map[i][b] - 1};
        }
    }
    unsigned size = next * sizeof(*entries);
    header.index_crc = crc32(0, (const void *)entries, size);
    int index = genOpen(INDEX_TEMP, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_TRUNC);
    ret = index < 0 ? index : transfer(index, &header, sizeof(header), 1);
    if (ret >= 0) ret = transfer(index, entries, size, 1);
    free(entries);
    if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
    if (index >= 0) { closed = genClose(index); if (ret >= 0) ret = closed; }
    if (ret >= 0) ret = o->disk->flush(o->disk->context);
    if (ret >= 0) ret = fileXioRename(INDEX_TEMP, INDEX_PATH);
    return ret < 0 ? ret : o->disk->flush(o->disk->context);
}

static int isPrimarySuperblock(const HddInstall *in, uint32_t lba)
{
    int volume = extent(in, lba);
    return volume >= 0 && lba == in->linux[volume].start + 8192;
}

/* Keep a replay in progress visibly dirty until its metadata and data have
 * reached the disk. Primary superblocks are committed after the other blocks. */
static int markDirty(const HddInstall *in, const HddFormatIo *disk, const OverlayEntry *entries,
                     uint32_t count, unsigned char *buffer)
{
    for (uint32_t i = 0; i < count; i++) {
        uint32_t lba = entries[i].lba;
        if (!isPrimarySuperblock(in, lba)) continue;
        int ret = disk->read(disk->context, lba, BLOCK_SECTORS, buffer);
        if (ret < 0) return ret;
        if (buffer[1080] != 0x53 || buffer[1081] != 0xef) return -EIO;
        buffer[1082] = 2;
        buffer[1083] = 0;
        ret = disk->write(disk->context, lba, BLOCK_SECTORS, buffer);
        if (ret < 0) return ret;
    }
    return disk->flush(disk->context);
}

int hddInstallOverlayReplay(HddInstall *in, const HddFormatIo *disk)
{
    OverlayHeader header;
    OverlayEntry *entries = NULL;
    unsigned char *buffer = NULL;
    int index = genOpen(INDEX_PATH, FIO_O_RDONLY), data = -1, ret;
    if (index == -ENOENT || index == -4 || index == -5) return 0; /* FatFs */
    if (index < 0) return index;
    ret = transfer(index, &header, sizeof(header), 0);
    if (ret < 0) goto done;
    if (memcmp(header.magic, "LSEXT2\0", 8) || header.disk_serial != in->update_serial) { ret = -EINVAL; goto done; }
    uint32_t maximum = 0;
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
        if (header.start[i] != in->linux[i].start || header.sectors[i] != in->linux[i].sectors) { ret = -EINVAL; goto done; }
        if (header.sectors[i]) maximum += (header.sectors[i] - 8192) / BLOCK_SECTORS;
    }
    if (!header.count || header.count > maximum) { ret = -EINVAL; goto done; }
    unsigned size = header.count * sizeof(*entries);
    entries = malloc(size);
    buffer = malloc(32768);
    if (!entries || !buffer) { ret = -ENOMEM; goto done; }
    ret = transfer(index, entries, size, 0);
    if (ret < 0) goto done;
    if (crc32(0, (const void *)entries, size) != header.index_crc) { ret = -EIO; goto done; }
    for (uint32_t i = 0; i < header.count; i++) {
        if (extent(in, entries[i].lba) < 0 || entries[i].slot >= header.count) { ret = -EINVAL; goto done; }
    }
    data = genOpen(DATA_PATH, FIO_O_RDONLY);
    if (data < 0) { ret = data; goto done; }
    if (genLseek(data, 0, SEEK_END) != (s64)header.count * BLOCK_BYTES) { ret = -EIO; goto done; }
    uint32_t crc;
    ret = dataCrc(data, header.count, &crc);
    if (ret < 0 || crc != header.data_crc) { if (ret >= 0) ret = -EIO; goto done; }

    ret = markDirty(in, disk, entries, header.count, buffer);
    if (ret < 0) goto done;
    hddInstallStatus("Writing PSBBN filesystems", 0, header.count);
    for (uint32_t i = 0; i < header.count;) {
        if (isPrimarySuperblock(in, entries[i].lba)) { i++; continue; }
        unsigned run = 1;
        while (run < 8 && i + run < header.count && entries[i + run].slot == entries[i].slot + run &&
               entries[i + run].lba == entries[i].lba + run * BLOCK_SECTORS &&
               !isPrimarySuperblock(in, entries[i + run].lba)) run++;
        ret = seekBlock(data, entries[i].slot);
        if (ret >= 0) ret = transfer(data, buffer, run * BLOCK_BYTES, 0);
        if (ret >= 0) ret = disk->write(disk->context, entries[i].lba, run * BLOCK_SECTORS, buffer);
        if (ret < 0) goto done;
        i += run;
        if (i % 128 < run) hddInstallProgress("Writing PSBBN filesystems", i, header.count);
    }
    ret = disk->flush(disk->context);
    for (uint32_t i = 0; ret >= 0 && i < header.count; i++) {
        uint32_t lba = entries[i].lba;
        if (!isPrimarySuperblock(in, lba)) continue;
        ret = seekBlock(data, entries[i].slot);
        if (ret >= 0) ret = transfer(data, buffer, BLOCK_BYTES, 0);
        if (ret >= 0) ret = disk->write(disk->context, lba, BLOCK_SECTORS, buffer);
    }
    if (ret >= 0) ret = disk->flush(disk->context);
done:
    free(buffer);
    free(entries);
    if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
    if (data >= 0) { int closed = genClose(data); if (ret >= 0) ret = closed; }
    { int closed = genClose(index); if (ret >= 0) ret = closed; }
    if (ret >= 0) ret = genRemove(INDEX_PATH);
    if (ret >= 0) ret = disk->flush(disk->context);
    if (ret >= 0) genRemove(DATA_PATH);
    return ret;
}
