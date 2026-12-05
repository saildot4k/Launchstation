#include "dash_internal.h"
#include "cdvd_rip.h"
#include "dash_game_metadata.h"
#include "filer_shared.h"
#include "init.h"
#include "neutrino_gameid.h"
#include "main_gameid.h"
#include "popstarter_internal.h"

#include <ctype.h>
#include <limits.h>
#include <malloc.h>
#include <stdlib.h>

#define RIP_CHUNK 32
#define DVD_MAX_LAYER 2300000u

enum { RIP_ISO, RIP_HDL, RIP_BIN, RIP_VCD };

typedef struct {
    RipLayout layout;
    uint8_t pvd[RIP_ISO_SECTOR_SIZE] __attribute__((aligned(64)));
    char id[12], title[65];
    char folder[MAX_PATH], output[MAX_PATH], cue[MAX_PATH], partition[33];
    unsigned failed_lba, iop_generation;
    int type, cd_mode, layer_bias, format, result, cleanup, read_error;
    volatile int cancel;
} DiscRip;

static int dvd(const DiscRip *job) { return job->type == SCECdPS2DVD; }
static int ps1(const DiscRip *job) { return job->type == SCECdPSCD || job->type == SCECdPSCDDA; }

static int readDisc(DiscRip *job, uint32_t lba, unsigned count, void *buffer, int pattern, int audio)
{
    for (int attempt = 0; attempt < 3; attempt++) {
        sceCdRMode mode = {4, attempt && !dvd(job) ? SCECdSpinX2 : SCECdSpinNom, pattern, 0};
        if (job->cancel) return -ECANCELED;
        int started = audio ? sceCdReadCDDA(lba, count, buffer, &mode) : sceCdRead(lba, count, buffer, &mode);
        if (started && sceCdSync(0) == 0 && sceCdGetError() == SCECdErNO) return 0;
        DelayThread(10000);
    }
    return -EIO;
}

static uint32_t physicalSector(const uint8_t *p)
{
    return ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static int readDvdLayout(DiscRip *job, const uint8_t *toc)
{
    uint8_t layer_pvd[RIP_ISO_SECTOR_SIZE] __attribute__((aligned(64)));
    uint32_t volume = ripIsoVolumeSectors(job->pvd);
    uint32_t start = physicalSector(toc + 16), end = physicalSector(toc + 20);
    unsigned layers = (toc[14] >> 5) & 3;
    int otp = (toc[14] & 0x10) != 0;
    if (!volume || start != 0x30000 || layers > 1) return -ENOTSUP;
    if (!layers) {
        if (end < start || end - start + 1 > DVD_MAX_LAYER || end - start + 1 < volume) return -EINVAL;
        job->layout.sectors = end - start + 1;
        return 0;
    }

    uint32_t last_l0 = otp ? physicalSector(toc + 24) : end;
    if (last_l0 < start || last_l0 - start + 1 > DVD_MAX_LAYER) return -ENOTSUP;
    uint32_t layer = last_l0 - start + 1;
    uint32_t second = 0;
    /* CDVDMAN can subtract 16 from the requested LSN on layer 1. Locate
     * the layer's sector-16 descriptor and compensate when streaming. */
    for (int bias = 0; bias <= 16 && !second; bias += 16) {
        int ret = readDisc(job, layer + 16 + bias, 1, layer_pvd, SCECdSecS2048, 0);
        if (ret == -ECANCELED) return ret;
        if (ret >= 0) {
            second = ripIsoVolumeSectors(layer_pvd);
            if (second) job->layer_bias = bias;
        }
    }
    if (!second || second > DVD_MAX_LAYER) return -ENOTSUP;

    /* OTP gives the physical end of layer 1 in complemented PSNs. When
     * present, retain trailing data sectors beyond the ISO volume. */
    uint32_t first_l1 = 0xffffffu ^ last_l0;
    if (otp && end >= first_l1 && end - first_l1 < DVD_MAX_LAYER && end - first_l1 + 1 >= second)
        second = end - first_l1 + 1;
    if (layer + second < volume) return -EINVAL;
    job->layout.sectors = layer + second;
    job->layout.layer_break = layer;
    return 0;
}

static void probeDisc(void *context)
{
    DiscRip *job = context;
    uint8_t work[2064 + 288] __attribute__((aligned(64)));
    sceCdlFILE system;
    u32 changed;
    int ret;

    job->result = -ENODEV;
    job->iop_generation = getIopResetGeneration();
    if (sceCdDiskReady(0) != SCECdComplete) return;
    job->type = sceCdGetDiskType();
    if (!ps1(job) && !dvd(job) && job->type != SCECdPS2CD && job->type != SCECdPS2CDDA) return;
    sceCdMmode(dvd(job) ? SCECdMmodeDvd : SCECdMmodeCd);
    sceCdTrayReq(SCECdTrayCheck, &changed);
    memset(work, 0, sizeof(work));
    ret = sceCdGetToc(work);
    if (!dvd(job)) {
        job->result = -EINVAL;
        if (!ret || ripParseCdToc(work, &job->layout) < 0) return;
    }
    job->result = readDisc(job, 16, 1, job->pvd, SCECdSecS2048, 0);
    if (job->result < 0) return;
    if (dvd(job)) {
        job->result = ret ? readDvdLayout(job, work) : -ENOTSUP;
        if (job->result < 0) return;
    } else if (ps1(job)) {
        job->result = readDisc(job, 16, 1, work, SCECdSecS2340, 0);
        if (job->result < 0) return;
        job->cd_mode = work[3];
        if (job->cd_mode != 1 && job->cd_mode != 2) {
            job->result = -ENOTSUP;
            return;
        }
    } else if (job->layout.track_count > 1) {
        uint32_t data = ripIsoVolumeSectors(job->pvd);
        job->layout.sectors = job->layout.tracks[1].lba;
        if (data && data <= job->layout.sectors) job->layout.sectors = data;
    }

    if (sceCdSearchFile(&system, "\\SYSTEM.CNF;1") && system.size && system.lsn < job->layout.sectors &&
        readDisc(job, system.lsn, 1, work, SCECdSecS2048, 0) == 0) {
        work[system.size < 2048 ? system.size : 2048] = 0;
        if (ps1(job))
            parsePs1DiscCnf((char *)work, job->id, sizeof(job->id));
        else
            parseNeutrinoSystemCnf((char *)work, job->id);
    }
    if (ps1(job) && !job->id[0])
        buildPS1GenericGameIDFromTimestamp((char *)job->pvd + PS1_PVD_VOLUME_TIMESTAMP_OFFSET,
                                          job->id, sizeof(job->id));
    if (sceCdTrayReq(SCECdTrayCheck, &changed) && changed) {
        job->result = -ESTALE;
        return;
    }
    snprintf(job->title, sizeof(job->title), "%s", job->id[0] ? job->id : ps1(job) ? "PS1 Disc" : "PS2 Disc");
    job->result = 0;
}

static int writeAll(int fd, const void *data, unsigned size, int hdl)
{
    unsigned done = 0;
    while (done < size) {
        void *chunk = (uint8_t *)data + done;
        int n = hdl ? fileXioWrite(fd, chunk, size - done) : genWrite(fd, chunk, size - done);
        if (n <= 0) return n < 0 ? n : -EIO;
        done += n;
    }
    return 0;
}

/* sceCdRead delivers the 2340 bytes after the sync word, including the
 * original data-sector address, subheader, payload and EDC/ECC. */
static void expandDataSectors(uint8_t *buffer, unsigned count)
{
    static const uint8_t sync[12] = {0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0};
    for (unsigned i = count; i > 0; i--) {
        unsigned sector = i - 1;
        uint8_t *dest = buffer + sector * RIP_CD_RAW_SIZE;
        memmove(dest + sizeof(sync), buffer + sector * 2340, 2340);
        memcpy(dest, sync, sizeof(sync));
    }
}

static int readRawCd(DiscRip *job, uint32_t lba, unsigned count, void *buffer, int audio)
{
    int ret = readDisc(job, lba, count, buffer, audio ? SCECdSecS2352 : SCECdSecS2340, audio);
    if (ret >= 0 && !audio) expandDataSectors(buffer, count);
    return ret;
}

typedef struct {
    DiscRip *job;
    uint8_t *buffer;
    u64 last_tray_check;
} RipTransfer;

static int copyDisc(void *context, int fd, uint32_t lba, uint32_t sectors)
{
    RipTransfer *transfer = context;
    DiscRip *job = transfer->job;
    unsigned track = 0, size = ps1(job) ? RIP_CD_RAW_SIZE : RIP_ISO_SECTOR_SIZE;
    for (uint32_t end = lba + sectors; lba < end;) {
        unsigned count = end - lba > RIP_CHUNK ? RIP_CHUNK : end - lba;
        int ret;
        if (job->cancel) return -ECANCELED;
        if (Timer() - transfer->last_tray_check >= 1000) {
            u32 changed;
            if (sceCdTrayReq(SCECdTrayCheck, &changed) && changed) return -ESTALE;
            transfer->last_tray_check = Timer();
        }
        if (job->layout.layer_break > lba && job->layout.layer_break - lba < count)
            count = job->layout.layer_break - lba;
        if (ps1(job)) {
            while (track + 1 < job->layout.track_count && lba >= job->layout.tracks[track + 1].lba) track++;
            if (track + 1 < job->layout.track_count) {
                unsigned remaining = job->layout.tracks[track + 1].lba - lba;
                if (count > remaining) count = remaining;
            }
            int audio = !(job->layout.tracks[track].control & 4);
            ret = readRawCd(job, lba, count, transfer->buffer, audio);
            if (ret == -EIO && count > 1) {
                count = 1;
                ret = readRawCd(job, lba, count, transfer->buffer, audio);
            }
            if (ret == -EIO && !audio && track + 1 < job->layout.track_count &&
                !(job->layout.tracks[track + 1].control & 4) &&
                job->layout.tracks[track + 1].lba - lba <= 3 * 75) {
                /* The TOC reports INDEX 01. Audio pregaps can begin earlier
                 * than that boundary on the drive. Try CDDA only in the
                 * transition to a known audio track. */
                ret = readRawCd(job, lba, count, transfer->buffer, 1);
            }
        } else {
            unsigned bias = job->layout.layer_break && lba >= job->layout.layer_break ? job->layer_bias : 0;
            ret = readDisc(job, lba + bias, count, transfer->buffer, SCECdSecS2048, 0);
        }
        if (ret < 0) {
            job->failed_lba = lba;
            job->read_error = ret == -EIO;
            return ret;
        }
        ret = writeAll(fd, transfer->buffer, count * size, job->format == RIP_HDL);
        if (ret < 0) return ret;
        lba += count;
        dashWorkerStatus(NULL, lba, job->layout.sectors);
    }
    return job->cancel ? -ECANCELED : 0;
}

static int missingPath(char *path)
{
    iox_stat_t stat;
    int ret = genGetStat(path, &stat);
    if (ret >= 0) return -EEXIST;
    if (ret == -ENOENT) return 0;
    if (strncmp(path, "host", 4) && strncmp(path, "udpfs", 5)) return ret;
    int fd = genOpen(path, FIO_O_RDONLY);
    if (fd >= 0) { genClose(fd); return -EEXIST; }
    fd = genDopen(path);
    if (fd >= 0) { genDclose(fd); return -EEXIST; }
    return 0; /* These drivers can lack stat; the write still uses O_EXCL. */
}

static int writeCue(DiscRip *job, int fd)
{
    char line[192];
    int n = snprintf(line, sizeof(line), "FILE \"%s.bin\" BINARY\r\n", job->title);
    int ret = writeAll(fd, line, n, 0);
    for (unsigned i = 0; ret >= 0 && i < job->layout.track_count; i++) {
        unsigned lba = job->layout.tracks[i].lba;
        const char *mode = !(job->layout.tracks[i].control & 4) ? "AUDIO" :
                           job->cd_mode == 1 ? "MODE1/2352" : "MODE2/2352";
        n = snprintf(line, sizeof(line), "  TRACK %02u %s\r\n    INDEX 01 %02u:%02u:%02u\r\n",
                     i + 1, mode, lba / 4500, lba / 75 % 60, lba % 75);
        ret = writeAll(fd, line, n, 0);
    }
    return ret;
}

static int writeVcd(DiscRip *job, RipTransfer *transfer, int fd)
{
    int ret = 0;
    ripVcdHeader(&job->layout, transfer->buffer);
    memset(transfer->buffer + 2048, 0, 32768 - 2048);
    for (unsigned i = 0; ret >= 0 && i < RIP_VCD_HEADER_SIZE; i += 32768) {
        if (job->cancel) return -ECANCELED;
        ret = writeAll(fd, transfer->buffer, 32768, 0);
        if (!i) memset(transfer->buffer, 0, 2048);
    }
    return ret;
}

static int closeOutput(int fd, int status)
{
    int result = genClose(fd);
    return status < 0 ? status : result;
}

static int ripStageName(const char *path, char *out, unsigned sequence)
{
    const char *leaf = strrchr(path, '/');
    if (!leaf) leaf = strchr(path, ':');
    if (!leaf) return -EINVAL;
    int n = snprintf(out, MAX_PATH, "%.*sLSRIP-%08x.part", (int)(leaf - path + 1), path, sequence);
    return n >= MAX_PATH ? -ENAMETOOLONG : 0;
}

static int ripCanStage(const char *path)
{
    return !strncmp(path, "pfs", 3) || !strncmp(path, "ata", 3) || !strncmp(path, "mass", 4) ||
           !strncmp(path, "mx4sio", 6) || !strncmp(path, "cf", 2);
}

static int ripMemoryCardPath(const char *path)
{
    return !strncmp(path, "mc", 2) || !strncmp(path, "vmc", 3);
}

static int ripDirectoryStatus(char *path)
{
    iox_stat_t stat;
    int ret = genGetStat(path, &stat);
    if (ret >= 0) return FIO_S_ISDIR(stat.mode) ? 0 : -ENOTDIR;
    if (strncmp(path, "host", 4) && strncmp(path, "udpfs", 5)) return ret;

    /* Network drivers can lack stat support. */
    int fd = genDopen(path);
    if (fd < 0) return -ENOENT;
    genDclose(fd);
    return 0;
}

static int ensureRipPopsDirectory(const char *folder)
{
    char path[MAX_PATH];
    int ret = genFixPath(folder, path);
    if (ret < 0) return ret;
    if (ripMemoryCardPath(path)) return -EACCES;
    size_t len = strlen(path);
    if (len && (path[len - 1] == '/' || path[len - 1] == '\\')) path[len - 1] = '\0';

    ret = ripDirectoryStatus(path);
    if (ret == -ENOENT) {
        int created = genMkdir(path, 0777);
        if (created >= 0) return 0;
        /* A concurrent mkdir can win before ours. */
        ret = ripDirectoryStatus(path);
        if (ret == -ENOENT) return created;
    }
    return ret;
}

static int copyDiscFile(DiscRip *job, RipTransfer *transfer)
{
    char image[MAX_PATH], cue[MAX_PATH], image_stage[MAX_PATH], cue_stage[MAX_PATH];
    char *image_write = image, *cue_write = cue;
    int image_published = 0, cue_opened = 0;
    int ret;
    if (job->cancel) return -ECANCELED;
    ret = genFixPath(job->output, image);
    if (ret < 0) return ret;
    if (ps1(job) && ripMemoryCardPath(image)) return -EACCES;
    if (job->format == RIP_VCD && strncmp(job->folder, "hdd0:/", 6))
        ret = ensureRipPopsDirectory(job->folder);
    if (ret >= 0) ret = missingPath(image);
    if (ret >= 0 && job->cue[0]) {
        ret = genFixPath(job->cue, cue);
        if (ret >= 0 && ps1(job) && ripMemoryCardPath(cue)) return -EACCES;
        if (ret >= 0) ret = missingPath(cue);
    }
    if (ret < 0) return ret;
    if (job->cancel) return -ECANCELED;
    int stage = ripCanStage(image);
    if (stage) {
        unsigned sequence = (unsigned)Timer();
        ret = ripStageName(image, image_stage, sequence);
        if (ret >= 0 && job->cue[0]) ret = ripStageName(cue, cue_stage, sequence + 1);
        if (ret < 0) return ret;
        image_write = image_stage;
        cue_write = cue_stage;
    }

    int fd = genOpen(image_write, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_EXCL);
    if (fd < 0) return fd;
    if (job->format == RIP_VCD) ret = writeVcd(job, transfer, fd);
    if (ret >= 0) ret = copyDisc(transfer, fd, 0, job->layout.sectors);
    ret = closeOutput(fd, ret);

    if (ret >= 0 && job->cue[0]) {
        fd = genOpen(cue_write, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_EXCL);
        if (fd < 0) ret = fd;
        else {
            cue_opened = 1;
            ret = closeOutput(fd, writeCue(job, fd));
        }
    }
    if (ret >= 0 && job->cancel) ret = -ECANCELED;
    if (ret >= 0 && stage) {
        ret = genRenameNoReplace(image_stage, image);
        image_published = ret >= 0;
        if (ret >= 0 && cue_opened) ret = genRenameNoReplace(cue_stage, cue);
    }
    if (ret < 0) {
        if (cue_opened && genRemove(cue_write) < 0) job->cleanup = -EIO;
        if (genRemove(image_published ? image : image_write) < 0) job->cleanup = -EIO;
    }
    return ret;
}

static void ripDisc(void *context)
{
    DiscRip *job = context;
    u32 changed;
    RipTransfer transfer = {job, NULL, Timer()};

    job->result = -ESTALE;
    if (sceCdDiskReady(0) != SCECdComplete || sceCdGetDiskType() != job->type) return;
    /* A driver reset also resets CDVD state. Verify the disc fingerprint
     * in either case, and use the tray latch when it is still meaningful. */
    if (sceCdTrayReq(SCECdTrayCheck, &changed) && changed && job->iop_generation == getIopResetGeneration()) return;
    transfer.buffer = memalign(64, RIP_CHUNK * RIP_CD_RAW_SIZE);
    if (!transfer.buffer) { job->result = -ENOMEM; return; }
    job->result = readDisc(job, 16, 1, transfer.buffer, SCECdSecS2048, 0);
    if (job->result >= 0) {
        if (memcmp(job->pvd, transfer.buffer, sizeof(job->pvd))) job->result = -ESTALE;
        else if (job->format == RIP_HDL)
            job->result = ripInstallHdl(&job->layout, dvd(job), job->title, job->id,
                                       job->partition, copyDisc, &transfer, &job->cancel, &job->cleanup);
        else
            job->result = copyDiscFile(job, &transfer);
    }
    free(transfer.buffer);
    if (sceCdStop()) sceCdSync(0);
}

static DashTransferStats ripTransferStats(int done, int total, unsigned sector_size, u64 elapsed)
{
    DashTransferStats stats = {
        .written_total = (u64)done * sector_size,
        .current_speed = -1,
        .average_speed = -1,
        .remaining_seconds = done == total ? 0 : -1
    };
    if (done > 0 && elapsed >= 1000) {
        u64 speed = stats.written_total * 1000 / elapsed;
        if (speed > 0) {
            u64 remaining = ((u64)(total - done) * sector_size + speed - 1) / speed;
            stats.average_speed = speed > INT_MAX ? INT_MAX : (int)speed;
            stats.remaining_seconds = remaining > INT_MAX ? INT_MAX : (int)remaining;
        }
    }
    return stats;
}

static void awaitRip(int id, DiscRip *job)
{
    char destination[MAX_PATH + sizeof(job->id) + 2];
    const int total = job->layout.sectors;
    const unsigned sector_size = ps1(job) ? RIP_CD_RAW_SIZE : RIP_ISO_SECTOR_SIZE;
    const u64 started = Timer();
    int done = 0;

    if (job->format == RIP_HDL)
        snprintf(destination, sizeof(destination), "hdd0:%s  %s", job->partition, job->title);
    else if (job->id[0] && strcmp(job->id, job->title))
        snprintf(destination, sizeof(destination), "%s  %s", job->id, job->output);
    else
        snprintf(destination, sizeof(destination), "%s", job->output);

    while (!dashWorkerDone(id)) {
        DashInput in;
        int written, progress_total;

        dashWorkerPump();
        if (dashWorkerDone(id)) break;
        dashInputPoll(&in);
        if (in.pressed & DASH_IN_BACK) job->cancel = 1;
        dashWorkerGetStatus(NULL, 0, &written, &progress_total);
        if (progress_total == total && written > done && written <= total) done = written;
        DashTransferStats stats = ripTransferStats(done, total, sector_size, Timer() - started);
        dashLoadingTransferFrame("Ripping disc", destination, done, total, &stats, job->cancel);
    }
    dashLoadingEnd();
}

static int outputDevice(const char *path, int allow_usb)
{
    const char *colon = strchr(path, ':');
    if (!colon || ripMemoryCardPath(path) ||
        !strncmp(path, "cdfs", 4) || (!allow_usb && (!strncmp(path, "usb", 3) || !strncmp(path, "mass", 4))))
        return 0;
    if ((!strncmp(path, "host", 4) || !strncmp(path, "udpfs", 5)) && !setting->HOSTwrite) return 0;
    if ((!strncmp(path, "hdd", 3) || !strncmp(path, "dvr_hdd", 7)) &&
        (!colon[1] || (colon[1] == '/' && !colon[2]))) return 1;
    return 2;
}

static int isoDestination(const char *path) { return outputDevice(path, 0); }
static int ps1Destination(const char *path) { return outputDevice(path, 1); }

static int vcdDestination(const char *path)
{
    if (!ps1Destination(path)) return 0;
    const char *dir = strchr(path, ':') + 1;
    int root = !*dir || !strcmp(dir, "/");

    if (!strncmp(path, "hdd0:", 5)) {
        if (root) return 1;
        if (*dir++ != '/' || strncmp(dir, "__.POPS", 7)) return 0;
        const char *suffix = dir + 7;
        return !strcmp(suffix + strspn(suffix, "0123456789"), "/") ? 2 : 0;
    }

    /* Other APA devices and mounted PFS aliases have no writable device root. */
    if (!strncmp(path, "hdd", 3) || !strncmp(path, "dvr_hdd", 7) ||
        !strncmp(path, "pfs", 3) || !strncmp(path, "dvr_pfs", 7)) return 0;
    return root ? 2 : 0;
}

static int chooseRipFolder(DiscRip *job)
{
    const char *title = job->format == RIP_VCD ? "Choose POPS destination" : "Choose rip destination";
    int (*filter)(const char *) = job->format == RIP_VCD ? vcdDestination :
                                  job->format == RIP_BIN ? ps1Destination : isoDestination;
    if (!dashPickFolderFiltered(title, filter, job->folder, sizeof(job->folder))) return 0;
    if (job->format == RIP_VCD && strncmp(job->folder, "hdd0:/", 6)) {
        char *dir = strchr(job->folder, ':') + 1;
        if (sizeof(job->folder) - (dir - job->folder) < sizeof("/POPS/")) return 0;
        strcpy(dir, "/POPS/");
    }
#ifdef EXFAT
    if (job->format == RIP_VCD && !strcmp(job->folder, "ata0:/POPS/"))
        dashModalMessage(DI_INFO, "POPStarter playback from exFAT HDD",
                         "Download usbd.irx and usbhdfsd.irx from ATA Assault Releases. "
                         "Copy both files to mc0:/POPSTARTER/ or mc1:/POPSTARTER/.",
                         "https://github.com/saildot4k/ATA-Assault");
#endif
    return 1;
}

static const char invalidFilenameChars[] = "\\/:*?\"<>|";

static int validTitle(const char *title, int filename)
{
    size_t len = strlen(title);
    if (!len || title[0] == ' ' || title[len - 1] == ' ') return 0;
    for (const unsigned char *p = (const unsigned char *)title; *p; p++)
        if (*p < 32 || *p == 127) return 0;
    return !filename || (title[0] != '.' && title[len - 1] != '.' &&
                         strcspn(title, invalidFilenameChars) == len);
}

#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
typedef struct {
    DashGameMetadata metadata;
    DiscRip *job;
} RipTitleLookup;

/* The keyboard edits single bytes, and rip destinations use several encodings.
 * Fold common Latin accents and replace unsupported characters with spaces. */
static void applyRipTitle(DiscRip *job, const char *title)
{
    static const char latin[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTs"
                                "aaaaaaaceeeeiiiidnooooo ouuuuyty";
    char name[sizeof(job->title)];
    size_t length = 0;
    int filename = job->format != RIP_HDL;
    const unsigned char *p = (const unsigned char *)title;

    while (*p && length < sizeof(name) - 1) {
        unsigned char c = *p++;
        if (c >= 128) {
            if (c == 0xc3 && (*p & 0xc0) == 0x80)
                c = latin[*p++ & 0x3f];
            else {
                while ((*p & 0xc0) == 0x80) p++;
                c = ' ';
            }
        }
        if (c < 32 || c == 127 || (filename && strchr(invalidFilenameChars, c)))
            c = ' ';
        if (c == ' ' && (!length || name[length - 1] == ' ')) continue;
        if (filename && c == '.' && !length) continue;
        name[length++] = c;
    }
    while (length && (name[length - 1] == ' ' || (filename && name[length - 1] == '.'))) length--;
    name[length] = 0;
    if (validTitle(name, filename)) memcpy(job->title, name, length + 1);
}

static void lookupRipTitle(void *context)
{
    RipTitleLookup *lookup = context;
    DiscRip *job = lookup->job;
    char title[sizeof(job->title)];
    if (dashGameMetadataTitle(&lookup->metadata, !ps1(job), job->id, title, sizeof(title)))
        applyRipTitle(job, title);
}

static void suggestRipTitle(DiscRip *job)
{
    if (!dashGameMetadataIdValid(job->id)) return;
    RipTitleLookup lookup = {.job = job};
    const char *activity = "Looking up disc title";
    dashGameMetadataStart(&lookup.metadata, activity);
    if (lookup.metadata.online) {
        int id = dashWorkerSubmit(activity, DASH_JOB_SKIP_MC_WAIT, lookupRipTitle, NULL, &lookup);
        if (id > 0) dashWorkerAwait(id, activity, 0);
    }
    dashGameMetadataFree(&lookup.metadata);
}
#endif

static void ripFailure(const DiscRip *job)
{
    char body[224];
    const char *reason = job->result == -ESTALE ? "The disc changed." :
        job->result == -ENOSPC ? "The destination is full." :
        job->result == -ENOTDIR ? "The destination path is not a folder." :
        job->result == -EEXIST ? "An output or temporary name already exists." :
        job->result == -EACCES ? "The destination is not writable." :
        job->result == -EFBIG ? "The destination cannot store a file this large." :
        job->result == -ECANCELED ? "The rip was cancelled." : "The rip could not finish.";
    if (job->read_error) snprintf(body, sizeof(body), "The drive could not read sector %u.", job->failed_lba);
    else snprintf(body, sizeof(body), "%s (error %d)", reason, job->result);
    if (job->cleanup < 0) {
        size_t end = strlen(body);
        snprintf(body + end, sizeof(body) - end, " A partial %s could not be removed.",
                 job->format == RIP_HDL ? "LS.HDL partition" : "output file");
    }
    dashModalMessage(DI_WARNING, "CDVD Ripper", body, NULL);
}

static void chooseRip(DiscRip *job)
{
    static const char *const ps2_formats[] = {"ISO file", "HDLoader partition"};
    static const char *const ps1_formats[] = {"BIN/CUE (Ember)", "VCD (POPStarter)"};
    int selection, id;

    loadCdModules();
    id = dashWorkerSubmit("Reading disc", DASH_JOB_SKIP_MC_WAIT, probeDisc, NULL, job);
    if (id <= 0) return;
    dashWorkerAwait(id, "Reading disc", 0);
    if (job->result < 0) {
        const char *reason = job->result == -ENODEV ? "Insert a PlayStation or PlayStation 2 game disc." :
            job->result == -ENOTSUP ? "This disc layout could not be identified." :
            job->result == -ESTALE ? "The disc changed while reading it." : "The disc layout could not be read.";
        dashModalMessage(DI_WARNING, "CDVD Ripper", reason, NULL);
        return;
    }
    const char *media = ps1(job) ? "PlayStation CD" : dvd(job) ? "PlayStation 2 DVD" : "PlayStation 2 CD";
    selection = dashModalSelect(media, ps1(job) ? ps1_formats : ps2_formats, !ps1(job) && !job->id[0] ? 1 : 2, 0);
    if (selection < 0) return;
    job->format = ps1(job) ? RIP_BIN + selection : RIP_ISO + selection;

    /* Internet setup can reset the IOP, so finish before opening the destination. */
#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
    suggestRipTitle(job);
#endif
    /* Destination preparation can issue fileXio calls on the UI thread. */
    filerRootMcPollIdle();
    if (job->format == RIP_HDL) {
        if (!loadHddModules() || fileXioDevctl("hdd0:", HDIOC_STATUS, NULL, 0, NULL, 0) != 0) {
            dashModalMessage(DI_WARNING, "HDLoader partition unavailable", "A formatted internal APA HDD is required.", NULL);
            return;
        }
    } else if (!chooseRipFolder(job)) return;

    if (job->format == RIP_HDL ?
        !dashModalKeyboard("HDLoader game title", job->title, sizeof(job->title) - 1) :
        !dashModalFilename("Disc image name", job->title, sizeof(job->title) - 1, job->folder)) return;
    if (!validTitle(job->title, job->format != RIP_HDL)) {
        dashModalMessage(DI_WARNING, "Invalid name", job->format == RIP_HDL ?
                         "Enter a game title without control characters." :
                         "Enter a file name without path separators or reserved characters.", NULL);
        return;
    }
    if (job->format == RIP_HDL) {
        char serial[12], short_title[18];
        snprintf(serial, sizeof(serial), "%s", job->id);
        serial[4] = '-';
        for (unsigned i = 0; i < sizeof(short_title); i++) {
            unsigned char c = job->title[i];
            if (!c || i == sizeof(short_title) - 1) { short_title[i] = 0; break; }
            short_title[i] = isalnum(c) ? toupper(c) : '_';
        }
        snprintf(job->partition, sizeof(job->partition), "PP.%s..%.*s", serial, 16, short_title);
    } else {
        const char *ext = job->format == RIP_ISO ? "iso" : job->format == RIP_BIN ? "bin" : "VCD";
        if (snprintf(job->output, sizeof(job->output), "%s%s.%s", job->folder, job->title, ext) >= (int)sizeof(job->output) ||
            (job->format == RIP_BIN && snprintf(job->cue, sizeof(job->cue), "%s%s.cue", job->folder, job->title) >= (int)sizeof(job->cue))) {
            dashModalMessage(DI_WARNING, "Invalid name", "The output path is too long.", NULL);
            return;
        }
        if (!dashWorkerAwaitAll("Preparing rip destination")) return;
        if (prepareTransferDeviceStacks(job->folder, job->folder) < 0) {
            dashModalMessage(DI_WARNING, "Destination unavailable", job->folder, NULL);
            return;
        }
    }

    char amount[48];
    snprintf(amount, sizeof(amount), "%u MiB%s",
             (unsigned)(((u64)job->layout.sectors * (ps1(job) ? RIP_CD_RAW_SIZE : RIP_ISO_SECTOR_SIZE) +
                         (job->format == RIP_VCD ? RIP_VCD_HEADER_SIZE : 0) + 1048575) / 1048576),
             job->type == SCECdPS2CDDA ? " (data track only)" : "");
    DashTableRow rows[] = {{"Disc", job->id[0] ? job->id : media}, {"Size", amount},
                           {"Destination", job->format == RIP_HDL ? job->partition : job->output}};
    if (!dashModalConfirmTable("Rip disc", rows, 3, "Rip", 0)) return;
    if (!dashWorkerAwaitAll("Preparing disc rip")) return;
    /* The destination picker may have restarted the IOP to switch devices. */
    loadCdModules();
    sceCdMmode(dvd(job) ? SCECdMmodeDvd : SCECdMmodeCd);
    id = dashWorkerSubmit("Ripping disc", 0, ripDisc, NULL, job);
    if (id <= 0) { job->result = -EBUSY; ripFailure(job); return; }
    awaitRip(id, job);
    if (job->result < 0) ripFailure(job);
    else dashModalMessage(DI_CHECK, "Disc rip complete", job->format == RIP_HDL ? job->partition : job->output, NULL);
}

void dashCdvdRipper(void)
{
    if (!dashWorkerAwaitAll("Finishing background storage work")) return;
    DiscRip *job = memalign(64, sizeof(*job));
    if (!job) {
        dashToast(DASH_TOAST_ERROR, "Out of memory");
        return;
    }
    memset(job, 0, sizeof(*job));
    chooseRip(job);
    free(job);
}
