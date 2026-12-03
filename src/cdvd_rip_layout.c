#include "cdvd_rip.h"

#include <errno.h>
#include <string.h>

static unsigned bcd(unsigned value)
{
    return (value / 10 << 4) | (value % 10);
}

static int fromBcd(unsigned value)
{
    if ((value >> 4) >= 10 || (value & 15) >= 10) return -1;
    return (value >> 4) * 10 + (value & 15);
}

static void writeMsf(uint8_t *out, uint32_t frames)
{
    out[0] = bcd(frames / 4500);
    out[1] = bcd(frames / 75 % 60);
    out[2] = bcd(frames % 75);
}

static int readMsf(const uint8_t *in)
{
    int m = fromBcd(in[0]), s = fromBcd(in[1]), f = fromBcd(in[2]);
    if (m < 0 || s < 0 || s >= 60 || f < 0 || f >= 75) return -1;
    return (m * 60 + s) * 75 + f - 150;
}

static void put32(uint8_t *out, uint32_t value)
{
    for (unsigned i = 0; i < 4; i++) out[i] = value >> (i * 8);
}

int ripParseCdToc(const uint8_t toc[1024], RipLayout *layout)
{
    int count = fromBcd(toc[17]), end = readMsf(toc + 27);
    if (toc[2] != 0xa0 || toc[12] != 0xa1 || toc[22] != 0xa2 || toc[7] != 1 ||
        count < 1 || count > RIP_MAX_TRACKS || end <= 16)
        return -EINVAL;
    for (int i = 0, last = -1; i < count; i++) {
        const uint8_t *entry = toc + 30 + 10 * i;
        int lba = readMsf(entry + 7);
        if (entry[2] != bcd(i + 1) || lba <= last || lba >= end ||
            (!i && (lba != 0 || !(entry[0] & 0x40)))) return -EINVAL;
        layout->tracks[i] = (RipTrack){lba, entry[0] >> 4};
        last = lba;
    }
    layout->sectors = end;
    layout->track_count = count;
    layout->layer_break = 0;
    return 0;
}

uint32_t ripIsoVolumeSectors(const uint8_t pvd[RIP_ISO_SECTOR_SIZE])
{
    uint32_t size = 0;
    if (memcmp(pvd, "\1CD001\1", 7)) return 0;
    for (unsigned i = 0; i < 4; i++) {
        if (pvd[80 + i] != pvd[87 - i]) return 0;
        size |= (uint32_t)pvd[80 + i] << (i * 8);
    }
    return size > 16 ? size : 0;
}

void ripVcdHeader(const RipLayout *layout, uint8_t header[2048])
{
    unsigned count = layout->track_count;
    uint8_t last = (layout->tracks[count - 1].control << 4) | 1;
    memset(header, 0, 2048);
    header[0] = 0x41;
    header[2] = 0xa0;
    header[7] = 1;
    header[8] = 0x20;
    header[10] = header[20] = last;
    header[12] = 0xa1;
    header[17] = bcd(count);
    header[22] = 0xa2;
    writeMsf(header + 27, layout->sectors + 150);
    for (unsigned i = 0; i < count; i++) {
        uint8_t *entry = header + 30 + 10 * i;
        entry[0] = (layout->tracks[i].control << 4) | 1;
        entry[2] = bcd(i + 1);
        writeMsf(entry + 3, layout->tracks[i].lba);
        writeMsf(entry + 7, layout->tracks[i].lba);
    }
    memcpy(header + 0x400, "kHn ", 4);
    put32(header + 0x408, layout->sectors);
    put32(header + 0x40c, layout->sectors);
}

int ripHdlHeader(uint8_t out[1024], const RipLayout *layout, int dvd,
                 const char *title, const char *startup,
                 const RipHdlExtent *extents, unsigned count)
{
    uint32_t done = 0;
    if (!count || count > 65 || !startup[0] || strlen(startup) > 12) return -EINVAL;
    memset(out, 0, 1024);
    put32(out, 0xdeadfeed);
    put32(out + 4, 0x10000);
    size_t title_length = strlen(title);
    memcpy(out + 8, title, title_length < 64 ? title_length : 64);
    memcpy(out + 0xac, startup, strlen(startup));
    put32(out + 0xe8, layout->layer_break);
    out[0xec] = dvd ? 0x14 : 0x12;
    out[0xf0] = count;
    for (unsigned i = 0; i < count; i++) {
        uint8_t *entry = out + 0xf5 + 12 * i;
        if (!extents[i].sectors || extents[i].sectors > layout->sectors - done ||
            (extents[i].lba & 255) || (done & 255)) return -EINVAL;
        put32(entry, done / 256);
        put32(entry + 4, extents[i].lba / 256);
        put32(entry + 8, extents[i].sectors * 8);
        done += extents[i].sectors;
    }
    return done == layout->sectors ? 0 : -EINVAL;
}
