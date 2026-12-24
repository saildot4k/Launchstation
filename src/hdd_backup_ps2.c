#include "dash_internal.h"
#include <malloc.h>
#include "hdd_backup.h"
#include "hdd_format.h"
#include "hdd_game_io.h"
#include "filer_shared.h"
#include "filer_size_cache.h"

typedef struct {
    int archive, partition, saving;
    const char *status;
    const PfsBackup *writing;
    uint64_t measured;
} Transfer;

/* Only file devices that can coexist with the internal HDD stack. */
int hddBackupDevice(const char *path)
{
    static const char *const devices[] = {"usb", "mass", "ata", "mx4sio", "mmce", "host", "udpfs"};
    if (!path) return 0;
    for (unsigned i = 0; i < sizeof(devices) / sizeof(*devices); i++) {
        size_t n = strlen(devices[i]);
        if (strncmp(path, devices[i], n)) continue;
        n += strspn(path + n, "0123456789");
        if (path[n] == ':') return 2;
    }
    return 0;
}

static int network(const char *path)
{
    return !strncmp(path, "host", 4) || !strncmp(path, "udpfs", 5);
}

static void progress(void *ctx, unsigned done, unsigned total)
{
    Transfer *t = ctx;
    if (!t->writing) {
        dashWorkerStatus(t->status, done, total);
        return;
    }
    /* Publish the byte label and chunk counters together under the worker's
     * status lock. Never read the worker's 64-bit counters on the UI thread. */
    char current[32], size[32], label[96];
    hddBackupFormatSize(current, sizeof(current), t->writing->bytes);
    if (t->measured) {
        hddBackupFormatSize(size, sizeof(size), t->measured);
        snprintf(label, sizeof(label), "Backup size: %s / %s", current, size);
    } else {
        snprintf(label, sizeof(label), "Backup size: %s", current);
    }
    dashWorkerStatus(label, done, total);
}

static int stream(void *ctx, void *buf, unsigned bytes)
{
    Transfer *t = ctx;
    unsigned char *p = buf;
    while (bytes) {
        unsigned n = bytes > 65536 ? 65536 : bytes;
        int r = t->saving ? genWrite(t->archive, p, n) : genRead(t->archive, p, n);
        if (r < 0) return r;
        if (!r || (unsigned)r > n) return t->saving ? -EIO : -EINVAL;
        bytes -= r;
        p += r;
    }
    return 0;
}

/* A cursor is bound to one open APA handle. fileXio can split requests,
 * so never rely on the EE and IOP transfer sizes being identical. */
static int disk(void *ctx, unsigned slice, uint32_t sector, void *buf, unsigned count)
{
    Transfer *t = ctx;
    HddPfsCursor pos = {slice, sector};
    int fd = t->partition;
    int ret = fileXioIoctl2(fd, HDD_IOC_PFS_CURSOR, &pos, sizeof(pos), NULL, 0);
    if (ret < 0) return ret;
    unsigned char *p = buf;
    while (count) {
        unsigned n = (count > 128 ? 128 : count) * 512;
        ret = t->saving ? fileXioRead(fd, p, n) : fileXioWrite(fd, p, n);
        if (ret < 0) return ret;
        if (!ret || (ret & 511) || (unsigned)ret > n) return -EIO;
        p += ret;
        count -= ret / 512;
    }
    return 0;
}

static int absent(const char *path)
{
    iox_stat_t stat;
    int r = genGetStat(path, &stat);
    if (r >= 0) return -EEXIST;
    if (r == -ENOENT) return 0;
    if (!network(path) && strncmp(path, "mmce", 4)) return r;
    /* Some remote drivers lack stat. Still require exclusive creation. */
    int fd = genOpen(path, FIO_O_RDONLY);
    if (fd >= 0) { genClose(fd); return -EEXIST; }
    char probe[MAX_PATH];
    strcpy(probe, path);
    fd = genDopen(probe);
    if (fd >= 0) { genDclose(fd); return -EEXIST; }
    return 0;
}

static int save(HddBackupJob *job, const char *path, PfsBackup *b, Transfer *t, int estimate)
{
    uint32_t sizes[PFS_BACKUP_SLICES];
    char temp[MAX_PATH], dev[40];
    int ret = absent(path);
    if (ret < 0) return ret;
    snprintf(dev, sizeof(dev), "hdd0:%s", job->name);
    int fd = fileXioOpen(dev, FIO_O_RDONLY, 0);
    if (fd < 0) return fd;
    t->partition = fd;
    int subs = fileXioIoctl2(fd, HIOCNSUB, NULL, 0, NULL, 0);
    if (subs < 0 || subs >= PFS_BACKUP_SLICES) return -EINVAL;
    uint64_t maximum = sizeof(b->header) + 8;
    for (unsigned i = 0; i <= (unsigned)subs; i++) {
        int size = fileXioIoctl2(fd, HIOCGETSIZE, &i, sizeof(i), NULL, 0);
        if (size <= 0) return -EIO;
        sizes[i] = size;
        maximum += (uint64_t)size * 512 + (size / 2048) * 8;
        if (!i && (uint32_t)fileXioIoctl2(fd, HIOCGETPARTSTART, &i, sizeof(i), NULL, 0) != job->source_lba)
            return -ESTALE;
    }
    uint64_t limit = job->large || network(path) ? UINT64_MAX : UINT32_MAX;
    PfsBackupIO io = {t, NULL, disk, progress};
    if (estimate) {
        t->status = "Reading allocation map";
        ret = pfsBackupEstimate(b, &io, job->name, subs + 1, sizes, &job->used);
        if (ret >= 0) {
            job->bytes = b->bytes;
            job->mib = 0;
            for (int i = 0; i <= subs; i++) job->mib += sizes[i] / 2048;
        }
        return ret;
    }
    /* For large sources on FAT32 measure the encoded file before creating
     * anything. Even a large partition can have a very small backup. */
    if (maximum > limit) {
        t->status = "Checking backup size";
        ret = pfsBackupSave(b, &io, job->name, subs + 1, sizes, limit);
        if (ret < 0) return ret;
        t->measured = b->bytes;
    }
    const char *out = path;
    if (!network(path)) {
        if (snprintf(temp, sizeof(temp), "%s.%08X.tmp", path, (unsigned)Timer()) >= 510)
            return -ENAMETOOLONG;
        ret = absent(temp);
        if (ret < 0) return ret;
        out = temp;
    }
    t->archive = genOpen(out, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_EXCL);
    if (t->archive < 0) return t->archive;
    t->writing = b;
    io.stream = stream;
    ret = pfsBackupSave(b, &io, job->name, subs + 1, sizes, limit);
    int closed = genClose(t->archive);
    if (ret >= 0) ret = closed;
    if (ret >= 0 && out != path) ret = genRenameNoReplace(out, path);
    if (ret < 0) {
        if (out != temp) strcpy(temp, out);
        job->cleanup = genRemove(temp);
    }
    job->bytes = b->bytes;
    filerSizeCacheInvalidate(path);
    return ret;
}

static int canRestore(const HddBackupJob *job)
{
    char path[40];
    iox_stat_t stat;
    snprintf(path, sizeof(path), "hdd0:%s", job->name);
    int ret = fileXioGetStat(path, &stat);
    if (ret >= 0) return -EEXIST;
    return ret == -ENOENT ? 0 : ret;
}

static int createSlices(HddBackupJob *job, Transfer *t, const PfsBackupHeader *h)
{
    char spec[80], size[12];
    int maximum = fileXioDevctl("hdd0:", HDIOC_MAXSECTOR, NULL, 0, NULL, 0);
    if (maximum <= 0) return -EIO;
    for (unsigned i = 0; i < h->count; i++)
        if (h->sectors[i] > (unsigned)maximum) return -EFBIG;
    snprintf(job->pending, sizeof(job->pending), "hdd0:LS.PFS.%08X", (unsigned)Timer());
    if (!strcmp(job->pending + 5, job->name)) return -EEXIST;
    for (unsigned i = 0; i < h->count; i++) {
        int ret = hddCheckAllocation(h->sectors[i]);
        if (ret < 0) return ret;
        unsigned mb = h->sectors[i] / 2048;
        if (mb >= 1024) snprintf(size, sizeof(size), "%uG", mb / 1024);
        else snprintf(size, sizeof(size), "%uM", mb);
        if (!i) {
            snprintf(spec, sizeof(spec), "%s,,,%s,PFS", job->pending, size);
            t->partition = fileXioOpen(spec, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_EXCL, 0);
            if (t->partition < 0) return t->partition;
            job->changed = 1;
        } else {
            ret = fileXioIoctl2(t->partition, HIOCADDSUB, size, strlen(size) + 1, NULL, 0);
            if (ret < 0) return ret;
        }
        if ((uint32_t)fileXioIoctl2(t->partition, HIOCGETSIZE, &i, sizeof(i), NULL, 0) != h->sectors[i])
            return -EIO;
    }
    return 0;
}

static int publish(Transfer *t, const PfsBackup *b)
{
    HddPfsCommit request;
    int ret = fileXioIoctl2(t->partition, HIOCFLUSH, NULL, 0, NULL, 0);
    if (ret < 0) return ret;
    for (unsigned i = b->header.count; i-- > 0;) {
        request.slice = i;
        memcpy(request.header, b->apa[i], sizeof(request.header));
        ret = fileXioIoctl2(t->partition, HDD_IOC_PFS_COMMIT, &request, sizeof(request), NULL, 0);
        if (ret < 0) return ret;
    }
    return 0;
}

static int load(HddBackupJob *job, const char *path, PfsBackup *b, Transfer *t, int restore)
{
    t->archive = genOpen(path, FIO_O_RDONLY);
    if (t->archive < 0) return t->archive;
    int ret = 0;
    if (restore) ret = canRestore(job);
    if (ret >= 0 && restore) ret = createSlices(job, t, &job->layout);
    t->status = restore ? "Written" : "Verified";
    PfsBackupIO io = {t, stream, restore ? disk : NULL, progress};
    if (ret >= 0) ret = pfsBackupLoad(b, &io, restore ? job : NULL);
    unsigned char trailing;
    if (ret >= 0 && genRead(t->archive, &trailing, 1) != 0) ret = -EINVAL;
    int closed = genClose(t->archive);
    if (ret >= 0 && closed < 0) ret = closed;
    if (ret < 0) return ret;
    if (restore) return publish(t, b);
    strcpy(job->name, b->header.name);
    job->bytes = b->bytes;
    job->slices = b->header.count;
    job->layout = b->header;
    job->manifest = b->manifest;
    job->mib = 0;
    for (unsigned i = 0; i < job->slices; i++) job->mib += b->header.sectors[i] / 2048;
    return canRestore(job);
}

int hddBackupRun(HddBackupJob *job, int action, const char *path)
{
    if (!hddBackupDevice(path) || strlen(path) >= 510) return -EINVAL;
    Transfer t = {.archive = -1, .partition = -1,
                  .saving = action == HDD_BACKUP_SAVE || action == HDD_BACKUP_ESTIMATE};
    PfsBackup *b = memalign(64, sizeof(*b));
    if (!b) return -ENOMEM;
    int ret;
    if (t.saving) ret = save(job, path, b, &t, action == HDD_BACKUP_ESTIMATE);
    else ret = load(job, path, b, &t, action == HDD_BACKUP_RESTORE);
    if (t.partition >= 0) {
        int closed = fileXioClose(t.partition);
        if (ret < 0 && job->changed && ret != -EINPROGRESS) job->cleanup = fileXioRemove(job->pending);
        if (ret >= 0 && closed < 0) ret = closed;
    }
    free(b);
    return ret;
}
