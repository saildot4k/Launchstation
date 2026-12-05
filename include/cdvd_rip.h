#ifndef CDVD_RIP_H
#define CDVD_RIP_H

#include <stdint.h>

#define RIP_MAX_TRACKS 99
#define RIP_VCD_HEADER_SIZE 0x100000
#define RIP_CD_RAW_SIZE 2352
#define RIP_ISO_SECTOR_SIZE 2048
#define RIP_HDL_MAIN_SKIP 0x2000
#define RIP_HDL_SUB_SKIP 0x0800

typedef struct {
    uint32_t lba;
    uint8_t control;
} RipTrack;

typedef struct {
    uint32_t sectors, layer_break;
    unsigned track_count;
    RipTrack tracks[RIP_MAX_TRACKS];
} RipLayout;

typedef struct {
    uint32_t lba, sectors; /* physical ATA start and length in disc sectors */
} RipHdlExtent;

int ripParseCdToc(const uint8_t toc[1024], RipLayout *layout);
uint32_t ripIsoVolumeSectors(const uint8_t pvd[RIP_ISO_SECTOR_SIZE]);
void ripVcdHeader(const RipLayout *layout, uint8_t header[2048]);
int ripHdlHeader(uint8_t out[1024], const RipLayout *layout, int dvd,
                 const char *title, const char *startup,
                 const RipHdlExtent *extents, unsigned count);
typedef int (*RipHdlCopy)(void *context, int fd, uint32_t first, uint32_t sectors);
int ripInstallHdl(const RipLayout *layout, int dvd, const char *title, const char *id,
                  const char *name, RipHdlCopy copy, void *context,
                  const volatile int *cancel, int *cleanup);
void dashCdvdRipper(void);
int dashGameMiniPicker(void); /* Returns whether the partition list needs refreshing. */

#endif
