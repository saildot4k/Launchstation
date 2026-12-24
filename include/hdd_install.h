#ifndef HDD_INSTALL_H
#define HDD_INSTALL_H

#include <stddef.h>
#include <stdint.h>
#include "hdd_format.h"
#include "hdd_install_recovery.h"

#define HDD_INSTALL_REPOSITORY "CosmicScale/PSBBN-Definitive-Project"
#define HDD_INSTALL_API "/repos/" HDD_INSTALL_REPOSITORY
#define HDD_INSTALL_BROWSER_ATTR 0xc4a7u
#define HDD_INSTALL_LANGUAGES 32
#define HDD_INSTALL_LINUX_PARTITIONS 10
#define HDD_INSTALL_HOME_MAX_MB 16384u
#define HDD_INSTALL_LAUNCHER_FILES 160
#define HDD_INSTALL_APP_MB 8u
#define HDD_INSTALL_RIPTOPL_TITLE "Open PS2 Loader: RiptOPL"
#define HDD_INSTALL_HOSD_PARTITION "PP.HOSDMENU.HIDDEN"
#define HDD_INSTALL_HOSD_ICON "icons/ico/APP_DEFAULT_LST.ico"
#define HDD_INSTALL_HOSD_ART "icons/art/SYS_OSDMENU.png"
#define HDD_INSTALL_LINUX_LOADER "/p2lboot/linuxboot.elf"
#define HDD_INSTALL_APA_TEMP_DIR "PSBBN_DP_TEMP"
#define HDD_INSTALL_PFS_TEMP_DIR "tmp"
#define HDD_INSTALL_PFS_TEMP "hdd0:__common:pfs:/" HDD_INSTALL_PFS_TEMP_DIR
#define HDD_INSTALL_ATA_TEMP "ata0:/tmp"
#define HDD_INSTALL_EXISTING_DIR "LS_HDD_INSTALL"
#define HDD_INSTALL_EXISTING_ATA "ata0:/" HDD_INSTALL_EXISTING_DIR
#define HDD_INSTALL_UPDATE_STAGE "ata0:/PSBBN_DP_UPDATE"
#define HDD_INSTALL_UPDATE_REBUILD HDD_INSTALL_UPDATE_STAGE "/REBUILD.BIN"
#define HDD_INSTALL_UPDATE_OSD ((1u << HI_HOSD) | (1u << HI_MBR))
#define HDD_INSTALL_UPDATE_ARCHIVES ((1u << HI_SYSTEM) | (1u << HI_LANGUAGE) | (1u << HI_CHANNELS))

/* Keep legacy values for existing installation journals. */
enum { HDD_GAME_OPL, HDD_GAME_NEUTRINO, HDD_GAME_RIPTOPL, HDD_GAME_RIPTOPL_NEUTRINO };
typedef struct {
    char path[192], hash[41]; /* hash is reserved by the v1 journal. */
    uint32_t size;
} HddInstallFile;
typedef struct { char code[4], name[48]; } HddInstallLanguage;

enum { HDD_INSTALL_HOSD = 1, HDD_INSTALL_APPS = 2, HDD_INSTALL_PSBBN = 4, HDD_INSTALL_PS2LINUX = 8,
       HDD_INSTALL_JAIL_HOSD = 16, HDD_INSTALL_EXISTING = 32,
       HDD_INSTALL_KEEP_MUSIC = 64, HDD_INSTALL_KEEP_HOME = 128 };
#define HDD_INSTALL_JAIL_SOFTWARE (HDD_INSTALL_PSBBN | HDD_INSTALL_JAIL_HOSD)
#define HDD_INSTALL_PAYLOAD (HDD_INSTALL_PSBBN | HDD_INSTALL_PS2LINUX)
enum { HDD_INSTALL_SWAP_INDEX = 1, HDD_INSTALL_MUSIC_INDEX = 7, HDD_INSTALL_ROOT_INDEX = 8, HDD_INSTALL_HOME_INDEX = 9 };
/* Keep the asset slots stable for existing journals. */
enum { HI_MBR, HI_HOSD, HI_WLE, HI_R3CONFIG, HI_EXTRAS, HI_HOSD_VERSION, HI_SYSTEM, HI_LANGUAGE, HI_WLE_ART, HI_R3_ART,
       HI_PS2LINUX, HI_KERNEL_NTSC, HI_KERNEL_VGA, HI_CHANNELS, HI_KERNEL_JPN, HI_EMBER_DEPS,
       HDD_INSTALL_ASSETS };

typedef struct {
    unsigned flags;
    int jail;
    char commit[41];
    char stage[1024];
    char ca_path[1024];
    char error[256];
    uint32_t sizes[HDD_INSTALL_ASSETS];
    char hashes[HI_EMBER_DEPS][41]; /* Reserved by the v1 journal. */
    char archives[2][128];
    struct { uint32_t start, sectors; } linux[HDD_INSTALL_LINUX_PARTITIONS];
    unsigned char owner[20];
    unsigned owned, ready;
    unsigned char *ca_data;
    unsigned ca_size;
    unsigned music_mb, contents_mb, linux_home_mb, reserved_mb;
    unsigned game_launcher;
    HddInstallFile *launcher_files;
    unsigned launcher_count;
    HddInstallLanguage language;
    char archive_item[96], channels[128];
    /* EE checkpoints survive an IOP reset. Never repeat whole-drive format. */
    unsigned recovery_attempts, stage_ready, manifest_ready, downloaded_assets, downloaded_launchers;
    unsigned applied, populated, committed;
    unsigned apa_sectors;
    unsigned resumed;
    /* Existing-drive update state. Fresh-install journals do not contain it. */
    unsigned update_assets, update_done, update_pending, update_rebuild;
    uint32_t update_serial;
    char update_enter;
    char update_have[3][24]; /* PSBBN, language pack and channels */
    char update_osd[2][24];  /* HOSDMenu and OSDMenu MBR */
    int stage_on_ata; /* APA-Jail default for new installs, checkpoint location on resume. */
} HddInstall;

static inline int hddInstallPfsSizeMatches(unsigned mb, uint32_t sectors)
{
    /* Older installs used 128 MiB for launcher partitions. */
    return sectors == mb * 2048u || (mb == HDD_INSTALL_APP_MB && sectors == 128u * 2048);
}

static inline int hddInstallSoftwareValid(const HddInstall *in)
{
    const unsigned apps = HDD_INSTALL_HOSD | HDD_INSTALL_APPS;
    unsigned options = HDD_INSTALL_PS2LINUX;
    if (in->flags & HDD_INSTALL_EXISTING) {
        options |= HDD_INSTALL_EXISTING;
        if (in->flags & HDD_INSTALL_PSBBN) options |= HDD_INSTALL_KEEP_MUSIC;
        if (in->flags & HDD_INSTALL_PS2LINUX) options |= HDD_INSTALL_KEEP_HOME;
    }
    unsigned profile = in->flags & ~options;
    if (in->flags & HDD_INSTALL_JAIL_SOFTWARE)
        return in->jail && (profile == (apps | HDD_INSTALL_PSBBN) ||
                            profile == (apps | HDD_INSTALL_JAIL_HOSD));
    if (in->flags & HDD_INSTALL_EXISTING)
        return !in->jail && profile == apps;
    return profile && !(in->flags & ~apps);
}

static inline int hddInstallUsesLinuxPartition(unsigned flags, unsigned index)
{
    if (index >= HDD_INSTALL_ROOT_INDEX) return !!(flags & HDD_INSTALL_PS2LINUX);
    if (index == HDD_INSTALL_SWAP_INDEX) return !!(flags & HDD_INSTALL_PAYLOAD);
    return !!(flags & HDD_INSTALL_PSBBN);
}

unsigned hddInstallPartitionMb(const HddInstall *install, unsigned index);
/* Minimum additional APA allocation in MiB beyond the standard system partitions,
 * including allocator alignment, apps and explicitly reserved free space. */
int hddInstallRequiredMb(const HddInstall *install, unsigned base_mb);
int dashHddInstallConfigure(HddInstall *install, unsigned max_extent_mb);
enum { HDD_CHOICE_LAUNCHER = 1, HDD_CHOICE_MUSIC, HDD_CHOICE_CONTENTS,
       HDD_CHOICE_LINUX, HDD_CHOICE_RESERVE, HDD_CHOICE_LANGUAGE,
       HDD_CHOICE_COUNT = HDD_CHOICE_LANGUAGE };
const char *dashHddInstallChoiceTitle(const HddInstall *install, unsigned choice, const char *title, char *out, size_t size);

const char *hddInstallAssetPath(unsigned asset);
const char *hddInstallAssetName(unsigned asset);
int hddInstallNeedsAsset(unsigned flags, unsigned asset);
int hddInstallSelectedAsset(const HddInstall *install, unsigned asset);
/* Read upstream language choices as data; never execute downloaded scripts. */
int hddInstallLanguages(const char *script, const char *english, HddInstallLanguage *languages, unsigned capacity);
int hddInstallArchiveItem(const char *script, char item[96]);
int hddInstallLinuxArchiveItem(const char *script, char item[96]);
int hddInstallCheckHosdSources(HddInstall *install);
int hddInstallLanguageChoices(HddInstall *install, HddInstallLanguage *languages, unsigned capacity);
int hddInstallHex(const char *text, unsigned length);
/* Strict, bounded JSON readers for authenticated upstream manifests. */
int hddInstallCommit(const char *json, char commit[41]);
int hddInstallAssetMetadata(const char *json, const char *name,
                             uint32_t *size);
int hddInstallArchiveMetadata(const char *json, const char *prefix,
                              char name[128], uint32_t *size);
int hddInstallDependencyMetadata(const char *json, uint32_t *size);
int hddInstallLinuxMetadata(const char *json, uint32_t *size);
/* Bounded directory metadata; callback receives leaf names, never remote URLs. */
int hddInstallDirectory(const char *json, int (*entry)(void *, const char *, uint32_t, int), void *context);
const char *hddInstallGameName(unsigned launcher);
const char *hddInstallGameElf(unsigned launcher);
/* Both artwork files must be present before adding the HOSDMenu shortcut. */
int hddInstallHosdShortcut(const HddInstall *install);
int hddInstallCircleConfirms(const HddInstall *install);
enum { HDD_CONFIG_WLE, HDD_CONFIG_R3CONFIG, HDD_CONFIG_GAME_LAUNCHER };
int hddInstallAppConfig(const HddInstall *install, unsigned app, char *out, size_t capacity);
int hddInstallGameShortcut(const HddInstall *install, char *text, size_t capacity);
/* Config generation is based on installed components and the actual layout. */
int hddInstallConfig(const HddInstall *install, int mbr, char *text, size_t capacity);
extern const char *const hddInstallOsdFiles[7];

/* Native frontend/backend. No downloaded payload is embedded in the ELF. */
int dashHddInstallChoose(HddInstall *install, int jail);
int dashHddInstallGameCore(HddInstall *install, const char *title);
int dashHddInstallPrepare(HddInstall *install);
int dashHddInstallPrepareStorage(HddInstall *install);
/* UI thread, after download/checkpoint files are closed and staging is released. */
int dashHddInstallPrepareExtraction(HddInstall *install);
int hddInstallLoadCa(HddInstall *install);
void hddInstallRelease(HddInstall *install);
int hddInstallMountStage(HddInstall *install);
int hddInstallUnmountStage(HddInstall *install);
int hddInstallCreateStage(HddInstall *install);
int hddInstallDownload(HddInstall *install);
int hddInstallEnsureDirectory(const char *path);
/* Close the staged file before finishing. A negative result discards it. */
int hddInstallOutputOpen(const char *path, int replace);
int hddInstallOutputFinish(const char *path, int replace, int result);
int hddInstallWriteConfigs(HddInstall *install);
int hddInstallApply(HddInstall *install);
/* Call only after successful software/MBR commit. Preserves unrelated console
 * configuration and verifies the persistent HDD boot setting; HOSD only. */
int hddInstallEnableBoot(HddInstall *install);
/* Returns 1 if enabled, 0 if disabled, or a negative errno. */
int hddReadBootFlag(void);
/* Console configuration only. Returns a status below or a negative errno. */
enum { HDD_BOOT_ENABLED, HDD_BOOT_ALREADY_ENABLED };
int hddEnableBootFlag(void);
int hddInstallPsbbnPartitions(HddInstall *install);
int hddInstallInspectPartitions(HddInstall *install);
int hddInstallValidateExistingPartitions(const HddInstall *install);
int hddInstallPsbbnPayload(void *install, const HddFormatIo *io);
int hddInstallPsbbnUpdatePayload(void *install, const HddFormatIo *io);
int hddInstallUpdateSaveRebuild(HddInstall *);
int hddInstallUpdateReadInstalled(HddInstall *);
int hddInstallUpdateDownload(HddInstall *);
int hddInstallUpdateApply(HddInstall *);
int hddInstallRecordVersions(HddInstall *);
int hddInstallClaimStage(HddInstall *install);
int hddInstallFindStage(HddInstall *install);
int hddInstallPfsPartition(HddInstall *install, unsigned mb, const char *name);
void hddInstallCleanup(HddInstall *install);

/* Installer progress/log: one serialized writer, UI snapshots, no
 * file I/O while the log lock is held. Times are elapsed milliseconds. */
enum {
    HDD_INSTALL_PHASE_PREPARE, HDD_INSTALL_PHASE_FORMAT, HDD_INSTALL_PHASE_DOWNLOAD,
    HDD_INSTALL_PHASE_CHECK, HDD_INSTALL_PHASE_INSTALL, HDD_INSTALL_PHASE_FINISH,
    HDD_INSTALL_PHASE_COMPLETE
};
#define HDD_INSTALL_LOG_ROWS 256
/* At 90% Emotion Engine Bold, 267 narrow characters including the
 * timestamp fit in the 546-pixel log area. Keep room for the terminator. */
#define HDD_INSTALL_LOG_COLS 272
#define HDD_INSTALL_LOG_COMPLETE "Installation finished successfully."
typedef struct {
    unsigned first, next;
    uint64_t elapsed, idle;
    char status[192], path[1024], io[112];
    int done, total, disk_error;
    unsigned overall; /* 0..1000, weighted work estimate; 1000 only on success. */
    char phase[48];
} HddInstallLogSnapshot;
void hddInstallLogStart(float width);
void hddInstallLogStop(void);
/* Exclude time spent in a prompt from the displayed elapsed time. */
void hddInstallLogPauseElapsed(int paused);
int hddInstallLogEnabled(void);
void hddInstallLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
void hddInstallLogResult(int result);
void hddInstallStatus(const char *text, int done, int total);
/* Update live progress without adding a history entry. */
void hddInstallProgress(const char *text, int done, int total);
void hddInstallPhase(unsigned phase);
void hddInstallOverall(uint64_t done, uint64_t total);
void hddInstallRawTrace(int command, uint32_t lba, unsigned count, int pending, int result);
void hddInstallLogSnapshot(HddInstallLogSnapshot *snapshot);
int hddInstallLogRead(unsigned index, char line[HDD_INSTALL_LOG_COLS], int *danger);
void hddInstallLogFlush(HddInstall *install);
/* A NULL plan opens the shared log for an existing-drive update. */
void dashHddInstallDebugBegin(HddInstall *install, const HddFormatPlan *plan);
void dashHddInstallDebugEnd(HddInstall *install, int result);
int dashHddInstallAwait(int id, const char *title, int show_fault_log);
void dashHddInstallRecoveryFailed(void) __attribute__((noreturn));

#endif
