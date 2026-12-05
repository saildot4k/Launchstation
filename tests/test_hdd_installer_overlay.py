"""Exercise PSBBN component selection and interrupted updates on a host-backed disk."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
facade = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
typedef int64_t s64;
#define FIO_O_RDONLY O_RDONLY
#define FIO_O_RDWR O_RDWR
#define FIO_O_WRONLY O_WRONLY
#define FIO_O_CREAT O_CREAT
#define FIO_O_TRUNC O_TRUNC
static const char *host(const char *path) {
    assert(!strncmp(path, "ata0:/", 6));
    return path + 6;
}
static int genOpen(const char *path, int flags) {
    int fd = open(host(path), flags, 0600);
    return fd < 0 ? -errno : fd;
}
static int genClose(int fd) { return close(fd); }
static int genRead(int fd, void *data, unsigned size) { return read(fd, data, size); }
static int genWrite(int fd, void *data, unsigned size) { return write(fd, data, size); }
static s64 genLseek(int fd, s64 pos, int whence) { return lseek(fd, pos, whence); }
static int genRemove(const char *path) { return unlink(host(path)); }
static int fileXioRename(const char *from, const char *to) { return rename(host(from), host(to)); }
'''
fixture = r'''
#include "hdd_install_overlay.h"
#define STAGE "PSBBN_DP_UPDATE"
#define SUPER_LBA (262144 + 8192)
static unsigned char physical[3 * 4096];
static unsigned fail, writes;
int hddInstallRecoveryFault(void) { return 0; }
void hddInstallStatus(const char *s, int done, int total) { (void)s; (void)done; (void)total; }
void hddInstallProgress(const char *s, int done, int total) { (void)s; (void)done; (void)total; }
static int diskRead(void *ctx, uint32_t lba, unsigned n, void *data) {
    (void)ctx;
    assert(lba >= SUPER_LBA && lba - SUPER_LBA + n <= 24);
    memcpy(data, physical + (lba - SUPER_LBA) * 512, n * 512);
    return 0;
}
static int diskWrite(void *ctx, uint32_t lba, unsigned n, const void *data) {
    (void)ctx;
    if (fail && lba != SUPER_LBA) return -EIO;
    assert(lba >= SUPER_LBA && lba - SUPER_LBA + n <= 24);
    memcpy(physical + (lba - SUPER_LBA) * 512, data, n * 512);
    writes++;
    return 0;
}
static int diskFlush(void *ctx) { (void)ctx; return 0; }
static void testSelection(void) {
    HddInstall in = {.flags = HDD_INSTALL_PSBBN | HDD_INSTALL_HOSD};
    strcpy(in.language.code, "eng");
    strcpy(in.archives[0], "psbbn-definitive-patch-v5.0.0.tar.gz");
    strcpy(in.archives[1], "language-pak-eng-v4.3.0.tar.gz");
    strcpy(in.update_have[0], "5.0.0");
    strcpy(in.update_have[1], "4.3.0");
    strcpy(in.update_osd[0], "1.3.0");
    strcpy(in.update_osd[1], "1.3.0");
    selectUpdates(&in, "1.3.0", 1, 1);
    assert(!in.update_assets);
    selectUpdates(&in, "1.3.0", 0, 1);
    assert(in.update_assets == (1u << HI_MBR));
    in.update_assets = 0;
    strcpy(in.update_osd[0], "1.2.9");
    selectUpdates(&in, "1.3.0", 1, 1);
    assert(in.update_assets == (1u << HI_HOSD));
    in.update_assets = 0;
    strcpy(in.update_osd[0], "1.4.0");
    strcpy(in.update_have[1], "4.2.9");
    selectUpdates(&in, "1.3.0", 1, 1);
    assert(in.update_assets == (1u << HI_LANGUAGE));
    in.update_assets = 0;
    strcpy(in.update_have[0], "4.3.0");
    strcpy(in.update_have[1], "4.3.0");
    selectUpdates(&in, "1.3.0", 1, 1);
    assert(in.update_assets == ((1u << HI_SYSTEM) | (1u << HI_LANGUAGE)));
}
int main(void) {
    testSelection();
    HddInstall install = {.update_serial = 135};
    HddFormatIo disk = {NULL, diskRead, diskWrite, NULL, diskFlush, NULL, NULL}, staged;
    HddInstallOverlay *overlay;
    unsigned char change[2 * 4096], readback[sizeof(change)], super[4096];
    install.linux[0].start = 262144;
    install.linux[0].sectors = 262144;
    physical[1080] = 0x53;
    physical[1081] = 0xef;
    physical[1082] = 1;
    memcpy(super, physical, sizeof(super));
    super[2048] = 42;
    memset(change, 0xc3, sizeof(change));
    assert(mkdir(STAGE, 0700) == 0);
    assert(hddInstallOverlayOpen(&overlay, &install, &disk, &staged) == 0);
    assert(staged.write(staged.context, SUPER_LBA + 8, 16, change) == 0);
    assert(staged.write(staged.context, SUPER_LBA, 8, super) == 0);
    assert(staged.read(staged.context, SUPER_LBA + 8, 16, readback) == 0);
    assert(!memcmp(readback, change, sizeof(change)) && !writes && physical[4096] == 0);
    assert(hddInstallOverlaySeal(overlay) == 0);
    hddInstallOverlayFree(overlay);

    install.update_serial++;
    assert(hddInstallOverlayReplay(&install, &disk) == -EINVAL && !writes);
    install.update_serial--;
    int fd = open(STAGE "/EXT2.DAT", O_RDWR);
    unsigned char bad = 0x55;
    assert(fd >= 0 && pwrite(fd, &bad, 1, 0) == 1);
    assert(hddInstallOverlayReplay(&install, &disk) == -EIO && !writes);
    assert(pwrite(fd, change, 1, 0) == 1 && close(fd) == 0);
    fail = 1;
    assert(hddInstallOverlayReplay(&install, &disk) == -EIO);
    assert(writes == 1 && physical[1082] == 2 && physical[2048] == 0);
    assert(access(STAGE "/EXT2.IDX", F_OK) == 0);
    fail = 0;
    assert(hddInstallOverlayReplay(&install, &disk) == 0);
    assert(!memcmp(physical, super, sizeof(super)));
    assert(!memcmp(physical + sizeof(super), change, sizeof(change)));
    assert(access(STAGE "/EXT2.IDX", F_OK) < 0 && access(STAGE "/EXT2.DAT", F_OK) < 0);
    assert(hddInstallOverlayReplay(&install, &disk) == 0);
    puts("PASS: PSBBN staging leaves the disk untouched and a verified journal replays interrupted commits");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='hdd-overlay-') as work:
    work = Path(work)
    production = (root / 'src/hdd_install_overlay.c').read_text().replace('#include "launchelf.h"', '')
    backend = (root / 'src/hdd_install_ps2.c').read_text()
    versions = backend[backend.index('static unsigned versionParts('):backend.index('static int validLanguage(')]
    versions = versions.replace('#endif', '')
    selection = backend[backend.index('static void selectUpdates('):backend.index('static int downloadUpdates(')]
    (work / 'test.c').write_text(facade + production + versions + selection + fixture)
    subprocess.run(['gcc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                    '-I', str(root / 'include'), str(work / 'test.c'), str(root / 'src/hdd_install_plan.c'), '-lz', '-o', str(work / 'test')], check=True)
    subprocess.run([str(work / 'test')], cwd=work, check=True)
