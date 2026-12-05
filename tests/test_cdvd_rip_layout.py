"""Check CD/VCD and HDLoader layouts and the title suggested for a rip."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
dashboard = (root / "src/dash_cdvd_rip.c").read_text()
validate = dashboard[dashboard.index("static const char invalidFilenameChars[]"):
                     dashboard.index("typedef struct {\n    DashGameMetadata")].split("#if defined", 1)[0]
apply_title = dashboard[dashboard.index("static void applyRipTitle("):
                        dashboard.index("static void lookupRipTitle(")]
progress = dashboard[dashboard.index("static DashTransferStats ripTransferStats("):
                     dashboard.index("static int outputDevice(")]
destinations = dashboard[dashboard.index("static int outputDevice("):
                         dashboard.index("static const char invalidFilenameChars[]")]
pops_folder = dashboard[dashboard.index("static int ripMemoryCardPath("):
                        dashboard.index("static int copyDiscFile(")]
header = (root / "include/dash.h").read_text()
stats_type = header[header.index("typedef struct\n{\n\tu64 written_total;"):
                    header.index("} DashTransferStats;") + len("} DashTransferStats;")]
choose = dashboard[dashboard.index("static void chooseRip("):]
assert choose.index("suggestRipTitle(job)") < choose.index("loadHddModules()")
assert choose.index("suggestRipTitle(job)") < choose.index("chooseRipFolder(job)")
assert 'dashWorkerSubmit("Reading disc", DASH_JOB_SKIP_MC_WAIT, probeDisc,' in choose
assert 'dashWorkerSubmit("Ripping disc", 0, ripDisc,' in choose
assert (choose.index("dashWorkerAwait(id, \"Reading disc\"") < choose.index("filerRootMcPollIdle()")
        < min(choose.index("loadHddModules()"), choose.index("chooseRipFolder(job)")))
program = r'''
#include "cdvd_rip.h"
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#define MAX_PATH 1025
#define DASH_IN_BACK 1
enum { RIP_ISO, RIP_HDL, RIP_BIN, RIP_VCD };
typedef uint64_t u64;
typedef struct {
    RipLayout layout;
    char title[65], id[12], output[MAX_PATH], partition[33], folder[MAX_PATH];
    int format, cancel;
} DiscRip;
typedef struct { int pressed; } DashInput;
''' + stats_type + r'''

static int step, frames, closed;
static int ps1(const DiscRip *job) { return job->format == RIP_BIN; }
static u64 Timer(void) { return (u64)step * 1000; }
static int dashWorkerDone(int id) { assert(id == 1); return step == 4; }
static void dashWorkerPump(void) { step++; }
static void dashInputPoll(DashInput *in) { in->pressed = step == 3 ? DASH_IN_BACK : 0; }
static void dashWorkerGetStatus(char *text, int size, int *done, int *total) {
    assert(!text && !size);
    *done = step == 2 ? 512 : 0;
    *total = step == 2 ? 1024 : 0;
}
static void dashLoadingTransferFrame(const char *title, const char *path, int done, int total,
                                     const DashTransferStats *stats, int cancelling) {
    assert(!strcmp(title, "Ripping disc"));
    assert(!strcmp(path, "SLUS_123.45  hdd0:/Game.iso"));
    assert(total == 1024 && done == (step == 1 ? 0 : 512));
    assert(cancelling == (step == 3));
    if (step == 1) assert(stats->average_speed == -1 && stats->remaining_seconds == -1);
    if (step == 2) assert(stats->average_speed == 524288 && stats->remaining_seconds == 2);
    frames++;
}
static void dashLoadingEnd(void) { assert(dashWorkerDone(1)); closed++; }

static struct { int HOSTwrite; } settings, *setting = &settings;
static const char *picked_folder;
static int dashPickFolderFiltered(const char *title, int (*filter)(const char *), char *out, int size) {
    assert(title);
    if (filter(picked_folder) != 2) return 0;
    assert(snprintf(out, size, "%s", picked_folder) < size);
    return 1;
}

typedef struct { int mode; } iox_stat_t;
#define FIO_S_ISDIR(mode) ((mode) == 1)
static int mkdir_calls, directory_status = -ENOENT;
static int genFixPath(const char *path, char *out) {
    assert(!strcmp(path, "usb0:/POPS/"));
    strcpy(out, "mass0:POPS/");
    return 0;
}
static int genGetStat(const char *path, iox_stat_t *stat) {
    assert(!strcmp(path, "mass0:POPS"));
    stat->mode = directory_status;
    return directory_status < 0 ? directory_status : 0;
}
static int genMkdir(const char *path, int mode) {
    assert(!strcmp(path, "mass0:POPS") && mode == 0777);
    mkdir_calls++;
    directory_status = 1;
    return 0;
}
static int genDopen(char *path) { (void)path; return -ENOTSUP; }
static int genDclose(int fd) { (void)fd; return 0; }
''' + validate + apply_title + progress + pops_folder + destinations + r'''

static void checkDestinations(void) {
    DiscRip job = {.format = RIP_VCD};
    assert(vcdDestination("hdd0:/") == 1);
    assert(!vcdDestination("hdd0:/__common/"));
    assert(!vcdDestination("hdd0:/__.POPS/subdir/"));
    assert(!vcdDestination("hdd0:/__POPS1/"));
    assert(!vcdDestination("hdd0:/__.POPS12extra/"));
    assert(!vcdDestination("hdd0:/__.POPS2/subdir/"));
    assert(!vcdDestination("usb0:/games/"));
    assert(!vcdDestination("host:/"));
    setting->HOSTwrite = 1;
    assert(vcdDestination("host:/") == 2);

    picked_folder = "usb0:/";
    assert(chooseRipFolder(&job) && !strcmp(job.folder, "usb0:/POPS/"));
    assert(ensureRipPopsDirectory(job.folder) == 0 && mkdir_calls == 1);
    assert(ensureRipPopsDirectory(job.folder) == 0 && mkdir_calls == 1);
    directory_status = 0;
    assert(ensureRipPopsDirectory(job.folder) == -ENOTDIR && mkdir_calls == 1);

    picked_folder = "hdd0:/__.POPS/";
    assert(chooseRipFolder(&job) && !strcmp(job.folder, picked_folder));
    picked_folder = "hdd0:/__.POPS1/";
    assert(chooseRipFolder(&job) && !strcmp(job.folder, picked_folder));
    picked_folder = "hdd0:/__.POPS12/";
    assert(chooseRipFolder(&job) && !strcmp(job.folder, picked_folder));
    for (int format = RIP_BIN; format <= RIP_VCD; format++) {
        job.format = format;
        picked_folder = "mc0:/";
        assert(!chooseRipFolder(&job));
        picked_folder = "mc1:/games/";
        assert(!chooseRipFolder(&job));
        picked_folder = "vmc0:/";
        assert(!chooseRipFolder(&job));
    }
    job.format = RIP_BIN;
    picked_folder = "usb0:/games/";
    assert(chooseRipFolder(&job) && !strcmp(job.folder, picked_folder));
}

static uint32_t le32(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int main(void) {
    checkDestinations();
    DiscRip job = {.title = "SLUS_123.45", .format = RIP_ISO};
    applyRipTitle(&job, "  .Game: C\303\263ver / Part 2? .  ");
    assert(!strcmp(job.title, "Game Cover Part 2"));
    for (int format = RIP_BIN; format <= RIP_VCD; format++) {
        job.format = format;
        applyRipTitle(&job, "Name/Subtitle");
        assert(!strcmp(job.title, "Name Subtitle"));
    }
    job.format = RIP_HDL;
    applyRipTitle(&job, "  .Game: C\303\263ver  ");
    assert(!strcmp(job.title, ".Game: Cover"));
    assert(!validTitle("Name/Subtitle", 1) && validTitle("Name/Subtitle", 0));
    assert(!validTitle("Game\177title", 0));
    job.format = RIP_ISO;
    strcpy(job.title, "SLUS_123.45");
    applyRipTitle(&job, "./:?");
    assert(!strcmp(job.title, "SLUS_123.45"));

    DashTransferStats rates = ripTransferStats(2500000, 4500000, RIP_ISO_SECTOR_SIZE, 2000000);
    assert(rates.written_total == 5120000000ULL && rates.average_speed == 2560000);
    assert(rates.remaining_seconds == 1600);
    rates = ripTransferStats(750, 751, RIP_CD_RAW_SIZE, 1000);
    assert(rates.average_speed == 1764000 && rates.remaining_seconds == 1);
    rates = ripTransferStats(750, 750, RIP_CD_RAW_SIZE, 999);
    assert(rates.average_speed == -1 && rates.remaining_seconds == 0);

    job.layout.sectors = 1024;
    strcpy(job.id, "SLUS_123.45");
    strcpy(job.title, "Game");
    strcpy(job.output, "hdd0:/Game.iso");
    awaitRip(1, &job);
    assert(job.cancel && frames == 3 && closed == 1);

    RipLayout disc = {0};
    uint8_t toc[1024] = {
        [2] = 0xa0, [7] = 1, [12] = 0xa1, [17] = 2, [22] = 0xa2,
        [27] = 0x20, [28] = 0x02, [29] = 0x03,
        [30] = 0x41, [32] = 1, [38] = 2,
        [40] = 0x01, [42] = 2, [47] = 0x10, [48] = 0x02
    };
    assert(ripParseCdToc(toc, &disc) == 0);
    assert(disc.track_count == 2 && disc.sectors == 90003);
    assert(disc.tracks[0].lba == 0 && disc.tracks[0].control == 4);
    assert(disc.tracks[1].lba == 45000 && disc.tracks[1].control == 0);

    uint8_t header[2048];
    ripVcdHeader(&disc, header);
    assert(!memcmp(header + 0x400, "kHn ", 4));
    assert(le32(header + 0x408) == 90003 && le32(header + 0x40c) == 90003);
    assert(!memcmp(header + 27, toc + 27, 3));
    assert(header[8] == 0x20 && header[10] == 1 && header[17] == 2);
    assert(header[38] == 0 && header[47] == 0x10 && header[48] == 0);

    toc[48] = 0x60;
    assert(ripParseCdToc(toc, &disc) == -EINVAL);
    toc[17] = 0;
    assert(ripParseCdToc(toc, &disc) == -EINVAL);
    toc[17] = 2;
    toc[48] = 2;

    uint8_t pvd[2048] = {1, 'C', 'D', '0', '0', '1', 1, [80] = 0x34,
                         [81] = 0x12, [86] = 0x12, [87] = 0x34};
    assert(ripIsoVolumeSectors(pvd) == 0x1234);
    pvd[87] ^= 1;
    assert(ripIsoVolumeSectors(pvd) == 0);

    /* First full HDL extent is 124 MiB, then a partial subpartition. */
    RipHdlExtent blocks[] = {{0x82000, 63488}, {0x100800, 26515}};
    disc.layer_break = 65536;
    job.format = RIP_HDL;
    applyRipTitle(&job, "Example: Disc 2");
    assert(ripHdlHeader(header, &disc, 1, job.title, "SLUS_123.45", blocks, 2) == 0);
    assert(le32(header) == 0xdeadfeed && le32(header + 4) == 0x10000);
    assert(!strcmp((char *)header + 8, "Example: Disc 2") && !strcmp((char *)header + 0xac, "SLUS_123.45"));
    assert(le32(header + 0xe8) == 65536 && header[0xec] == 0x14 && header[0xf0] == 2);
    assert(le32(header + 0xf5) == 0 && le32(header + 0xf9) == 0x820);
    assert(le32(header + 0xfd) == 63488 * 8);
    assert(le32(header + 0x101) == 248 && le32(header + 0x105) == 0x1008);
    assert(le32(header + 0x109) == 26515 * 8);
    blocks[1].sectors--;
    assert(ripHdlHeader(header, &disc, 0, "Example", "SLUS_123.45", blocks, 2) == -EINVAL);
    blocks[1].sectors++;
    blocks[0].lba++;
    assert(ripHdlHeader(header, &disc, 0, "Example", "SLUS_123.45", blocks, 2) == -EINVAL);
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="cdvd-layout-") as tmp:
    source = Path(tmp) / "test.c"
    binary = Path(tmp) / "test"
    source.write_text(program)
    subprocess.run(["gcc", "-std=c99", "-Wall", "-Wextra", "-Werror", "-I", str(root / "include"),
                    str(source), str(root / "src/cdvd_rip_layout.c"), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=10)
