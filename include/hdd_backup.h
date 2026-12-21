#ifndef HDD_BACKUP_H
#define HDD_BACKUP_H
#include <stdint.h>

/* pfsshell.patch PFSAPA v2, little endian. All I/O is sequential on the
 * archive side so network filesystems need neither sparse files nor seek. */
#define PFS_BACKUP_SLICES 65
#define PFS_BACKUP_CHUNK (1024u * 1024u)

typedef struct {
    char magic[8];
    uint32_t version, count;
    char name[33];
    uint8_t reserved[3];
    uint32_t sectors[PFS_BACKUP_SLICES], apa_crc, crc;
} PfsBackupHeader;

typedef struct {
    PfsBackupHeader header;
    uint32_t apa[PFS_BACKUP_SLICES][256];
    uint64_t bytes;
    uint32_t manifest;
} PfsBackup;

typedef struct {
    void *ctx;
    /* All callbacks return zero on complete transfer or a negative error. */
    int (*stream)(void *ctx, void *buf, unsigned size);
    int (*disk)(void *ctx, unsigned slice, uint32_t sector, void *buf, unsigned count);
    void (*progress)(void *ctx, unsigned mib, unsigned total);
} PfsBackupIO;

void hddBackupFormatSize(char *out, unsigned capacity, uint64_t bytes);
int pfsBackupNameValid(const char *name);
/* Count allocated bytes and bound the archive size without reading file data. */
int pfsBackupEstimate(PfsBackup *image, PfsBackupIO *io, const char *name, unsigned count,
                      const uint32_t *sizes, uint64_t *used);
int pfsBackupSave(PfsBackup *image, PfsBackupIO *io, const char *name, unsigned count,
                  const uint32_t *sizes, uint64_t limit);

typedef struct {
    char name[33], pending[48];
    unsigned mib, slices;
    PfsBackupHeader layout;
    uint32_t manifest, source_lba;
    uint64_t bytes, used;
    int changed, cleanup, large;
} HddBackupJob;

int pfsBackupLoad(PfsBackup *image, PfsBackupIO *io, const HddBackupJob *verified);

enum { HDD_BACKUP_SAVE, HDD_BACKUP_VERIFY, HDD_BACKUP_RESTORE, HDD_BACKUP_ESTIMATE };
int hddBackupRun(HddBackupJob *job, int action, const char *path);
int hddBackupDevice(const char *path);
#endif
