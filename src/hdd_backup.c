/* Streaming PFSAPA v2 codec. The supplied pfsshell.patch defines the
 * container. Free PFS zones are synthesized as zero, never read from disk. */
#include "hdd_backup.h"
#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <malloc.h>
#include <string.h>
#include <zlib.h>

#define SUPER 8192u
#define CHUNK (PFS_BACKUP_CHUNK / 512)
#define APA_PFS 0x0100u
#define MAP_BYTES 4096u
_Static_assert(sizeof(PfsBackupHeader) == 320, "PFSAPA v2 header");

void hddBackupFormatSize(char *out, unsigned capacity, uint64_t bytes)
{
    static const char *const units[] = {"KiB", "MiB", "GiB"};
    if (bytes < 1024) {
        snprintf(out, capacity, "%u %s", (unsigned)bytes, bytes == 1 ? "byte" : "bytes");
        return;
    }
    unsigned unit = bytes >= (1ULL << 30) ? 2 : bytes >= (1ULL << 20) ? 1 : 0;
    unsigned shift = (unit + 1) * 10;
    uint64_t scale = 1ULL << shift;
    unsigned fraction = ((bytes & (scale - 1)) * 100 + scale / 2) >> shift;
    uint64_t whole = (bytes >> shift) + fraction / 100;
    /* Carry rounding across a unit boundary, e.g. 1024.00 KiB becomes 1.00 MiB. */
    if (whole == 1024 && unit < 2) {
        whole = 1;
        unit++;
    }
    snprintf(out, capacity, "%llu.%02u %s", (unsigned long long)whole, fraction % 100, units[unit]);
}

int pfsBackupNameValid(const char *name)
{
    if (!name || !*name || *name == ' ' || !strcmp(name, "__mbr") ||
        !strcmp(name, ".") || !strcmp(name, "..")) return 0;
    for (unsigned i = 0; name[i]; i++)
        if (i >= 32 || (unsigned char)name[i] < 32 || name[i] == 127 || strchr(",:/\\", name[i])) return 0;
    return 1;
}

static int validLayout(const PfsBackup *b)
{
    const PfsBackupHeader *h = &b->header;
    const uint32_t *main = b->apa[0];
    uint64_t total = 0;
    if (!h->count || h->count > PFS_BACKUP_SLICES || h->name[32] ||
        !pfsBackupNameValid(h->name) || memcmp(main + 4, h->name, 32) ||
        main[19] != h->count - 1) return 0;
    for (unsigned i = 0; i < h->count; i++) {
        const uint32_t *a = b->apa[i];
        uint32_t sum = 0, size = h->sectors[i];
        for (unsigned k = 1; k < 256; k++) sum += a[k];
        total += size;
        if (size < 16384 || size > (32u << 21) || (size & (size - 1)) ||
            total > UINT32_MAX || !a[16] || a[16] % size || a[16] > UINT32_MAX - (size - 1) ||
            sum != a[0] || a[1] != 0x00415041 || a[17] != size ||
            a[18] != (APA_PFS | (i ? 0x10000u : 0))) return 0;
        if (i && (a[22] != main[16] || a[23] != i || a[19] ||
                  main[128 + 2 * (i - 1)] != a[16] || main[129 + 2 * (i - 1)] != size)) return 0;
        for (unsigned k = 0; k < i; k++)
            if (a[16] < (uint64_t)b->apa[k][16] + h->sectors[k] &&
                b->apa[k][16] < (uint64_t)a[16] + size) return 0;
    }
    return 1;
}

typedef struct {
    uint32_t zone, log, logs, root;
} Super;

static int readSuper(Super *s, const void *buf, const PfsBackupHeader *h)
{
    const uint32_t *p = buf;
    uint32_t bytes = p[4];
    if (p[0] != 0x50465300 || p[1] > 3 || (p[3] & 1) || bytes < 2048 ||
        bytes > 131072 || (bytes & (bytes - 1)) || p[5] != h->count - 1 ||
        (p[7] & 65535) || (p[9] & 65535)) return -EINVAL;
    s->zone = bytes / 512;
    s->log = p[6];
    s->logs = p[7] >> 16;
    s->root = p[8];
    unsigned zones = h->sectors[0] / s->zone;
    if (!s->logs || s->log >= zones || s->logs > zones - s->log ||
        s->log <= SUPER / s->zone || s->root < s->log + s->logs || s->root >= zones)
        return -EINVAL;
    return 0;
}

static int checkJournal(const uint32_t *p)
{
    uint32_t sum = 0;
    for (unsigned i = 2; i < 256; i++) sum += p[i];
    return p[0] == 0x5046534c && p[1] == (sum << 16) ? 0 : -EINVAL;
}

static unsigned totalMiB(const PfsBackupHeader *h)
{
    unsigned n = 0;
    for (unsigned i = 0; i < h->count; i++) n += h->sectors[i] / CHUNK;
    return n;
}

/* Cache at most 32K zone bits, independent of the partition size. Read
 * contiguous allocated runs only. A v2 chunk starts two sectors into a
 * slice, so a zone can straddle two chunks. With no output buffer, return
 * the number of occupied sectors in this chunk without reading their data. */
typedef struct {
    unsigned first, base, sectors;
    unsigned char *bits;
} Bitmap;

static int fillChunk(PfsBackupIO *io, const Super *s, unsigned slice, Bitmap *map,
                     unsigned start, unsigned count, unsigned char *buf)
{
    unsigned end = start + count, run = 0, filled = start, occupied = 0;
    for (unsigned at = start; at < end;) {
        unsigned zone = at / s->zone;
        if (zone - map->first >= MAP_BYTES * 8) {
            map->first = zone & ~(MAP_BYTES * 8 - 1);
            unsigned off = map->first / 4096;
            if (off >= map->sectors) return -EINVAL;
            unsigned n = map->sectors - off;
            if (n > MAP_BYTES / 512) n = MAP_BYTES / 512;
            int ret = io->disk(io->ctx, slice, map->base + off, map->bits, n);
            if (ret < 0) return ret;
        }
        unsigned bit = zone - map->first;
        int used = map->bits[bit / 8] & (1u << (bit & 7));
        unsigned next = (zone + 1) * s->zone;
        if (next > end) next = end;
        if (!used) {
            if (zone * s->zone < map->base + map->sectors ||
                (!slice && ((zone >= s->log && zone < s->log + s->logs) || zone == s->root)))
                return -EINVAL;
        } else if (!buf) {
            occupied += next - at;
        } else if (!run) run = at;
        if (run && (!used || next == end)) {
            if (run > filled) memset(buf + (filled - start) * 512, 0, (run - filled) * 512);
            filled = used ? next : at;
            int ret = io->disk(io->ctx, slice, run, buf + (run - start) * 512, filled - run);
            if (ret < 0) return ret;
            run = 0;
        }
        at = next;
    }
    if (!buf) return occupied;
    /* Avoid touching a MiB of EE RAM per completely free chunk. */
    if (filled == start) return 0;
    if (filled < end) memset(buf + (filled - start) * 512, 0, (end - filled) * 512);
    return 1;
}

static int transfer(PfsBackup *b, PfsBackupIO *io, void *buf, unsigned bytes, uint64_t limit)
{
    if (b->bytes > limit || bytes > limit - b->bytes) return -EFBIG;
    int ret = io->stream ? io->stream(io->ctx, buf, bytes) : 0;
    if (!ret) b->bytes += bytes;
    return ret;
}

static int payload(PfsBackup *b, PfsBackupIO *io, unsigned char *buf, int save, uint64_t limit,
                   uint64_t *usedBytes)
{
    PfsBackupHeader *h = &b->header;
    Super s = {0};
    unsigned done = 0, total = totalMiB(h);
    int ret;
    if (usedBytes) *usedBytes = h->count * 1024u;
    /* Includes the APA headers and the zones omitted from the file. */
    if (io->progress) io->progress(io->ctx, 0, total);
    if (save) {
        if ((ret = io->disk(io->ctx, 0, SUPER, buf, 1)) < 0 ||
            (ret = readSuper(&s, buf, h)) < 0 ||
            (ret = io->disk(io->ctx, 0, s.log * s.zone, buf, 2)) < 0 ||
            (ret = checkJournal((uint32_t *)buf)) < 0) return ret;
    }
    uint32_t zero_tail = 0, zero_full = 0;
    if (!usedBytes) {
        memset(buf, 0, PFS_BACKUP_CHUNK);
        /* Every supported extent ends with a chunk short by its APA header. */
        zero_tail = crc32(0, buf, PFS_BACKUP_CHUNK - 1024);
        zero_full = crc32(zero_tail, buf, 1024);
    }
    for (unsigned i = 0; i < h->count; i++) {
        Bitmap map = {.bits = usedBytes ? buf : buf + PFS_BACKUP_CHUNK};
        if (save) {
            map.first = UINT32_MAX / 2;
            map.base = s.zone + (i ? 0 : SUPER);
            map.sectors = (h->sectors[i] / s.zone + 4095) / 4096;
            if (map.base + map.sectors > h->sectors[i]) return -EINVAL;
        }
        for (unsigned at = 2; at < h->sectors[i];) {
            unsigned n = h->sectors[i] - at;
            if (n > CHUNK) n = CHUNK;
            unsigned bytes = n * 512;
            uint32_t zero_crc = n == CHUNK ? zero_full : zero_tail;
            uint32_t record[2];
            if (save) {
                ret = fillChunk(io, &s, i, &map, at, n, usedBytes ? NULL : buf);
                if (ret < 0) return ret;
                if (usedBytes) {
                    /* Any occupied chunk could be nonzero. The actual encoder
                     * can omit more chunks, but cannot exceed this bound. */
                    *usedBytes += (uint64_t)ret * 512;
                    b->bytes += sizeof(record) + (ret ? bytes : 0);
                    at += n;
                    if (io->progress) io->progress(io->ctx, ++done, total);
                    continue;
                }
                record[0] = ret && (buf[0] || memcmp(buf, buf + 1, bytes - 1));
                record[1] = record[0] ? crc32(0, buf, bytes) : zero_crc;
            }
            ret = transfer(b, io, record, sizeof(record), limit);
            if (ret < 0) return ret;
            if (record[0] > 1) return -EINVAL;
            b->manifest = crc32(b->manifest, (unsigned char *)record, sizeof(record));
            if (record[0]) {
                ret = transfer(b, io, buf, bytes, limit);
                if (ret < 0) return ret;
            }
            if (!save) {
                if (record[1] != (record[0] ? crc32(0, buf, bytes) : zero_crc)) return -EINVAL;
                if (!record[0] && io->disk) memset(buf, 0, bytes);
                if (!i && at <= SUPER && SUPER < at + n) {
                    if (!record[0]) return -EINVAL;
                    ret = readSuper(&s, buf + (SUPER - at) * 512, h);
                    if (ret < 0) return ret;
                }
                unsigned log = s.log * s.zone;
                if (!i && log && at <= log && log < at + n &&
                    (!record[0] || checkJournal((uint32_t *)(buf + (log - at) * 512)) < 0)) return -EINVAL;
                if (io->disk && (ret = io->disk(io->ctx, i, at, buf, n)) < 0) return ret;
            }
            at += n;
            if (io->progress) io->progress(io->ctx, ++done, total);
        }
    }
    char end[8] = "PFSAPEND";
    ret = transfer(b, io, end, 8, limit);
    if (ret < 0) return ret;
    return memcmp(end, "PFSAPEND", 8) ? -EINVAL : 0;
}

static int process(PfsBackup *b, PfsBackupIO *io, int save, uint64_t limit,
                   const HddBackupJob *verified, uint64_t *usedBytes)
{
    PfsBackupHeader *h = &b->header;
    if (save) {
        h->apa_crc = crc32(0, (unsigned char *)b->apa, h->count * 1024);
        h->crc = crc32(0, (unsigned char *)h, offsetof(PfsBackupHeader, crc));
    }
    int ret = transfer(b, io, h, sizeof(*h), limit);
    if (ret < 0) return ret;
    if (memcmp(h->magic, "PFSAPA\r\n", 8) || h->version != 2 || !h->count ||
        h->count > PFS_BACKUP_SLICES || h->crc != crc32(0, (unsigned char *)h, offsetof(PfsBackupHeader, crc)) ||
        (verified && memcmp(h, &verified->layout, sizeof(*h)))) return -EINVAL;
    ret = transfer(b, io, b->apa, h->count * 1024, limit);
    if (ret < 0) return ret;
    if (h->apa_crc != crc32(0, (unsigned char *)b->apa, h->count * 1024) || !validLayout(b))
        return -EINVAL;
    /* fileXio splits unaligned buffers into non-sector reads/writes. */
    unsigned char *buf = memalign(64, usedBytes ? MAP_BYTES : PFS_BACKUP_CHUNK + MAP_BYTES);
    if (!buf) return -ENOMEM;
    ret = payload(b, io, buf, save, limit, usedBytes);
    free(buf);
    if (ret >= 0 && verified && (b->manifest != verified->manifest || b->bytes != verified->bytes))
        return -EINVAL;
    return ret;
}

static int saveImage(PfsBackup *b, PfsBackupIO *io, const char *name, unsigned count,
                     const uint32_t *sizes, uint64_t limit, uint64_t *usedBytes)
{
    if (!count || count > PFS_BACKUP_SLICES || !pfsBackupNameValid(name)) return -EINVAL;
    memset(b, 0, sizeof(*b));
    PfsBackupHeader *h = &b->header;
    memcpy(h->magic, "PFSAPA\r\n", 8);
    h->version = 2;
    h->count = count;
    strcpy(h->name, name);
    for (unsigned i = 0; i < count; i++) {
        h->sectors[i] = sizes[i];
        int ret = io->disk(io->ctx, i, 0, b->apa[i], 2);
        if (ret < 0) return ret;
    }
    return process(b, io, 1, limit, NULL, usedBytes);
}

int pfsBackupEstimate(PfsBackup *b, PfsBackupIO *io, const char *name, unsigned count,
                      const uint32_t *sizes, uint64_t *used)
{
    if (!used || io->stream) return -EINVAL;
    return saveImage(b, io, name, count, sizes, UINT64_MAX, used);
}

int pfsBackupSave(PfsBackup *b, PfsBackupIO *io, const char *name, unsigned count,
                  const uint32_t *sizes, uint64_t limit)
{
    return saveImage(b, io, name, count, sizes, limit, NULL);
}

int pfsBackupLoad(PfsBackup *b, PfsBackupIO *io, const HddBackupJob *verified)
{
    if (io->disk && !verified) return -EINVAL;
    memset(b, 0, sizeof(*b));
    return process(b, io, 0, UINT64_MAX, verified, NULL);
}
