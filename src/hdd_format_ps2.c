#include "launchelf.h"
#include "hdd_format.h"
#include "hdd_install.h"
#include "hdd_format_rpc.h"
#include "hdd_install_recovery.h"
#include "init.h"
#include "dash_internal.h"
#include <loadfile.h>
#include <sifrpc.h>
#include <smem.h>
#include <usbhdfsd-common.h>

extern u8 hdd_format_irx[];
extern int size_hdd_format_irx;

static SifRpcClientData_t client __attribute__((aligned(64)));
static HddFormatPacket packet __attribute__((aligned(64)));
static unsigned generation;
static int loaded;
static volatile unsigned int raw_trace_address;
static volatile unsigned int raw_trace_request;
static unsigned int raw_trace_sequence;

static const char *rawCommandName(int command)
{
    static const char *const names[] = {
        "unknown", "format begin", "read", "write", "zero", "flush", "finish", "install begin"
    };
    return command >= HF_BEGIN && command <= HF_INSTALL_BEGIN ? names[command] : names[0];
}

const char *hddFormatRawStage(void)
{
    static const char *const stages[] = {
        "Formatter RPC received", "Calling HDD driver", "Waiting for HDD lock",
        "HDD lock acquired", "Issuing ATA command", "Waiting for ATA data",
        "Entered DEV9 DMA", "DEV9 DMA returned", "Waiting for ATA completion",
        "HDD driver returned", "RPC reply ready"
    };
    unsigned int request = raw_trace_request, word, stage;
    unsigned int address = raw_trace_address;
    if (!request || !address) return NULL;
    /* The SDK reads IOP RAM in kernel mode without waiting for an RPC. */
    smem_read((void *)(uintptr_t)address, &word, sizeof(word));
    if (request != raw_trace_request) return NULL;
    stage = word & HDD_RAW_TRACE_STAGE_MASK;
    if ((word & ~HDD_RAW_TRACE_STAGE_MASK) != request ||
        stage < HDD_RAW_RPC_RECEIVED || stage > HDD_RAW_REPLY_READY)
        return "No formatter stage observed";
    return stages[stage - HDD_RAW_RPC_RECEIVED];
}

int hddFormatLoad(void)
{
    int ret, id, tries;
    unsigned gen = getIopResetGeneration();
    if (!loaded || generation != gen) {
        raw_trace_request = 0;
        raw_trace_address = 0;
        memset(&client, 0, sizeof(client));
        /* The previous IOP cannot access this packet after boot is acknowledged. */
        memset(&packet, 0, sizeof(packet));
        id = SifExecModuleBuffer(hdd_format_irx, size_hdd_format_irx, 0, NULL, &ret);
        if (id < 0 || ret != 0) return -EIO;
        loaded = 1; generation = gen;
    }
    for (tries = 0; tries < 200; tries++) {
        ret = SifBindRpc(&client, HDD_FORMAT_RPC, 0);
        if (ret < 0) return ret;
        if (client.server) return 0;
        DelayThread(10000);
    }
    return -ETIMEDOUT;
}

static int call(int command, uint32_t lba, unsigned count, unsigned send, unsigned receive)
{
    static struct { int command, result; uint32_t lba; unsigned count; } previous;
    int rpc, ret;
    if (command == HF_BEGIN || command == HF_INSTALL_BEGIN) {
        previous.command = 0;
        raw_trace_address = 0;
    }
    packet.lba = lba; packet.count = count; packet.timeout.stage = 0;
    packet.trace_address = 0;
    if (raw_trace_address) {
        raw_trace_sequence += HDD_RAW_TRACE_REQUEST_STEP;
        if (!raw_trace_sequence) raw_trace_sequence = HDD_RAW_TRACE_REQUEST_STEP;
        raw_trace_request = raw_trace_sequence;
    }
    packet.trace_request = raw_trace_request;
    hddInstallRawTrace(command, lba, count, 1, 0);
    rpc = SifCallRpc(&client, command, 0, &packet, send, &packet, receive, NULL, NULL);
    raw_trace_request = 0;
    ret = rpc < 0 ? rpc : packet.result;
    if (ret >= 0 && command == HF_INSTALL_BEGIN) {
        unsigned int address = packet.trace_address;
        if (address && !(address & 3) && address < 0x200000u) {
            unsigned int word;
            smem_read((void *)(uintptr_t)address, &word, sizeof(word));
            if (word == HDD_RAW_TRACE_SIGNATURE) raw_trace_address = address;
        }
    } else if (command == HF_FINISH) raw_trace_address = 0;
    if (ret == HDD_INSTALL_ATA_TIMEOUT && rpc >= 0) {
        static const char *const stages[] = {
            "unknown", "bus busy", "device busy", "DMA data", "DMA completion", "non-data completion"
        };
        const HddAtaTimeout *t = &packet.timeout;
        hddInstallLog("ATA timeout on raw %s LBA=%u sectors=%u", rawCommandName(command), (unsigned)lba, count);
        if (t->stage > 0 && t->stage <= HDD_ATA_WAIT_NON_DATA) {
            hddInstallLog("ATA wait %s, command=0x%02x status=0x%02x error=0x%02x",
                          stages[t->stage], t->command, t->status, t->error);
            hddInstallLog("DEV9 IRQ status=0x%04x mask=0x%04x DMA FIFO=0x%04x",
                          t->irq_status, t->irq_mask, t->dma_status);
        } else hddInstallLog("ATA wait details unavailable from the active driver");
        if (previous.command)
            hddInstallLog("Prior raw %s LBA=%u sectors=%u rc=%d", rawCommandName(previous.command),
                          (unsigned)previous.lba, previous.count, previous.result);
    }
    previous.command = command; previous.lba = lba; previous.count = count; previous.result = ret;
    hddInstallRecoveryObserve(ret);
    hddInstallRawTrace(command, lba, count, 0, ret);
    return ret;
}

/* Probe the physical device behind the selected BDM directory. No format
 * session is started and no mounted volume is detached. */
int hddBackupExfat(const char *path)
{
#ifdef EXFAT
    char drive[24];
    const char *colon = strchr(path, ':');
    if (!colon || colon - path > 19 || hddFormatLoad() < 0) return 0;
    snprintf(drive, sizeof(drive), "%.*s:/", (int)(colon - path), path);
    int fd = fileXioDopen(drive);
    if (fd < 0) return 0;
    unsigned device = 0;
    memset(packet.data, 0, 16);
    int ret = fileXioIoctl2(fd, USBMASS_IOCTL_GET_DRIVERNAME, NULL, 0, packet.data, 15);
    if (ret >= 0) ret = fileXioIoctl2(fd, USBMASS_IOCTL_GET_DEVICE_NUMBER, NULL, 0, &device, sizeof(device));
    fileXioDclose(fd);
    if (ret >= 0 && packet.data[0]) {
        packet.lba = device;
        packet.result = 0;
        return SifCallRpc(&client, HF_EXFAT_PROBE, 0, &packet, 80, &packet, 64, NULL, NULL) >= 0 &&
               packet.result == 1;
    }
#else
    (void)path;
#endif
    return 0;
}

static int readDisk(void *ctx, uint32_t lba, unsigned count, void *data)
{
    int ret;
    (void)ctx;
    if (!count || count > HDD_FORMAT_CHUNK) return -EINVAL;
    ret = call(HF_READ, lba, count, 64, 64 + count * 512);
    if (ret >= 0) memcpy(data, packet.data, count * 512);
    return ret;
}

static int writeDisk(void *ctx, uint32_t lba, unsigned count, const void *data)
{
    (void)ctx;
    if (!count || count > HDD_FORMAT_CHUNK) return -EINVAL;
    memcpy(packet.data, data, count * 512);
    return call(HF_WRITE, lba, count, 64 + count * 512, 64);
}

static int zeroDisk(void *ctx, uint32_t lba, uint32_t count)
{
    (void)ctx;
    while (count) {
        unsigned n = count > 2048 ? 2048 : count;
        int ret = call(HF_ZERO, lba, n, 64, 64);
        if (ret < 0) return ret;
        lba += n; count -= n;
    }
    return 0;
}
static int flushDisk(void *ctx)
{ (void)ctx; return call(HF_FLUSH, 0, 0, 64, 64); }
static int apaDisk(void *ctx)
{ (void)ctx; return hddFormat(); }
static void progress(void *ctx, const char *stage, uint32_t done, uint32_t total)
{
    static const char *const stages[] = {"Clearing old disk metadata", "Clearing old GPT backup",
        "Formatting APA system partitions", "Clearing exFAT allocation table", "Backing up APA recovery metadata"};
    (void)ctx; hddInstallStatus(stage, done, total);
    for (unsigned i = 0; i < sizeof(stages) / sizeof(stages[0]); i++) if (!strcmp(stage, stages[i])) {
        uint64_t part = total ? (uint64_t)(done > total ? total : done) * 200 / total : 0;
        hddInstallOverall(i * 200 + part, 1000); break;
    }
}

int hddFormatDisk(const HddFormatPlan *plan, int *started)
{
    HddFormatIo io = {NULL, readDisk, writeDisk, zeroDisk, flushDisk, apaDisk, progress};
    int ret, finish;
    *started = 0;
    packet.sectors = plan->sectors;
    hddInstallLog("FORMAT begin: capacity=%u sectors; ATA will be detached", (unsigned)plan->sectors);
    ret = call(HF_BEGIN, 0, 0, 64, 64);
    hddInstallLog("FORMAT begin returned %d", ret);
    if (ret < 0) return ret;
    *started = 1;
    ret = hddFormatExecute(plan, &io);
    hddInstallLog("FORMAT execute returned %d", ret);
    finish = hddInstallRecoveryFault() ? HDD_INSTALL_ATA_TIMEOUT : call(HF_FINISH, 0, 0, 64, 64);
    return ret < 0 ? ret : finish;
}

static int readApa(void *context, uint32_t lba, void *sector)
{
    hddAtaTransfer_t transfer __attribute__((aligned(64)));
    memset(&transfer, 0, sizeof(transfer));
    transfer.lba = lba; transfer.size = 1;
    return fileXioDevctl(context, HDIOC_READSECTOR, &transfer, sizeof(transfer), sector, 512);
}

int hddGetApaCapacity(uint32_t *sectors)
{
    int total = fileXioDevctl("hdd0:", HDIOC_TOTALSECTOR, NULL, 0, NULL, 0);
    if (total >= -4095 && total <= 0) return total ? total : -ENODEV;
    return hddApaLimit(readApa, "hdd0:", (uint32_t)total, sectors);
}

int hddCheckAllocation(uint32_t sectors)
{
    int total = fileXioDevctl("hdd0:", HDIOC_TOTALSECTOR, NULL, 0, NULL, 0);
    if (total >= -4095 && total <= 0) return total ? total : -ENODEV;
    return hddApaCanAllocate(readApa, "hdd0:", (uint32_t)total, sectors);
}

static int readPhysicalSector(void *ctx, uint32_t lba, void *sector)
{ return readDisk(ctx, lba, 1, sector); }

static uint32_t updateRead32(const unsigned char *p)
{ return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

int hddInstallUpdateDisk(HddFormatPlan *plan)
{
    unsigned char header[512] __attribute__((aligned(64)));
    int capacity = fileXioDevctl("hdd0:", HDIOC_TOTALSECTOR, NULL, 0, NULL, 0);
    if (capacity >= -4095 && capacity <= 0) return capacity ? capacity : -ENODEV;
    uint32_t limit, sectors = (uint32_t)capacity;
    int ret = hddApaLimit(readApa, "hdd0:", sectors, &limit);
    if (ret < 0) return ret;
    ret = readApa("hdd0:", 0, header);
    if (ret < 0) return ret;
    uint32_t start = updateRead32(header + 486), length = updateRead32(header + 490);
    uint32_t recovery = updateRead32(header + 470);
    if (memcmp(header + 224, "APAJ-A2\0", 8) || limit >= sectors || !start ||
        header[466] != 0x17 || header[482] != 0x07 || recovery != limit + 2048 ||
        updateRead32(header + 474) != 65536 || start != recovery + 65536 ||
        !length || (uint64_t)start + length > sectors) return -EINVAL;
    ret = readApa("hdd0:", start, header);
    if (ret < 0) return ret;
    if (memcmp(header + 3, "EXFAT   ", 8)) return -EINVAL;
    *plan = (HddFormatPlan){.kind = HDD_FORMAT_APA_JAIL, .sectors = sectors, .apa_sectors = limit,
                           .recovery_start = recovery, .exfat_start = start, .exfat_sectors = length,
                           .serial = updateRead32(header + 100)};
    return 0;
}

int hddInstallExistingDisk(HddFormatPlan *plan)
{
    unsigned char header[512] __attribute__((aligned(64)));
    int capacity = fileXioDevctl("hdd0:", HDIOC_TOTALSECTOR, NULL, 0, NULL, 0);
    if (capacity >= -4095 && capacity <= 0) return capacity ? capacity : -ENODEV;
    uint32_t limit, sectors = (uint32_t)capacity;
    int ret = hddApaLimit(readApa, "hdd0:", sectors, &limit);
    if (ret < 0) return ret;
    if (limit != sectors) return hddInstallUpdateDisk(plan);
    ret = readApa("hdd0:", 0, header);
    if (ret < 0) return ret;
    if (memcmp(header + 16, "__mbr", sizeof("__mbr")) || updateRead32(header + 72) != 1 ||
        updateRead32(header + 76) || updateRead32(header + 68) < 262144) return -EINVAL;
    /* Use the APA MBR creation time, which survives allocation and boot updates. */
    *plan = (HddFormatPlan){.kind = HDD_FORMAT_APA, .sectors = sectors, .apa_sectors = limit,
                           .serial = updateRead32(header + 80) ^ updateRead32(header + 84)};
    return 0;
}

int hddInstallUpdateMbrPresent(void)
{
    unsigned char header[512] __attribute__((aligned(64)));
    int ret = readApa("hdd0:", 0, header);
    if (ret < 0) return ret;
    uint32_t start = updateRead32(header + 304), length = updateRead32(header + 308);
    if (start < 8192 || length == 0 || length > 2048 || (uint64_t)start + length > updateRead32(header + 68))
        return 0;
    ret = readApa("hdd0:", start, header);
    return ret < 0 ? ret : !memcmp(header, "\x01\x00\x00\x04", 4);
}

static int mbrPointerMatches(uint32_t start, uint32_t sectors)
{
    unsigned char header[1024] __attribute__((aligned(64)));
    uint32_t installed_start, installed_sectors;
    int ret = readDisk(NULL, 0, 2, header);
    if (ret < 0) return ret;
    memcpy(&installed_start, header + 304, sizeof(installed_start));
    memcpy(&installed_sectors, header + 308, sizeof(installed_sectors));
    return installed_start == start && installed_sectors == sectors;
}

/* Retain the active bootstrap until the replacement has been written and
 * verified. Both slots lie inside the reserved __mbr partition. */
static int updateMbrSlot(uint32_t *slot)
{
    unsigned char header[1024] __attribute__((aligned(64)));
    uint32_t active, length, span;
    int ret = readDisk(NULL, 0, 2, header);
    if (ret < 0) return ret;
    memcpy(&active, header + 304, sizeof(active));
    memcpy(&length, header + 308, sizeof(length));
    memcpy(&span, header + 68, sizeof(span));
    if (span < 14336) return -EINVAL;
    for (uint32_t lba = 8192; lba < 14336; lba += 2048) {
        if (!length || active >= lba + 2048 || (uint64_t)active + length <= lba) {
            *slot = lba;
            return 0;
        }
    }
    return -EINVAL;
}

typedef struct {
    const HddFormatPlan *plan;
    int active;
} InstallRawSession;

static int startInstallRaw(InstallRawSession *session)
{
    const HddFormatPlan *plan = session->plan;
    uint32_t limit = 0;
    int ret;

    packet.sectors = plan->sectors;
    packet.write_limit = plan->exfat_start;
    hddInstallLog("RAW INSTALL begin capacity=%u write-limit=%u", (unsigned)plan->sectors, (unsigned)plan->exfat_start);
    ret = call(HF_INSTALL_BEGIN, 0, 0, 64, 64);
    hddInstallLog("RAW INSTALL begin returned %d", ret);
    if (ret < 0) return ret;
    session->active = 1;
    ret = hddApaLimit(readPhysicalSector, NULL, plan->sectors, &limit);
    hddInstallLog("APA boundary rc=%d limit=%u expected=%u", ret, (unsigned)limit,
                  (unsigned)(plan->kind == HDD_FORMAT_APA_JAIL ? plan->apa_sectors : plan->sectors));
    if (ret < 0) return ret;
    return limit == (plan->kind == HDD_FORMAT_APA_JAIL ? plan->apa_sectors : plan->sectors) ? 0 : -EINVAL;
}

static int stopInstallRaw(InstallRawSession *session)
{
    if (!session->active) return 0;
    session->active = 0;
    return hddInstallRecoveryFault() ? HDD_INSTALL_ATA_TIMEOUT : call(HF_FINISH, 0, 0, 64, 64);
}

static int openInstallMbr(const char *path, uint32_t *bytes)
{
    int fd = genOpen(path, FIO_O_RDONLY);
    if (fd < 0) return fd;
    s64 length = genLseek(fd, 0, SEEK_END);
    int ret = length >= 512 && length <= 1024 * 1024 && !(length % 512)
              && genLseek(fd, 0, SEEK_SET) == 0 ? 0 : -EINVAL;
    if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
    if (ret < 0) {
        genClose(fd);
        return ret;
    }
    *bytes = (uint32_t)length;
    return fd;
}

static int finishSoftware(const HddFormatPlan *plan, const char *mbr, int *started,
                          HddInstallPopulate populate, void *context, int existing)
{
    InstallRawSession session = {.plan = plan};
    HddFormatIo io = {NULL, readDisk, writeDisk, zeroDisk, flushDisk, apaDisk, progress};
    HddFormatPlan expected;
    unsigned char *buffer = NULL, *verify = NULL;
    uint32_t mbr_start = 8192;
    uint32_t bytes = 0, copied = 0, limit = 0;
    int fd = -1, ret = 0, finish, active_mbr = 0;
    if (!started) return -EINVAL;
    *started = 0;
    if (!plan || plan->kind == HDD_FORMAT_EXFAT) return -EINVAL;
    if (!existing && (hddFormatPlan(&expected, plan->kind, plan->sectors, plan->reserve_mb, plan->serial) < 0 ||
        memcmp(&expected, plan, sizeof(expected)))) return -EINVAL;
    if (!mbr && !populate && plan->kind != HDD_FORMAT_APA_JAIL) return 0;
    if (mbr) {
        hddInstallLog("Opening staged OSDMenu MBR %s", mbr);
        buffer = malloc(32768); verify = malloc(32768);
        if (!buffer || !verify) { ret = -ENOMEM; goto done; }
        fd = openInstallMbr(mbr, &bytes);
        if (fd < 0) { ret = fd; goto done; }
    }
    ret = startInstallRaw(&session);
    *started = session.active;
    if (ret < 0) goto finish;
    if (populate) {
        hddInstallLog("Starting PSBBN filesystem population");
        ret = populate(context, &io);
        hddInstallLog("PSBBN filesystem population rc=%d", ret);
        if (ret < 0) goto finish;
    }
    ret = hddInstallCancelFinish();
    if (ret < 0) goto finish;
    if (!existing) hddInstallPhase(HDD_INSTALL_PHASE_FINISH);
    if (mbr) {
        if (existing) {
            ret = updateMbrSlot(&mbr_start);
            if (ret < 0) goto finish;
        }
        ret = mbrPointerMatches(mbr_start, bytes / 512);
        if (ret < 0) goto finish;
        active_mbr = ret;
    }
    while (copied < bytes) {
        unsigned n = bytes - copied > 32768 ? 32768 : bytes - copied, read = 0;
        uint32_t lba = mbr_start + copied / 512;
        while (read < n) {
            int got = genRead(fd, buffer + read, n - read);
            if (got <= 0 || (unsigned)got > n - read) { ret = got < 0 ? got : -EIO; goto finish; }
            read += got;
        }
        if (!copied && memcmp(buffer, "\x01\x00\x00\x04", 4)) { ret = -EINVAL; goto finish; }
        if (active_mbr) {
            hddInstallStatus("Verifying active OSDMenu MBR", copied, bytes);
            ret = readDisk(NULL, lba, n / 512, verify);
            if (ret < 0) goto finish;
            /* If these bytes differ, rewrite from this sector onward.
             * The preceding sectors have already been verified. */
            active_mbr = !memcmp(buffer, verify, n);
        }
        if (!active_mbr) {
            hddInstallStatus("Installing OSDMenu MBR", copied, bytes);
            ret = writeDisk(NULL, lba, n / 512, buffer);
            if (ret >= 0) ret = readDisk(NULL, lba, n / 512, verify);
            if (ret < 0 || memcmp(buffer, verify, n)) { if (ret >= 0) ret = -EIO; goto finish; }
        }
        copied += n;
        hddInstallProgress("Installing OSDMenu MBR", copied, bytes);
        hddInstallOverall(copied, (uint64_t)bytes * 4);
    }
    /* Persist the software and MBR payload before exposing its APA pointer. */
    ret = flushDisk(NULL); if (ret < 0) goto finish;
    if (mbr && active_mbr) {
        hddInstallLog("OSDMenu MBR is already active and verified");
    } else if (mbr) {
        hddSetOsdMBR_t info;
        info.start = mbr_start; info.size = bytes / 512;
        /* Update through the existing driver so its APA cache and checksum
         * preserve the A2 signature and MBR partition table. */
        hddInstallLog("Activating verified OSDMenu MBR: LBA=%u bytes=%u", (unsigned)mbr_start, (unsigned)bytes);
        ret = fileXioDevctl("hdd0:", HDIOC_SETOSDMBR, &info, sizeof(info), NULL, 0);
        if (ret >= 0) ret = mbrPointerMatches(info.start, info.size);
        if (ret <= 0) { if (!ret) ret = -EIO; goto finish; }
        ret = hddApaLimit(readPhysicalSector, NULL, plan->sectors, &limit);
        if (ret < 0) goto finish;
    }
    if (!existing && plan->kind == HDD_FORMAT_APA_JAIL) {
        hddInstallLog("Refreshing A2 recovery snapshot");
        ret = hddFormatRecovery(plan, &io);
        hddInstallLog("Recovery snapshot rc=%d", ret);
    }
finish:
    hddInstallLog("Finishing raw install: rc=%d", ret);
    finish = stopInstallRaw(&session);
    hddInstallLog("Raw install flush/end rc=%d", finish);
    if (ret >= 0) ret = finish;
done:
    if (fd >= 0 && !hddInstallRecoveryFault()) { int closed = genClose(fd); if (ret >= 0 && closed < 0) ret = closed; }
    if (ret >= 0) hddInstallOverall(900, 1000);
    free(verify); free(buffer);
    return ret;
}

int hddInstallFinish(const HddFormatPlan *plan, const char *mbr, int *started,
                     HddInstallPopulate populate, void *context)
{
    return finishSoftware(plan, mbr, started, populate, context, 0);
}

int hddInstallFinishExisting(const HddFormatPlan *plan, const char *mbr, int *started,
                             HddInstallPopulate populate, void *context)
{
    if (!plan || !started || (plan->kind != HDD_FORMAT_APA && plan->kind != HDD_FORMAT_APA_JAIL)) return -EINVAL;
    if (plan->kind == HDD_FORMAT_APA && (plan->apa_sectors != plan->sectors || plan->exfat_start)) return -EINVAL;
    if (!mbr && !populate) { *started = 0; return 0; }
    return finishSoftware(plan, mbr, started, populate, context, 1);
}
