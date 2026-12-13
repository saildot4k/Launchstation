#include "launchelf.h"
#include "hdd_install.h"
#include "https_client.h"
#include "install_archive.h"
#include "save_archive.h"
#include "save_sign.h"
#include "hdd_header_injector.h"
#include "dash_internal.h"
#include "hdd_install_recovery.h"
#include "hdd_install_resume.h"

#include <ctype.h>
#include <malloc.h>
#include <time.h>
#define EXTRAS_URL "https://archive.org/download/psbbn-definitive-english-patch-v2/extras.zip"
/* Immutable archive referenced by DP's HOSDMenu-Installer.sh. Recorded from
 * https://archive.org/metadata/psbbn-definitive-english-patch-v2 . */
#define EXTRAS_SIZE 5034301u
#define EMBER_DEP_URL "https://archive.org/download/psbbn-definitive-project-dependencies/dep.zip"
#define EMBER_BIOS_PATH "ata0:/Ember/bios.bin"

static const char *const app_folders[] = {"APP_WLE-R3Z", "SYS_R3CONFIGURATOR"};
static const char *const app_boot[] = {"WLE-R3Z.ELF", "r3configurator.elf"};
static const char *const app_names[] = {"wLaunchELF-R3Z", "R3CONFIGURATOR"};
static const char *const app_partitions[] = {"PP.APP_WLE-R3Z", "PP.SYS_R3CONFIGURATOR"};

static int makeDirectory(const char *path, int visible);
static int makeParents(char *path);

static int pathJoin(char *out, size_t capacity, const char *parent, const char *leaf)
{
    size_t n = strlen(parent);
    return snprintf(out, capacity, "%s%s%s", parent, n && parent[n - 1] == '/' ? "" : "/", leaf) < (int)capacity ? 0 : -ENAMETOOLONG;
}
static int readAll(int fd, void *data, unsigned size)
{
    unsigned done = 0;
    while (done < size) {
        int n = genRead(fd, (unsigned char *)data + done, size - done);
        if (n <= 0 || (unsigned)n > size - done) return n < 0 ? n : -EIO;
        done += n;
    }
    return 0;
}
static int writeAll(int fd, const void *data, unsigned size)
{
    unsigned done = 0;
    while (done < size) {
        int n = genWrite(fd, (void *)((const unsigned char *)data + done), size - done);
        if (n <= 0 || (unsigned)n > size - done) return n < 0 ? n : -EIO;
        done += n;
    }
    return 0;
}
static int closeResult(int fd, int result)
{
    if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
    int closed = genClose(fd);
    return result < 0 ? result : closed < 0 ? closed : 0;
}
/* Short sibling names also work when the destination uses a full-length leaf.
 * Keep the names stable so a retry can recover an interrupted FAT replacement. */
static int outputPath(const char *path, char scratch[MAX_PATH], const char *suffix)
{
    const char *leaf = strrchr(path, '/');
    uint32_t a = 2166136261u, b = 5381;
    if (!leaf) return -EINVAL;
    leaf++;
    if (!*leaf || !strncasecmp(leaf, ".LSINST-", 8)) return -EINVAL;
    for (const unsigned char *p = (const unsigned char *)leaf; *p; p++) {
        a = (a ^ *p) * 16777619u;
        b = b * 33 ^ *p;
    }
    int n = snprintf(scratch, MAX_PATH, "%.*s.LSINST-%08x%08x.%s", (int)(leaf - path), path,
                     (unsigned)a, (unsigned)b, suffix);
    return n < 0 || n >= MAX_PATH ? -ENAMETOOLONG : 0;
}
static int outputExists(const char *path)
{
    iox_stat_t st;
    if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
    int ret = genGetStat(path, &st);
    if (ret < 0) return ret == -ENOENT ? 0 : ret;
    return FIO_S_ISREG(st.mode) ? 1 : -EEXIST;
}
int hddInstallOutputOpen(const char *path, int replace)
{
    char scratch[MAX_PATH], backup[MAX_PATH];
    int ret = outputPath(path, scratch, "new");
    if (ret < 0) return ret;
    int present = outputExists(path);
    if (present < 0) return present;
    if (!strncmp(path, "ata", 3)) {
        ret = outputPath(path, backup, "old");
        if (ret < 0) return ret;
        ret = outputExists(backup);
        if (ret < 0) return ret;
        if (ret) {
            ret = present ? genRemove(backup) : fileXioRename(backup, path);
            if (ret < 0) return ret;
            present = 1;
        }
    }
    if (present && !replace) return -EEXIST;
    ret = outputExists(scratch);
    if (ret < 0) return ret;
    return genOpen(scratch, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_TRUNC);
}
int hddInstallOutputFinish(const char *path, int replace, int result)
{
    char scratch[MAX_PATH], backup[MAX_PATH];
    int ret = outputPath(path, scratch, "new"), saved = 0;
    if (ret < 0) return result < 0 ? result : ret;
    if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
    if (result >= 0) {
        int present = outputExists(path);
        if (present < 0) result = present;
        else if (present && !replace) result = -EEXIST;
        /* PFS can rename over a file. FAT needs the old name moved aside. */
        else if (present && !strncmp(path, "ata", 3)) {
            result = outputPath(path, backup, "old");
            if (result >= 0) result = fileXioRename(path, backup);
            saved = result >= 0;
        }
        if (result >= 0 && !hddInstallRecoveryFault()) result = fileXioRename(scratch, path);
        if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
        if (saved) {
            if (result >= 0) return genRemove(backup);
            /* If restoration fails, the next open can recover the backup. */
            if (fileXioRename(backup, path) < 0) hddInstallLog("Could not restore %s", path);
        }
        if (result >= 0) return 0;
    }
    if (!hddInstallRecoveryFault()) genRemove(scratch);
    return result;
}
void hddInstallRelease(HddInstall *in)
{
    free(in->ca_data); in->ca_data = NULL; in->ca_size = 0;
    free(in->launcher_files); in->launcher_files = NULL; in->launcher_count = 0;
}
int hddInstallLoadCa(HddInstall *in)
{
    s64 size;
    int fd, ret;
    free(in->ca_data); in->ca_data = NULL; in->ca_size = 0;
    hddInstallLog("Reading CA bundle: %s", in->ca_path[0] ? in->ca_path : "embedded");
#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
    if (!in->ca_path[0]) {
        in->ca_data = httpsLoadCaBundle(in->ca_path, &in->ca_size);
        return in->ca_data ? 0 : -ENOMEM;
    }
#endif
    fd = genOpen(in->ca_path, FIO_O_RDONLY);
    if (fd < 0) return fd;
    size = genLseek(fd, 0, SEEK_END);
    if (size <= 0 || size > 256 * 1024 || genLseek(fd, 0, SEEK_SET) != 0) return closeResult(fd, -EINVAL);
    in->ca_data = malloc((unsigned)size);
    if (!in->ca_data) return closeResult(fd, -ENOMEM);
    ret = closeResult(fd, readAll(fd, in->ca_data, (unsigned)size));
    if (ret < 0) { free(in->ca_data); in->ca_data = NULL; return ret; }
    in->ca_size = (unsigned)size;
    hddInstallLog("CA snapshot ready: %u bytes in EE memory", in->ca_size);
    return 0;
}
int hddInstallMountStage(HddInstall *in)
{
    return in->stage_on_ata ? 0 : fileXioMount("pfs2:", "hdd0:__common", FIO_MT_RDWR);
}
int hddInstallUnmountStage(HddInstall *in)
{
    if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
    return in->stage_on_ata ? 0 : fileXioUmount("pfs2:");
}
int hddInstallCreateStage(HddInstall *in)
{
    char path[MAX_PATH];
    int fd, ret;
    if (!in->ca_data || !in->ca_size || !in->stage[0]) return -EINVAL;
    /* Claim only a new staging directory or a cache owned by this session. */
    hddInstallLog("Creating download folder: %s", in->stage);
    ret = in->owned && (in->recovery_attempts || in->resumed) ? hddInstallFindStage(in) : genMkdir(in->stage, 0777);
    hddInstallLog("mkdir download folder rc=%d", ret);
    if (ret < 0) return ret;
    ret = in->owned && (in->recovery_attempts || in->resumed) ? 0 : hddInstallClaimStage(in);
    if (ret < 0) { genRmdir(in->stage); return ret; }
    if (pathJoin(path, sizeof(path), in->stage, "INSTALL_CA.PEM") < 0) return -ENAMETOOLONG;
    fd = genOpen(path, FIO_O_WRONLY | FIO_O_CREAT | ((in->recovery_attempts || in->resumed) ? FIO_O_TRUNC : FIO_O_EXCL));
    if (fd < 0) return fd;
    ret = closeResult(fd, writeAll(fd, in->ca_data, in->ca_size));
    if (ret >= 0) {
        if (strlen(path) >= sizeof(in->ca_path)) return -ENAMETOOLONG;
        strcpy(in->ca_path, path); in->stage_ready = 1; hddInstallRelease(in);
    }
    hddInstallLog("CA copy to %s rc=%d", path, ret);
    hddInstallLogFlush(in);
    return ret < 0 ? ret : hddInstallResumeSave(in);
}
static int checkFileSize(HddInstall *in, const char *name, uint32_t size)
{
    char path[MAX_PATH];
    int fd;
    if (pathJoin(path, sizeof(path), in->stage, name) < 0) return -ENAMETOOLONG;
    fd = genOpen(path, FIO_O_RDONLY);
    if (fd < 0) return fd;
    return closeResult(fd, genLseek(fd, 0, SEEK_END) == size ? 0 : -EIO);
}
/* Keep old manifest indices intact for numbered-cache adoption and resume,
 * but do not fetch, check or install their obsolete license entries. */
static int launcherLicense(const char *path)
{ return !strncmp(path, "scripts/licenses/", sizeof("scripts/licenses/") - 1); }
static int launcherStageName(const char *source, char name[192])
{
    static const struct { const char *remote, *local; } roots[] = {
        {"scripts/assets/Ember/", "Ember/"}, {"scripts/assets/OPL/", "OPL/"}, {"scripts/assets/NHDDL/", "NHDDL/"},
        {"scripts/assets/neutrino/", "Neutrino/"}, {"icons/", "Icons/"},
        {"scripts/licenses/", "Licenses/"}
    };
    for (unsigned i = 0; i < sizeof(roots) / sizeof(roots[0]); i++) {
        size_t n = strlen(roots[i].remote);
        if (strncmp(source, roots[i].remote, n)) continue;
        const char *relative = source + n;
        if (!*relative || strspn(relative, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-/") != strlen(relative)) return -EINVAL;
        for (const char *p = relative; *p;) {
            const char *end = strchr(p, '/'); size_t length = end ? (size_t)(end - p) : strlen(p);
            if (!length || (length == 1 && *p == '.') || (length == 2 && !memcmp(p, "..", 2)) || (end && !end[1])) return -EINVAL;
            p += length + !!end;
        }
        return snprintf(name, 192, "%s%s", roots[i].local, relative) < 192 ? 0 : -ENAMETOOLONG;
    }
    return -EINVAL;
}
/* Only used to adopt/clean caches from builds with numbered staging files. */
static void legacyLauncherStageName(unsigned index, char name[32])
{ snprintf(name, 32, "launcher-%03u.bin", index); }
static int findLauncher(const HddInstall *in, const char *path)
{
    for (unsigned i = 0; i < in->launcher_count; i++) if (!strcmp(in->launcher_files[i].path, path)) return (int)i;
    return -ENOENT;
}
static const char *launcherIcon(const HddInstall *in)
{ return in->game_launcher >= HDD_GAME_RIPTOPL ? "icons/ico/APP_RIPTOPL_LST.ico" : in->game_launcher == HDD_GAME_NEUTRINO ? "icons/ico/APP_NHDDL_LST.ico" : "icons/ico/APP_OPL_LST.ico"; }
static const char *launcherArt(const HddInstall *in)
{ return in->game_launcher >= HDD_GAME_RIPTOPL ? "icons/art/APP_RIPTOPL.png" : in->game_launcher == HDD_GAME_NEUTRINO ? "icons/art/APP_NHDDL.png" : "icons/art/APP_OPL.png"; }
static const char *const launcher_required[] = {
        "scripts/assets/OPL/OPNPS2LD.ELF", "scripts/assets/NHDDL/nhddl.elf", "scripts/assets/neutrino/neutrino.elf",
        "scripts/assets/neutrino/config/system.toml", "scripts/assets/neutrino/version.txt",
        "scripts/assets/OPL/version.txt", "scripts/assets/NHDDL/version.txt"
};
static const char *const riptopl_required[] = {
    "scripts/assets/OPL/RIPTOPL-RA-UNPAKT.ELF", "scripts/assets/Ember/ember.elf", "scripts/assets/neutrino/neutrino.elf",
    "scripts/assets/Ember/version.txt", "scripts/assets/OPL/version.txt", "scripts/assets/neutrino/version.txt",
    "scripts/assets/neutrino/config/system.toml"
};
static int launcherManifest(HddInstall *in)
{
    if (!in->launcher_files || !in->launcher_count || in->launcher_count > HDD_INSTALL_LAUNCHER_FILES ||
        in->game_launcher > HDD_GAME_RIPTOPL_NEUTRINO) return -EINVAL;
    const char *const *required = in->game_launcher >= HDD_GAME_RIPTOPL ? riptopl_required : launcher_required;
    unsigned count = in->game_launcher >= HDD_GAME_RIPTOPL ? sizeof(riptopl_required) / sizeof(*riptopl_required) : sizeof(launcher_required) / sizeof(*launcher_required);
    for (unsigned i = 0; i < count; i++) {
        int index = findLauncher(in, required[i]);
        if (index < 0 || !in->launcher_files[index].size) {
            hddInstallLog("Missing/empty launcher asset: %s", required[i]); return -ENOENT;
        }
    }
    if (findLauncher(in, launcherIcon(in)) < 0 || findLauncher(in, launcherArt(in)) < 0) return -ENOENT;
    return 0;
}
static int checkLaunchers(HddInstall *in)
{
    int ready;
    if (!(in->flags & HDD_INSTALL_JAIL_SOFTWARE)) return 0;
    ready = launcherManifest(in); if (ready < 0) return ready;
    for (unsigned i = 0; i < in->launcher_count; i++) {
        if (launcherLicense(in->launcher_files[i].path)) continue;
        char name[192]; int ret = launcherStageName(in->launcher_files[i].path, name);
        if (ret < 0) return ret;
        ret = checkFileSize(in, name, in->launcher_files[i].size);
        if (ret < 0) return ret;
        if (!strcmp(in->launcher_files[i].path, launcher_required[0]) || !strcmp(in->launcher_files[i].path, launcher_required[1]) ||
            !strcmp(in->launcher_files[i].path, launcher_required[2]) ||
            !strcmp(in->launcher_files[i].path, riptopl_required[0]) || !strcmp(in->launcher_files[i].path, riptopl_required[1])) {
            char path[MAX_PATH]; unsigned char header[52]; int fd;
            if (in->launcher_files[i].size < sizeof(header) || pathJoin(path, sizeof(path), in->stage, name) < 0) return -EINVAL;
            fd = genOpen(path, FIO_O_RDONLY); if (fd < 0) return fd;
            ret = closeResult(fd, readAll(fd, header, sizeof(header)));
            if (ret < 0) return ret;
            if (memcmp(header, "\x7f" "ELF\x01\x01", 6) || header[18] != 8) return -EINVAL;
        }
    }
    return 0;
}
static int safeLeaf(const char *name)
{
    if (!name || !*name || !strcmp(name, ".") || !strcmp(name, "..")) return 0;
    for (; *name; name++) if ((unsigned char)*name < 32 || strchr("/\\:", *name)) return 0;
    return 1;
}
static int loadApp(HddInstall *in, unsigned index, SaveArchive *save, uint8_t **data)
{
    char path[MAX_PATH];
    int fd, ret, boot = 0, title = 0, icon = 0;
    unsigned asset = index ? HI_R3CONFIG : HI_WLE;
    memset(save, 0, sizeof(*save)); *data = NULL;
    if (pathJoin(path, sizeof(path), in->stage, hddInstallAssetName(asset)) < 0) return -ENAMETOOLONG;
    *data = malloc(in->sizes[asset]);
    if (!*data) return -ENOMEM;
    fd = genOpen(path, FIO_O_RDONLY);
    if (fd < 0) { free(*data); *data = NULL; return fd; }
    ret = closeResult(fd, readAll(fd, *data, in->sizes[asset]));
    if (ret < 0 || !saveArchiveParse(save, *data, in->sizes[asset], path) ||
        save->ps1 || strcmp(save->folder.name, app_folders[index])) goto invalid;
    for (unsigned i = 0; i < save->count; i++) {
        SaveArchiveEntry *entry = &save->files[i];
        if (!safeLeaf(entry->name)) goto invalid;
        for (unsigned j = 0; j < i; j++) if (!strcmp(entry->name, save->files[j].name)) goto invalid;
        if (!strcmp(entry->name, app_boot[index]))
            boot = entry->size >= 52 && !memcmp(entry->data, "\x7f" "ELF\x01\x01", 6) && entry->data[18] == 8;
        if (!strcmp(entry->name, "title.cfg")) title = entry->size > 0 && entry->size <= 16384;
        if (!strcmp(entry->name, "list.icn")) icon = entry->size > 0 && entry->size < 1024 * 1024;
    }
    if (boot && title && icon) return 0;
invalid:
    saveArchiveFree(save); free(*data); *data = NULL;
    return ret < 0 ? ret : -EINVAL;
}

enum { ZIP_IO_BLOCK = 16 * 1024, ZIP_DISK_SECTOR = 512 };
typedef struct {
    int input, output;
    unsigned char *buffer;
    uint32_t size, read_offset, write_offset;
    unsigned read_size, pending;
} ZipContext;

static int zipOpen(ZipContext *z, const HddInstall *in, unsigned asset, int writing)
{
    char path[MAX_PATH];
    int ret = pathJoin(path, sizeof(path), in->stage, hddInstallAssetName(asset));
    if (ret < 0) return ret;
    z->size = in->sizes[asset];
    z->buffer = memalign(64, (writing ? 2 : 1) * ZIP_IO_BLOCK);
    if (!z->buffer) return -ENOMEM;
    z->input = genOpen(path, FIO_O_RDONLY);
    if (z->input < 0) { free(z->buffer); z->buffer = NULL; return z->input; }
    return 0;
}
static int zipClose(ZipContext *z, int result)
{
    free(z->buffer);
    return closeResult(z->input, result);
}
/* ZIP member offsets are arbitrary. Read aligned disk blocks before slicing
 * them, so FatFs can pass aligned buffers to ATA DMA for whole sectors. */
static int zipRead(void *context, uint32_t offset, void *data, unsigned size)
{
    ZipContext *z = context;
    unsigned char *out = data;
    if (offset > z->size || size > z->size - offset) return -EINVAL;
    while (size) {
        if (offset < z->read_offset || offset - z->read_offset >= z->read_size) {
            uint32_t start = offset & ~(uint32_t)(ZIP_IO_BLOCK - 1);
            unsigned count = z->size - start;
            if (count > ZIP_IO_BLOCK) count = ZIP_IO_BLOCK;
            if (genLseek(z->input, start, SEEK_SET) != start) return -EIO;
            int ret = readAll(z->input, z->buffer, count);
            if (ret < 0) return ret;
            z->read_offset = start;
            z->read_size = count;
        }
        unsigned within = offset - z->read_offset, count = z->read_size - within;
        if (count > size) count = size;
        memcpy(out, z->buffer + within, count);
        offset += count; out += count; size -= count;
    }
    return 0;
}
static int zipFlush(ZipContext *z)
{
    unsigned char *buffer = z->buffer + ZIP_IO_BLOCK;
    while (z->pending) {
        unsigned count = z->pending, within = z->write_offset % ZIP_DISK_SECTOR;
        /* Recover the sector boundary if the filesystem returned a short write. */
        if (within && count > ZIP_DISK_SECTOR - within) count = ZIP_DISK_SECTOR - within;
        int n = genWrite(z->output, buffer, count);
        if (n <= 0 || (unsigned)n > count) return n < 0 ? n : -EIO;
        z->write_offset += n; z->pending -= n;
        if (z->pending) memmove(buffer, buffer + n, z->pending);
    }
    return 0;
}
static int zipWrite(void *context, const void *data, unsigned size)
{
    ZipContext *z = context;
    const unsigned char *input = data;
    if (z->output < 0) return 0;
    while (size) {
        unsigned count = ZIP_IO_BLOCK - z->pending;
        if (count > size) count = size;
        memcpy(z->buffer + ZIP_IO_BLOCK + z->pending, input, count);
        input += count; size -= count; z->pending += count;
        if (z->pending == ZIP_IO_BLOCK) {
            int ret = zipFlush(z);
            if (ret < 0) return ret;
        }
    }
    return 0;
}
static int zipExtract(ZipContext *z, const char *entry, uint32_t maximum, uint32_t expected)
{
    InstallArchiveIo io = {z, zipRead, zipWrite};
    uint32_t size;
    z->pending = z->write_offset = 0;
    int ret = installZipExtract(&io, z->size, entry, maximum, &size);
    if (ret < 0) return ret;
    if (expected && size != expected) return -EINVAL;
    return z->output < 0 ? 0 : zipFlush(z);
}
static int installMayReplace(const HddInstall *in)
{
    return in->owned && ((in->flags & HDD_INSTALL_EXISTING) || in->recovery_attempts || in->resumed);
}

static int osdResources(HddInstall *in, const char *destination)
{
    char path[MAX_PATH], entry[128];
    ZipContext ctx = {.output = -1};
    int replace = installMayReplace(in);
    int ret = zipOpen(&ctx, in, HI_EXTRAS, destination != NULL);
    if (ret < 0) return ret;
    for (unsigned i = 0; i < 7; i++) {
        if (destination) {
            if (pathJoin(path, sizeof(path), destination, hddInstallOsdFiles[i]) < 0) { ret = -ENAMETOOLONG; break; }
            ctx.output = hddInstallOutputOpen(path, replace);
            if (ctx.output < 0) { ret = ctx.output; break; }
        }
        snprintf(entry, sizeof(entry), "extras/%s", hddInstallOsdFiles[i]);
        hddInstallStatus(destination ? "Installing HDD-OSD resources" : "Checking HDD-OSD resources", i, 7);
        ret = zipExtract(&ctx, entry, 4u * 1024 * 1024, 0);
        if (ctx.output >= 0) {
            ret = hddInstallOutputFinish(path, replace, closeResult(ctx.output, ret));
            ctx.output = -1;
        }
        if (ret < 0) break;
    }
    return zipClose(&ctx, ret);
}

#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
typedef struct { const char *name; uint64_t completed, total; unsigned expected; } InstallTransfer;
static uint64_t downloadBytes(const HddInstall *in)
{
    uint64_t total = 0;
    for (unsigned i = 0; i < HDD_INSTALL_ASSETS; i++) if (hddInstallSelectedAsset(in, i)) total += in->sizes[i];
    for (unsigned i = 0; i < in->launcher_count; i++)
        if (!launcherLicense(in->launcher_files[i].path)) total += in->launcher_files[i].size;
    return total;
}
static int prepareLauncherStage(HddInstall *in)
{
    unsigned moved = 0;
    for (unsigned i = 0; i < in->launcher_count; i++) {
        if (launcherLicense(in->launcher_files[i].path)) continue;
        char name[192], local[MAX_PATH], old[32], previous[MAX_PATH];
        int ret = launcherStageName(in->launcher_files[i].path, name);
        if (ret < 0) return ret;
        ret = pathJoin(local, sizeof(local), in->stage, name); if (ret < 0) return ret;
        ret = makeParents(local); if (ret < 0) return ret;
        if (!in->owned || !(in->resumed || in->recovery_attempts) || i >= in->downloaded_launchers) continue;
        if (checkFileSize(in, name, in->launcher_files[i].size) == 0) continue;
        if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
        legacyLauncherStageName(i, old);
        if (checkFileSize(in, old, in->launcher_files[i].size) < 0) {
            if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
            continue;
        }
        ret = pathJoin(previous, sizeof(previous), in->stage, old); if (ret < 0) return ret;
        ret = outputExists(local);
        if (ret < 0) return ret;
        if (ret > 0) {
            ret = genRemove(local);
            if (ret < 0 && outputExists(local) != 0) return ret;
        }
        if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
        ret = fileXioRename(previous, local); if (ret < 0) return ret;
        moved++;
    }
    if (moved) hddInstallLog("Reorganized %u cached launcher files into app folders", moved);
    return 0;
}
/* Check PFS capacity for the compressed cache. Archive contents stream
 * directly to their destination. BDMFS reports short writes on a full volume. */
static int stageSpace(HddInstall *in)
{
    int zones = fileXioDevctl("pfs2:", PDIOC_ZONEFREE, NULL, 0, NULL, 0);
    if (zones < 0) return zones;
    int zone_size = fileXioDevctl("pfs2:", PDIOC_ZONESZ, NULL, 0, NULL, 0);
    if (zone_size <= 0) return zone_size < 0 ? zone_size : -EIO;
    uint64_t needed = 4u * 1024 * 1024; /* Journal, log and inode headroom. */
    for (unsigned i = 0; i < HDD_INSTALL_ASSETS; i++) {
        if (!hddInstallSelectedAsset(in, i)) continue;
        if ((in->downloaded_assets & (1u << i)) && checkFileSize(in, hddInstallAssetName(i), in->sizes[i]) == 0) continue;
        if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
        needed += ((uint64_t)in->sizes[i] + zone_size - 1) / zone_size * zone_size;
    }
    for (unsigned i = 0; i < in->launcher_count; i++) {
        if (launcherLicense(in->launcher_files[i].path)) continue;
        char name[192]; int ret = launcherStageName(in->launcher_files[i].path, name);
        if (ret < 0) return ret;
        if (i < in->downloaded_launchers && checkFileSize(in, name, in->launcher_files[i].size) == 0) continue;
        if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
        needed += ((uint64_t)in->launcher_files[i].size + zone_size - 1) / zone_size * zone_size;
    }
    uint64_t available = (uint64_t)zones * zone_size;
    hddInstallLog("PFS cache space: %llu bytes free; %llu bytes required", (unsigned long long)available, (unsigned long long)needed);
    if (needed <= available) return 0;
    snprintf(in->error, sizeof(in->error), "__common has %u MiB free; the remaining installer downloads need %u MiB. The HDD is formatted; installation is incomplete.",
             (unsigned)(available / (1024 * 1024)), (unsigned)((needed + 1024 * 1024 - 1) / (1024 * 1024)));
    return -ENOSPC;
}
static void transferProgress(int done, int total, void *context)
{
    InstallTransfer *transfer = context;
    (void)total; /* Repository metadata supplies a size even for chunked HTTP. */
    hddInstallProgress(transfer->name, done, transfer->expected);
    hddInstallOverall(transfer->completed + (unsigned)done, transfer->total);
}
static int downloadControl(void *context)
{
    (void)context;
    return hddInstallCancelPoint();
}

static int downloadFile(HddInstall *in, const char *url, const char *name,
                        uint32_t expected, InstallTransfer *transfer)
{
    char path[MAX_PATH];
    int ret = pathJoin(path, sizeof(path), in->stage, name);
    if (ret < 0) return ret;
    for (unsigned attempt = 1; attempt <= 3; attempt++) {
        int size = 0, retryable = 0, closed;
        if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
        ret = hddInstallCancelPoint();
        if (ret < 0) return ret;
        in->error[0] = 0;
        int fd = genOpen(path, FIO_O_WRONLY | FIO_O_CREAT |
                        ((attempt > 1 || in->recovery_attempts || in->resumed || in->update_assets) ? FIO_O_TRUNC : FIO_O_EXCL));
        if (fd < 0) {
            snprintf(in->error, sizeof(in->error), "Could not open download file (error %d).", fd);
            return fd;
        }
        ret = 0;
        if (expected) {
            ret = httpsDownloadFdControlled(url, fd, in->ca_path, expected, &size, NULL,
                                            transferProgress, transfer, downloadControl, in->error, sizeof(in->error));
            retryable = ret < 0 && httpsFailureRetryable();
        }
        if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
        closed = genClose(fd);
        hddInstallLog("DOWNLOAD attempt %u/3 rc=%d bytes=%d expected=%u", attempt, ret, size, (unsigned)expected);
        if (ret == -ECANCELED) return ret;
        if (closed < 0) {
            snprintf(in->error, sizeof(in->error), "Could not close download file (error %d).", closed);
            return closed;
        }
        if (ret >= 0) {
            if ((uint32_t)size != expected) {
                snprintf(in->error, sizeof(in->error), "Downloaded file has %d bytes; expected %u.", size, (unsigned)expected);
                return -EIO;
            }
            return 0;
        }
        if (!retryable || attempt == 3) return ret;
        unsigned delay = 2;
        hddInstallLog("DOWNLOAD retry %u/3 in %u s: %s; %s", attempt + 1, delay, name, in->error);
        hddInstallLogFlush(in);
        if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
        for (unsigned seconds = delay; seconds; seconds--) {
            char status[160];
            snprintf(status, sizeof(status), "Retry %u/3 in %u s: %.110s", attempt + 1, seconds, name);
            hddInstallProgress(status, 0, 0);
            DelayThread(1000000);
        }
    }
    return ret;
}
static int request(HddInstall *in, const char *path, HttpsResponse *response)
{
    const char headers[] = "User-Agent: Launchstation-PS2\r\nAccept: application/vnd.github+json\r\n";
    int ret;
    memset(response, 0, sizeof(*response));
    hddInstallLog("GET https://api.github.com%s", path);
    hddInstallLogFlush(in);
    ret = httpsRequest("GET", "api.github.com", path, headers, NULL, 0, in->ca_path,
                       response, in->error, sizeof(in->error));
    hddInstallLog("GitHub response: rc=%d HTTP=%d body=%d bytes", ret, response->status, response->body_len);
    hddInstallLogFlush(in);
    if (ret < 0 || response->status != 200 || !response->body) {
        if (ret >= 0) snprintf(in->error, sizeof(in->error), "GitHub returned HTTP %d. Try again later.", response->status);
        httpsResponseFree(response); return ret < 0 ? ret : -EIO;
    }
    return 0;
}
static int upstreamText(HddInstall *in, const char *file, HttpsResponse *response)
{
    char path[256]; int ret;
    memset(response, 0, sizeof(*response));
    snprintf(path, sizeof(path), "/" HDD_INSTALL_REPOSITORY "/%s/%s", in->commit, file);
    ret = httpsRequest("GET", "raw.githubusercontent.com", path, NULL, NULL, 0,
                       in->ca_path, response, in->error, sizeof(in->error));
    if (ret < 0 || response->status != 200 || !response->body) {
        httpsResponseFree(response); return ret < 0 ? ret : -EIO;
    }
    return 0;
}
static int archiveMetadata(HddInstall *in, const char *item, HttpsResponse *response)
{
    char path[128]; int ret;
    memset(response, 0, sizeof(*response));
    if (!item[0]) return -EINVAL;
    snprintf(path, sizeof(path), "/metadata/%s", item);
    hddInstallLog("GET https://archive.org%s", path);
    ret = httpsRequest("GET", "archive.org", path, NULL, NULL, 0,
                       in->ca_path, response, in->error, sizeof(in->error));
    if (ret < 0 || response->status != 200 || !response->body) {
        httpsResponseFree(response); return ret < 0 ? ret : -EIO;
    }
    return 0;
}
/* PSBBN language discovery already contacts all three hosts before format.
 * Check the HOSDMenu sources too, pinning the commit for the later download. */
int hddInstallCheckHosdSources(HddInstall *in)
{
    HttpsResponse response = {0};
    httpsSetCaBundle(in->ca_data, in->ca_size);
    hddInstallStatus("Checking HOSDMenu download sources", 0, 0);
    int ret = request(in, HDD_INSTALL_API "/git/ref/heads/main", &response);
    if (ret >= 0 && !hddInstallCommit(response.body, in->commit)) ret = -EINVAL;
    httpsResponseFree(&response);
    if (ret >= 0) ret = upstreamText(in, hddInstallAssetPath(HI_HOSD_VERSION), &response);
    httpsResponseFree(&response);
    if (ret >= 0) ret = archiveMetadata(in, "psbbn-definitive-english-patch-v2", &response);
    httpsResponseFree(&response);
    httpsSetCaBundle(NULL, 0);
    if (ret < 0 && !in->error[0])
        snprintf(in->error, sizeof(in->error), "Could not reach HOSDMenu download sources (error %d). The HDD has not been changed.", ret);
    return ret;
}

int hddInstallLanguageChoices(HddInstall *in, HddInstallLanguage *languages, unsigned capacity)
{
    HttpsResponse response = {0}, script = {0}, english = {0};
    char prefix[32], name[128]; uint32_t size;
    int ret, count, available = 0;
    /* The CA source can have been unmounted by network preparation. */
    httpsSetCaBundle(in->ca_data, in->ca_size);
    hddInstallStatus("Reading supported PSBBN languages", 0, 0);
    ret = request(in, HDD_INSTALL_API "/git/ref/heads/main", &response);
    if (ret >= 0 && !hddInstallCommit(response.body, in->commit)) ret = -EINVAL;
    httpsResponseFree(&response);
    if (ret >= 0) ret = upstreamText(in, "scripts/PSBBN-Installer.sh", &script);
    if (ret >= 0) ret = upstreamText(in, "scripts/assets/lang/eng.txt", &english);
    if (ret >= 0 && !hddInstallArchiveItem(script.body, in->archive_item)) ret = -EINVAL;
    if (ret >= 0) ret = hddInstallLanguages(script.body, english.body, languages, capacity);
    count = ret;
    httpsResponseFree(&script); httpsResponseFree(&english);
    if (ret >= 0) ret = archiveMetadata(in, in->archive_item, &response);
    if (ret >= 0) {
        for (int i = 0; i < count; i++) {
            snprintf(prefix, sizeof(prefix), "language-pak-%s-v", languages[i].code);
            if (!hddInstallArchiveMetadata(response.body, prefix, name, &size)) continue;
            if (!strcmp(languages[i].code, "jpn") &&
                !hddInstallArchiveMetadata(response.body, "channels-jpn-v", name, &size)) continue;
            languages[available++] = languages[i];
        }
        ret = available ? available : -ENOENT;
    }
    httpsResponseFree(&response);
    if (ret < 0 && !in->error[0]) snprintf(in->error, sizeof(in->error), "Could not read supported PSBBN languages (error %d). The HDD has not been changed.", ret);
    httpsSetCaBundle(NULL, 0);
    return ret;
}
typedef struct {
    HddInstall *in;
    char dirs[16][192];
    unsigned count, current;
    uint32_t bytes;
} LauncherListing;
static int collectLauncher(void *context, const char *name, uint32_t size, int directory)
{
    LauncherListing *list = context;
    HddInstall *in = list->in;
    HddInstallFile *file;
    char path[192];
    const char *parent = list->dirs[list->current];
    if (name[0] == '.') return 0; /* Same hidden-file exclusion as DP's rsync. */
    if (snprintf(path, sizeof(path), "%s/%s", parent, name) >= (int)sizeof(path)) return -ENAMETOOLONG;
    if (!strncmp(parent, "icons/", 6)) {
        int hosd_art = in->game_launcher >= HDD_GAME_RIPTOPL &&
                       (!strcmp(path, HDD_INSTALL_HOSD_ICON) || !strcmp(path, HDD_INSTALL_HOSD_ART));
        if (directory || (!hosd_art && strcmp(path, launcherIcon(in)) && strcmp(path, launcherArt(in)))) return 0;
    }
    /* These commit-pinned runtime trees use URL-safe names. Never follow
     * server-provided download URLs, symlinks or arbitrary repository roots. */
    if (strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") != strlen(name)) return -EINVAL;
    if (directory) {
        if (list->count >= 16) return -E2BIG;
        for (unsigned i = 0; i < list->count; i++) if (!strcmp(list->dirs[i], path)) return -EINVAL;
        strcpy(list->dirs[list->count++], path); return 0;
    }
    if (in->launcher_count >= HDD_INSTALL_LAUNCHER_FILES || list->bytes > 64u * 1024 * 1024 - size ||
        findLauncher(in, path) >= 0) return -EINVAL;
    file = &in->launcher_files[in->launcher_count++];
    strcpy(file->path, path); file->size = size; list->bytes += size;
    return 0;
}
static int launcherMetadata(HddInstall *in)
{
    static const char *const roots[] = {"scripts/assets/OPL", "scripts/assets/NHDDL", "scripts/assets/neutrino",
                                       "icons/art", "icons/ico"};
    LauncherListing list = {.in = in, .count = sizeof(roots) / sizeof(*roots)};
    free(in->launcher_files); in->launcher_count = 0;
    in->launcher_files = calloc(HDD_INSTALL_LAUNCHER_FILES, sizeof(*in->launcher_files));
    if (!in->launcher_files) return -ENOMEM;
    for (unsigned i = 0; i < list.count; i++) strcpy(list.dirs[i], roots[i]);
    if (in->game_launcher >= HDD_GAME_RIPTOPL) strcpy(list.dirs[1], "scripts/assets/Ember");
    for (; list.current < list.count; list.current++) {
        HttpsResponse response; char path[320]; int ret;
        snprintf(path, sizeof(path), HDD_INSTALL_API "/contents/%s?ref=%s", list.dirs[list.current], in->commit);
        ret = request(in, path, &response); if (ret < 0) return ret;
        ret = hddInstallDirectory(response.body, collectLauncher, &list);
        httpsResponseFree(&response);
        if (ret < 0) return ret;
    }
    hddInstallLog("Launcher manifest: %u files, %u bytes; default %s", in->launcher_count, (unsigned)list.bytes, hddInstallGameName(in->game_launcher));
    return launcherManifest(in);
}
static int downloadLaunchers(HddInstall *in, const char **phase, uint64_t completed, uint64_t total)
{
    for (unsigned i = 0; i < in->launcher_count; i++) {
        HddInstallFile *file = &in->launcher_files[i];
        if (launcherLicense(file->path)) {
            if (in->downloaded_launchers < i + 1) in->downloaded_launchers = i + 1;
            continue;
        }
        char name[192], url[512];
        int ret = launcherStageName(file->path, name);
        if (ret < 0) return ret;
        snprintf(url, sizeof(url), "https://raw.githubusercontent.com/" HDD_INSTALL_REPOSITORY "/%s/%s", in->commit, file->path);
        if (i < in->downloaded_launchers && checkFileSize(in, name, file->size) == 0) {
            completed += file->size; hddInstallOverall(completed, total); continue;
        }
        if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
        if (i < in->downloaded_launchers) in->downloaded_launchers = i;
        *phase = file->path;
        hddInstallLog("LAUNCHER download %u/%u: %s (%u bytes)", i + 1, in->launcher_count, file->path, (unsigned)file->size);
        hddInstallLogFlush(in);
        InstallTransfer transfer = {file->path, completed, total, file->size};
        ret = downloadFile(in, url, name, file->size, &transfer);
        if (ret < 0) return ret;
        in->downloaded_launchers = i + 1;
        ret = hddInstallResumeSave(in); if (ret < 0) return ret;
        completed += file->size;
    }
    return checkLaunchers(in);
}
static void installerHttpsStatus(const char *status, void *context)
{
    const char *const *phase = context;
    char text[128];
    snprintf(text, sizeof(text), "%.48s: %.72s", *phase, status);
    hddInstallProgress(text, 0, 0);
}
static int reuseCachedAsset(HddInstall *in, unsigned asset)
{
    unsigned mask = 1u << asset;
    if (!(in->downloaded_assets & mask)) return 0;
    const char *name = hddInstallAssetName(asset);
    if (checkFileSize(in, name, in->sizes[asset]) == 0) return 1;
    if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;

    /* Clear the saved completion bit before reopening the file for download. */
    in->downloaded_assets &= ~mask;
    int ret = hddInstallResumeSave(in);
    if (ret < 0) return ret;
    hddInstallLog("Cached %s is missing or has the wrong size; downloading a fresh copy", name);
    return 0;
}

static int linuxArchiveSource(HddInstall *in, char item[96])
{
    HttpsResponse response;
    hddInstallLog("Reading the PS2 Linux source from PSBBN DP Extras.sh at %.7s", in->commit);
    int ret = upstreamText(in, "scripts/Extras.sh", &response);
    if (ret >= 0 && !hddInstallLinuxArchiveItem(response.body, item)) ret = -EINVAL;
    httpsResponseFree(&response);
    if (ret < 0 && !in->error[0])
        snprintf(in->error, sizeof(in->error), "Could not resolve the PS2 Linux archive in PSBBN DP Extras.sh.");
    return ret;
}

static int psbbnArchiveManifest(HddInstall *in, char linux_item[96], const char **phase)
{
    HttpsResponse response;
    char language_prefix[32];
    const char *prefixes[] = {"psbbn-definitive-patch-v", language_prefix};
    int psbbn = !!(in->flags & HDD_INSTALL_PSBBN);
    int ret;

    /* The system archive also provides the bootloader for standalone Linux. */
    if (!in->archive_item[0]) {
        ret = upstreamText(in, "scripts/PSBBN-Installer.sh", &response);
        if (ret >= 0 && !hddInstallArchiveItem(response.body, in->archive_item)) ret = -EINVAL;
        httpsResponseFree(&response);
        if (ret < 0) return ret;
    }

    if (in->flags & HDD_INSTALL_PS2LINUX) {
        *phase = "PS2 Linux archive source";
        ret = linuxArchiveSource(in, linux_item);
        if (ret < 0) return ret;
    }
    *phase = psbbn ? "PSBBN release metadata" : "PS2 Linux bootloader metadata";
    ret = archiveMetadata(in, in->archive_item, &response);
    if (ret < 0) return ret;

    snprintf(language_prefix, sizeof(language_prefix), "language-pak-%s-v", in->language.code);
    for (unsigned i = 0; i < (psbbn ? 2u : 1u); i++)
        if (!hddInstallArchiveMetadata(response.body, prefixes[i], in->archives[i],
                                       &in->sizes[HI_SYSTEM + i])) ret = -EINVAL;
    if (hddInstallSelectedAsset(in, HI_CHANNELS) && !hddInstallArchiveMetadata(response.body,
            "channels-jpn-v", in->channels, &in->sizes[HI_CHANNELS])) ret = -EINVAL;

    if (ret >= 0 && linux_item[0]) {
        *phase = "PS2 Linux archive metadata";
        if (strcmp(linux_item, in->archive_item)) {
            httpsResponseFree(&response);
            ret = archiveMetadata(in, linux_item, &response);
            if (ret < 0) {
                if (!in->error[0])
                    snprintf(in->error, sizeof(in->error), "Could not read the PS2 Linux archive item %s.", linux_item);
                return ret;
            }
        }
        if (!hddInstallLinuxMetadata(response.body, &in->sizes[HI_PS2LINUX])) {
            snprintf(in->error, sizeof(in->error), "PS2Linux.tar.gz has missing or invalid metadata in %s.", linux_item);
            ret = -EINVAL;
        }
    }
    httpsResponseFree(&response);
    return ret;
}

static int checkBootBinaries(HddInstall *in, unsigned selected)
{
    for (unsigned i = HI_MBR; i <= HI_HOSD; i++) {
        if (!(selected & (1u << i))) continue;
        unsigned char header[52];
        char path[MAX_PATH];
        int ret = pathJoin(path, sizeof(path), in->stage, hddInstallAssetName(i));
        if (ret < 0) return ret;
        int fd = genOpen(path, FIO_O_RDONLY);
        if (fd < 0) return fd;
        ret = closeResult(fd, readAll(fd, header, sizeof(header)));
        if (ret < 0) return ret;
        if ((i == HI_MBR && (in->sizes[i] < 512 || in->sizes[i] > 1024 * 1024 || in->sizes[i] % 512 ||
                             memcmp(header, "\x01\x00\x00\x04", 4))) ||
            (i == HI_HOSD && (memcmp(header, "\x7f" "ELF\x01\x01", 6) || header[18] != 8))) return -EINVAL;
    }
    return 0;
}

static int downloadInstaller(HddInstall *in, const char **phase)
{
    HttpsResponse response;
    char path[256], url[512], local[MAX_PATH], linux_item[96] = {0};
    int ret;
    uint64_t downloaded = 0, download_total;
    in->ready = 0; in->error[0] = 0;
    if (!in->manifest_ready) {
    hddInstallStatus("Reading PSBBN DP repository", 0, 0);
    ret = 0;
    if (!in->commit[0]) {
        ret = request(in, HDD_INSTALL_API "/git/ref/heads/main", &response);
        if (ret < 0) return ret;
        ret = hddInstallCommit(response.body, in->commit) ? 0 : -EINVAL;
        httpsResponseFree(&response);
    }
    hddInstallLog("Pinned PSBBN DP Git commit: %s rc=%d", in->commit, ret);
    if (ret < 0) goto invalid;
    /* Directory listings contain only metadata, avoiding GitHub's base64
     * file contents and keeping responses within the HTTPS client's limit. */
    for (unsigned directory = 0; directory < 4; directory++) {
        if (!(in->flags & (directory ? HDD_INSTALL_APPS : HDD_INSTALL_HOSD)) || (directory == 2 && !(in->flags & HDD_INSTALL_JAIL_SOFTWARE)) || (directory == 3 && !(in->flags & HDD_INSTALL_PS2LINUX) && !hddInstallSelectedAsset(in, HI_KERNEL_JPN))) continue;
        snprintf(path, sizeof(path), HDD_INSTALL_API "/contents/%s?ref=%s",
                 directory == 3 ? "scripts/assets/kernel" : directory == 2 ? "icons/art" : directory ? "games/APPS" : "scripts/assets/osdmenu", in->commit);
        *phase = directory == 3 ? "PS2 Linux kernels" : directory ? "App metadata" : "OSDMenu metadata";
        ret = request(in, path, &response);
        if (ret < 0) return ret;
        for (unsigned asset = 0; asset < HDD_INSTALL_ASSETS; asset++) {
            if ((!hddInstallSelectedAsset(in, asset) && !(directory == 0 && asset == HI_HOSD_VERSION)) || !hddInstallAssetPath(asset) ||
                directory != (asset >= HI_KERNEL_NTSC ? 3u : asset == HI_WLE_ART || asset == HI_R3_ART ? 2u : (unsigned)(asset == HI_WLE || asset == HI_R3CONFIG))) continue;
            if (!hddInstallAssetMetadata(response.body, hddInstallAssetName(asset), &in->sizes[asset])) {
                /* Older pinned commits may lack the version file. */
                if (asset == HI_HOSD_VERSION) continue;
                ret = -EINVAL; break;
            }
        }
        httpsResponseFree(&response);
        if (ret < 0) goto invalid;
    }
    if (in->flags & HDD_INSTALL_HOSD) {
        in->sizes[HI_EXTRAS] = EXTRAS_SIZE;
        if ((in->flags & HDD_INSTALL_JAIL_SOFTWARE) && in->game_launcher >= HDD_GAME_RIPTOPL) {
            unsigned deps = in->flags & HDD_INSTALL_JAIL_HOSD ? HI_EMBER_DEPS : HI_EXTRAS;
            *phase = "Ember BIOS dependency metadata";
            memset(&response, 0, sizeof(response));
            hddInstallLog("GET https://archive.org/metadata/psbbn-definitive-project-dependencies");
            ret = httpsRequest("GET", "archive.org", "/metadata/psbbn-definitive-project-dependencies",
                               NULL, NULL, 0, in->ca_path, &response, in->error, sizeof(in->error));
            if (ret < 0 || response.status != 200 || !response.body) {
                httpsResponseFree(&response); return ret < 0 ? ret : -EIO;
            }
            ret = hddInstallDependencyMetadata(response.body, &in->sizes[deps]) ? 0 : -EINVAL;
            httpsResponseFree(&response);
            if (ret < 0) goto invalid;
        }
    }
    if (in->flags & HDD_INSTALL_JAIL_SOFTWARE) {
        *phase = "Game launcher package metadata";
        ret = launcherMetadata(in);
        if (ret < 0) goto invalid;
    }
    if (in->flags & HDD_INSTALL_PAYLOAD) {
        ret = psbbnArchiveManifest(in, linux_item, phase);
        if (ret < 0) goto invalid;
    }
    in->manifest_ready = 1;
    }
    ret = hddInstallResumeSave(in); if (ret < 0) goto invalid;
    download_total = downloadBytes(in);
    *phase = "Preparing app download folders";
    ret = prepareLauncherStage(in); if (ret < 0) goto invalid;
    if (!in->stage_on_ata) {
        *phase = "Checking __common download space";
        ret = stageSpace(in); if (ret < 0) goto invalid;
    }
    for (unsigned asset = 0; asset < HDD_INSTALL_ASSETS; asset++) {
        if (!hddInstallSelectedAsset(in, asset)) continue;
        const char *name = hddInstallAssetName(asset);
        if (pathJoin(local, sizeof(local), in->stage, name) < 0) { ret = -ENAMETOOLONG; goto invalid; }
        ret = reuseCachedAsset(in, asset);
        if (ret < 0) goto invalid;
        if (ret > 0) {
            downloaded += in->sizes[asset]; hddInstallOverall(downloaded, download_total); continue;
        }
        if (hddInstallRecoveryFault()) { ret = HDD_INSTALL_ATA_TIMEOUT; goto invalid; }
        in->downloaded_assets &= ~(1u << asset);
        if (asset == HI_EMBER_DEPS || (asset == HI_EXTRAS && (in->flags & HDD_INSTALL_PSBBN)))
            snprintf(url, sizeof(url), "%s", EMBER_DEP_URL);
        else if (asset == HI_EXTRAS) snprintf(url, sizeof(url), "%s", EXTRAS_URL);
        else if (asset == HI_PS2LINUX) {
            /* A resumed manifest already has the expected size.
             * Resolve the same commit's source only when a download is needed. */
            if (!linux_item[0]) {
                *phase = "PS2 Linux archive source";
                ret = linuxArchiveSource(in, linux_item);
                if (ret < 0) goto invalid;
            }
            snprintf(url, sizeof(url), "https://archive.org/download/%s/%s", linux_item, name);
        } else if (asset == HI_SYSTEM || asset == HI_LANGUAGE || asset == HI_CHANNELS)
            snprintf(url, sizeof(url), "https://archive.org/download/%s/%s", in->archive_item,
                     asset == HI_CHANNELS ? in->channels : in->archives[asset - HI_SYSTEM]);
        else snprintf(url, sizeof(url), "https://raw.githubusercontent.com/" HDD_INSTALL_REPOSITORY "/%s/%s", in->commit, hddInstallAssetPath(asset));
        *phase = name;
        hddInstallLog("DOWNLOAD %u/%u: %s", asset + 1, (unsigned)HDD_INSTALL_ASSETS, name);
        hddInstallLog("URL: %s", url);
        hddInstallLog("Destination: %s; expected=%u bytes", local, (unsigned)in->sizes[asset]);
        hddInstallLogFlush(in);
        {
            InstallTransfer transfer = {name, downloaded, download_total, in->sizes[asset]};
            ret = downloadFile(in, url, name, in->sizes[asset], &transfer);
        }
        hddInstallLogFlush(in);
        if (ret < 0) goto invalid;
        in->downloaded_assets |= 1u << asset;
        ret = hddInstallResumeSave(in); if (ret < 0) goto invalid;
        downloaded += in->sizes[asset];
    }
    if (in->flags & HDD_INSTALL_JAIL_SOFTWARE) {
        ret = downloadLaunchers(in, phase, downloaded, download_total);
        if (ret < 0) goto invalid;
        *phase = "Checking installer files";
    }
    hddInstallPhase(HDD_INSTALL_PHASE_CHECK);
    if (in->flags & HDD_INSTALL_APPS) for (unsigned i = 0; i < 2; i++) {
        SaveArchive save; uint8_t *data;
        ret = loadApp(in, i, &save, &data);
        if (ret < 0) goto invalid;
        saveArchiveFree(&save); free(data);
    }
    if (in->flags & HDD_INSTALL_HOSD) {
        ret = checkBootBinaries(in, HDD_INSTALL_UPDATE_OSD);
        if (ret < 0) goto invalid;
        if (!(in->flags & HDD_INSTALL_PSBBN)) {
            ret = osdResources(in, NULL);
            if (ret < 0) goto invalid;
        }
    }
    in->ready = 1;
    return hddInstallResumeSave(in);
invalid:
    if (ret == -ECANCELED) return ret;
    hddInstallLog("ERROR download/verification rc=%d detail=%s", ret, in->error);
    hddInstallLogFlush(in);
    if (!in->error[0]) snprintf(in->error, sizeof(in->error), "Downloaded installer files failed verification (error %d). Installation is incomplete.", ret);
    return ret;
}
int hddInstallDownload(HddInstall *in)
{
    const char *phase = "PSBBN DP repository";
    int ret;
    hddInstallPhase(HDD_INSTALL_PHASE_DOWNLOAD);
    httpsSetStatusCallback(installerHttpsStatus, &phase);
    httpsSetTraceCallback(NULL, NULL);
    httpsDownloadBatchBegin();
    ret = downloadInstaller(in, &phase);
    httpsDownloadBatchEnd();
    httpsSetStatusCallback(NULL, NULL);
    httpsSetTraceCallback(NULL, NULL);
    return ret;
}
#else
int hddInstallDownload(HddInstall *in)
{
    snprintf(in->error, sizeof(in->error), "This build does not include native HTTPS networking.");
    return -ENOSYS;
}
#endif

/* Only delete a temporary folder whose marker belongs to this install. */
int hddInstallClaimStage(HddInstall *in)
{
    char path[MAX_PATH];
    SaveSha1 hash;
    u64 ticks = Timer();
    time_t now = time(NULL);
    int fd, ret;
    if (in->owned) return -EEXIST;
    if (pathJoin(path, sizeof(path), in->stage, "owner.bin") < 0) return -ENAMETOOLONG;
    saveHashInit(&hash); saveHashUpdate(&hash, (const uint8_t *)&ticks, sizeof(ticks));
    saveHashUpdate(&hash, (const uint8_t *)&now, sizeof(now));
    saveHashUpdate(&hash, (const uint8_t *)in->stage, strlen(in->stage));
    saveHashFinish(&hash, in->owner);
    fd = genOpen(path, FIO_O_CREAT | FIO_O_EXCL | FIO_O_WRONLY);
    if (fd < 0) return fd;
    ret = closeResult(fd, writeAll(fd, in->owner, sizeof(in->owner)));
    if (ret < 0) { genRemove(path); return ret; }
    in->owned = 1; return 0;
}
static int stageMatches(HddInstall *in, const char *stage)
{
    char path[MAX_PATH];
    unsigned char owner[20];
    int fd, ret;
    if (pathJoin(path, sizeof(path), stage, "owner.bin") < 0) return 0;
    fd = genOpen(path, FIO_O_RDONLY); if (fd < 0) return 0;
    ret = genLseek(fd, 0, SEEK_END) == sizeof(owner) && genLseek(fd, 0, SEEK_SET) == 0 ? readAll(fd, owner, sizeof(owner)) : -EINVAL;
    ret = closeResult(fd, ret);
    return ret == 0 && !memcmp(owner, in->owner, sizeof(owner));
}
int hddInstallFindStage(HddInstall *in)
{
    return in->owned && in->stage[0] && stageMatches(in, in->stage) ? 0 : -ENOENT;
}

static void removeLauncherStage(HddInstall *in, const char *name)
{
    char path[MAX_PATH];
    if (pathJoin(path, sizeof(path), in->stage, name) < 0) return;
    genRemove(path);
    /* Remove only empty parents of manifest files, never unrelated contents. */
    char *slash;
    while (!hddInstallRecoveryFault() && (slash = strrchr(path, '/')) && slash > path + strlen(in->stage)) {
        *slash = 0;
        if (genRmdir(path) < 0) break;
    }
}
void hddInstallCleanup(HddInstall *in)
{
    char path[MAX_PATH];
    if (hddInstallRecoveryFault()) return;
    if (hddInstallFindStage(in) < 0) { if (!hddInstallRecoveryFault()) hddInstallRelease(in); return; }
    for (unsigned asset = 0; asset < HDD_INSTALL_ASSETS; asset++) {
        if (pathJoin(path, sizeof(path), in->stage, hddInstallAssetName(asset)) == 0) genRemove(path);
        if (hddInstallRecoveryFault()) return;
    }
    for (unsigned i = 0; i < in->launcher_count; i++) {
        char name[192];
        if (launcherStageName(in->launcher_files[i].path, name) == 0) removeLauncherStage(in, name);
        if (hddInstallRecoveryFault()) return;
        legacyLauncherStageName(i, name);
        if (pathJoin(path, sizeof(path), in->stage, name) == 0) genRemove(path);
        if (hddInstallRecoveryFault()) return;
    }
    if (pathJoin(path, sizeof(path), in->stage, "INSTALL_CA.PEM") == 0) genRemove(path);
    if (hddInstallRecoveryFault() || hddInstallResumeRemove(in) < 0) return;
    hddInstallRelease(in);
    if (hddInstallLogEnabled() && !(in->flags & HDD_INSTALL_EXISTING)) {
        hddInstallLog("Staged payloads cleaned; retaining owner marker and INSTALLER.LOG");
        hddInstallLogFlush(in); in->ready = 0;
    } else {
        if ((in->flags & HDD_INSTALL_EXISTING) &&
            pathJoin(path, sizeof(path), in->stage, "INSTALLER.LOG") == 0) genRemove(path);
        if (pathJoin(path, sizeof(path), in->stage, "owner.bin") == 0) genRemove(path);
        snprintf(path, sizeof(path), "%s", in->stage); genRmdir(path);
        in->stage[0] = 0; in->owned = in->ready = 0;
    }
}

static int makeDirectory(const char *path, int visible)
{
    iox_stat_t stat;
    int ret = hddInstallEnsureDirectory(path);
    if (ret < 0 || !visible) return ret;
    memset(&stat, 0, sizeof(stat)); stat.attr = HDD_INSTALL_BROWSER_ATTR;
    return fileXioChStat(path, &stat, FIO_CST_ATTR);
}
int hddInstallEnsureDirectory(const char *path)
{
    iox_stat_t stat;
    if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
    int ret = genMkdir(path, 0777);
    if (ret < 0 && !hddInstallRecoveryFault() &&
        genGetStat(path, &stat) >= 0 && FIO_S_ISDIR(stat.mode)) return 0;
    return ret;
}
static int makeParents(char *path)
{
    for (char *p = strchr(path, ':'); p && *p; p++) if (*p == '/' && p[1] && p[-1] != ':') {
        *p = 0; int ret = makeDirectory(path, 0); *p = '/';
        if (ret < 0) return ret;
    }
    return 0;
}
static int writeNew(HddInstall *in, const char *path, const void *data, unsigned size)
{
    int fd, ret, replace = installMayReplace(in);
    unsigned done = 0;
    hddInstallLog("WRITE %s (%u bytes)", path, size);
    fd = hddInstallOutputOpen(path, replace);
    if (fd < 0) return fd;
    hddInstallProgress(path, 0, size);
    ret = 0;
    while (done < size) {
        unsigned n = size - done > 32768 ? 32768 : size - done;
        ret = writeAll(fd, (const unsigned char *)data + done, n);
        if (ret < 0) break;
        done += n; hddInstallProgress(path, done, size);
    }
    return hddInstallOutputFinish(path, replace, closeResult(fd, ret));
}
static int copyFile(HddInstall *in, const char *name, uint32_t size, const char *destination, int replace)
{
    unsigned char *buffer;
    char source[MAX_PATH];
    uint32_t done = 0;
    int input, output, ret = 0;
    if (pathJoin(source, sizeof(source), in->stage, name) < 0) return -ENAMETOOLONG;
    buffer = malloc(32768);
    if (!buffer) return -ENOMEM;
    input = genOpen(source, FIO_O_RDONLY);
    if (input < 0) { free(buffer); return input; }
    hddInstallLog("COPY %s -> %s (%u bytes)", source, destination, (unsigned)size);
    output = hddInstallOutputOpen(destination, replace);
    if (output < 0) { free(buffer); return closeResult(input, output); }
    hddInstallProgress(destination, 0, size);
    while (done < size) {
        unsigned n = size - done > 32768 ? 32768 : size - done;
        ret = hddInstallCancelPoint();
        if (ret >= 0) ret = readAll(input, buffer, n);
        if (ret >= 0) ret = writeAll(output, buffer, n);
        if (ret < 0) break;
        done += n; hddInstallProgress(destination, done, size);
    }
    ret = closeResult(output, ret); ret = closeResult(input, ret); free(buffer);
    return hddInstallOutputFinish(destination, replace, ret);
}
static int copyAsset(HddInstall *in, unsigned asset, const char *destination)
{ return copyFile(in, hddInstallAssetName(asset), in->sizes[asset], destination, installMayReplace(in)); }
int hddInstallPfsPartition(HddInstall *in, unsigned mb, const char *name)
{
    if (installMayReplace(in)) {
        char path[96]; iox_stat_t st;
        snprintf(path, sizeof(path), "hdd0:%s", name);
        int ret = fileXioGetStat(path, &st);
        if (ret >= 0) {
            const int zone = 8192;
            if (st.mode != 0x100 || !hddInstallPfsSizeMatches(mb, st.size) || st.attr || st.private_0 ||
                in->apa_sectors < st.size || st.private_5 < 2048 || st.private_5 > in->apa_sectors - st.size) return -EINVAL;
            if (in->flags & HDD_INSTALL_EXISTING) return mb;
            /* Apply has not completed. This new install owns this volume,
             * and an earlier timeout may have interrupted its PFS format. */
            hddInstallLog("RECOVERY reinitializing owned PFS %s (%u MiB)", name, (unsigned)(st.size / 2048));
            ret = fileXioFormat("pfs:", path, (const char *)&zone, sizeof(zone));
            return ret < 0 ? ret : (int)mb;
        }
        if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
        if (ret != -ENOENT) return ret;
    }
    return hddMakeFilesystem(mb, (char *)name, FS_GROUP_APPLICATION);
}
static int installAppConfig(HddInstall *in, unsigned app, const char *folder, const char *name)
{
    char path[MAX_PATH], config[512];
    int ret = pathJoin(path, sizeof(path), folder, name);
    if (ret < 0) return ret;
    ret = outputExists(path);
    if (ret != 0) return ret < 0 ? ret : 0;
    ret = hddInstallAppConfig(in, app, config, sizeof(config));
    return ret < 0 ? ret : writeNew(in, path, config, ret);
}

static int installApps(HddInstall *in)
{
    const char *base = in->jail ? "ata0:/APPS" : "pfs2:/APPS";
    char folder[MAX_PATH], path[MAX_PATH];
    int ret = makeDirectory(base, !in->jail);
    if (ret < 0) return ret;
    for (unsigned index = 0; index < 2; index++) {
        SaveArchive save; uint8_t *data;
        ret = loadApp(in, index, &save, &data);
        if (ret < 0) return ret;
        ret = pathJoin(folder, sizeof(folder), base, save.folder.name);
        if (ret >= 0) ret = makeDirectory(folder, !in->jail);
        for (unsigned i = 0; ret >= 0 && i < save.count; i++) {
            ret = pathJoin(path, sizeof(path), folder, save.files[i].name);
            if (ret >= 0) ret = writeNew(in, path, save.files[i].data, save.files[i].size);
        }
        if (ret >= 0)
            ret = installAppConfig(in, index ? HDD_CONFIG_R3CONFIG : HDD_CONFIG_WLE, folder,
                                   index ? "r3configurator.cnf" : "LAUNCHELF.CNF");
        if (ret >= 0) {
            char elf[MAX_PATH];
            const SaveArchiveEntry *icon = NULL;
            for (unsigned i = 0; i < save.count; i++) if (!strcmp(save.files[i].name, "list.icn")) icon = &save.files[i];
            hddInstallLog("Create app launcher: %s (%u MiB)", app_partitions[index], HDD_INSTALL_APP_MB);
            hddInstallLogFlush(in);
            ret = hddInstallPfsPartition(in, HDD_INSTALL_APP_MB, app_partitions[index]);
            if (ret != HDD_INSTALL_APP_MB) ret = ret < 0 ? ret : -ENOSPC;
            else if (!icon) ret = -EINVAL;
            else {
                const char *root = in->jail ? "ata0:/APPS" : "hdd0:__common:pfs:/APPS";
                int n = snprintf(elf, sizeof(elf), "%s/%s/%s", root, save.folder.name, app_boot[index]);
                ret = n < 0 || n >= (int)sizeof(elf) ? -ENAMETOOLONG :
                      InjectHddAppLauncher(app_partitions[index], elf, app_names[index], icon->data, icon->size);
            }
            if (ret >= 0 && (in->flags & HDD_INSTALL_JAIL_SOFTWARE)) {
                char partition[64], info[1024];
                int n, closed;
                snprintf(partition, sizeof(partition), "hdd0:%s", app_partitions[index]);
                ret = fileXioMount("pfs3:", partition, FIO_MT_RDWR);
                if (ret >= 0) {
                    ret = makeDirectory("pfs3:/res", 0);
                    n = snprintf(info, sizeof(info),
                        "title = [APP] %s\ntitle_id = %s\ntitle_sub_id = 0\nrelease_date = \n"
                        "developer_id = \npublisher_id = Homebrew\nnote = \ncontent_web = \n"
                        "image_topviewflag = 0\nimage_type = 0\nimage_count = 1\nimage_viewsec = 600\n"
                        "copyright_viewflag = 0\ncopyright_imgcount = 0\ngenre = \nparental_lock = 1\n"
                        "effective_date = 0\nexpire_date = 0\nviolence_flag = 0\ncontent_type = 255\ncontent_subtype = 0\n",
                        app_names[index], index ? "SYS-R3CONFIG" : "APP-WLER3Z");
                    if (ret >= 0) ret = writeNew(in, "pfs3:/res/info.sys", info, n);
                    if (ret >= 0) ret = copyAsset(in, index ? HI_R3_ART : HI_WLE_ART, "pfs3:/res/jkt_001.png");
                    closed = fileXioUmount("pfs3:"); if (ret >= 0) ret = closed;
                }
            }
        }
        saveArchiveFree(&save); free(data);
        if (ret < 0) return ret;
    }
    return 0;
}

static int installEmberBios(HddInstall *in)
{
    const uint32_t bios_size = 512u * 1024;
    ZipContext ctx = {.output = -1};
    unsigned asset = in->flags & HDD_INSTALL_JAIL_HOSD ? HI_EMBER_DEPS : HI_EXTRAS;
    int ret = zipOpen(&ctx, in, asset, 1);
    if (ret < 0) { hddInstallLog("Ember dependency ZIP open failed: %d", ret); return ret; }

    ctx.output = hddInstallOutputOpen(EMBER_BIOS_PATH, 1);
    if (ctx.output < 0) {
        hddInstallLog("Ember BIOS temporary file open failed: %d", ctx.output);
        return zipClose(&ctx, ctx.output);
    }

    hddInstallStatus("Installing Ember BIOS", 0, 0);
    ret = zipExtract(&ctx, "dep/bios.bin", bios_size, bios_size);
    hddInstallLog("Ember BIOS ZIP extraction and CRC check: %d", ret);
    ret = closeResult(ctx.output, ret);
    ret = zipClose(&ctx, ret);
    ret = hddInstallOutputFinish(EMBER_BIOS_PATH, 1, ret);
    hddInstallLog("Ember BIOS publish result: %d", ret);
    return ret;
}

/* Install commit-pinned launchers after system/language archive population.
 * Neutrino's complete runtime stays on
 * exFAT, matching NHDDL's ATA layout and DP's game installer. */
static int installLaunchers(HddInstall *in)
{
    static const char *const folders[] = {"APPS", "ART", "CFG", "CHT", "LNG", "THM", "VMC", "CD", "DVD", "POPS", "nhddl", "Ember", "Ember/games"};
    char target[MAX_PATH], name[192];
    int ret;
    uint64_t total = 0, copied = 0;
    if (!(in->flags & HDD_INSTALL_JAIL_SOFTWARE)) return 0;
    if (!in->jail || !in->launcher_count || !in->launcher_files) return -EINVAL;
    for (unsigned i = 0; i < in->launcher_count; i++)
        if (!launcherLicense(in->launcher_files[i].path) && strncmp(in->launcher_files[i].path, "icons/", 6)) total += in->launcher_files[i].size;
    for (unsigned i = 0; i < sizeof(folders) / sizeof(folders[0]); i++) {
        snprintf(target, sizeof(target), "ata0:/%s", folders[i]);
        ret = makeDirectory(target, 0); if (ret < 0) return ret;
    }
    for (unsigned i = 0; i < in->launcher_count; i++) {
        const HddInstallFile *file = &in->launcher_files[i];
        const char *source = file->path;
        if (launcherLicense(source) || !strncmp(source, "icons/", 6)) continue; /* PP.LAUNCHER metadata below. */
        if (!strcmp(source, "scripts/assets/OPL/OPNPS2LD.ELF")) strcpy(target, "pfs0:/launcher/OPNPS2LD.ELF");
        else if (!strcmp(source, "scripts/assets/OPL/RIPTOPL-RA-UNPAKT.ELF")) strcpy(target, "pfs0:/launcher/RIPTOPL-RA-UNPAKT.ELF");
        else if (!strncmp(source, "scripts/assets/Ember/", sizeof("scripts/assets/Ember/") - 1)) snprintf(target, sizeof(target), "ata0:/Ember/%s", source + sizeof("scripts/assets/Ember/") - 1);
        else if (!strcmp(source, "scripts/assets/NHDDL/nhddl.elf")) strcpy(target, "pfs0:/launcher/nhddl.elf");
        else if (!strcmp(source, "scripts/assets/OPL/version.txt")) strcpy(target, "pfs0:/launcher/OPL-version.txt");
        else if (!strcmp(source, "scripts/assets/NHDDL/version.txt")) strcpy(target, "pfs0:/launcher/NHDDL-version.txt");
        else if (!strncmp(source, "scripts/assets/OPL/LNG/", sizeof("scripts/assets/OPL/LNG/") - 1)) snprintf(target, sizeof(target), "ata0:/LNG/%s", source + sizeof("scripts/assets/OPL/LNG/") - 1);
        else if (!strncmp(source, "scripts/assets/neutrino/", sizeof("scripts/assets/neutrino/") - 1)) snprintf(target, sizeof(target), "ata0:/neutrino/%s", source + sizeof("scripts/assets/neutrino/") - 1);
        else return -EINVAL;
        ret = makeParents(target); if (ret < 0) return ret;
        ret = launcherStageName(source, name); if (ret < 0) return ret;
        ret = copyFile(in, name, file->size, target, 1);
        if (ret < 0) return ret;
        copied += file->size;
        if (total) hddInstallOverall(900 + 80 * copied / total, 1000);
    }
    if (in->game_launcher >= HDD_GAME_RIPTOPL) {
        ret = installEmberBios(in);
        if (ret < 0) {
            snprintf(in->error, sizeof(in->error), "Could not install the Ember BIOS at %s (error %d).", EMBER_BIOS_PATH, ret);
            return ret;
        }
        static const char credit[] = "Ember by Gageformer\nhttps://github.com/Gageformer/Ember/releases\n";
        ret = writeNew(in, "ata0:/Ember/README.txt", credit, sizeof(credit) - 1);
        if (ret < 0) return ret;
    }
    return installAppConfig(in, HDD_CONFIG_GAME_LAUNCHER, "ata0:/",
                            in->game_launcher >= HDD_GAME_RIPTOPL ? "settings_riptopl.cfg" : "conf_opl.cfg");
}

static int installLauncherPartition(HddInstall *in, const char *partition, const char *title, const char *id,
                                    const char *elf, const char *arg, const char *icon_path, const char *art_path)
{
    char path[MAX_PATH], name[192], device[64], info[1024];
    unsigned char *icon;
    int index, art, fd, ret, n;
    index = findLauncher(in, icon_path); art = findLauncher(in, art_path);
    if (index < 0 || art < 0 || in->launcher_files[index].size > 1024 * 1024) return -EINVAL;
    icon = malloc(in->launcher_files[index].size); if (!icon) return -ENOMEM;
    ret = launcherStageName(in->launcher_files[index].path, name);
    if (ret < 0) { free(icon); return ret; }
    ret = pathJoin(path, sizeof(path), in->stage, name);
    if (ret >= 0) {
        fd = genOpen(path, FIO_O_RDONLY);
        ret = fd < 0 ? fd : closeResult(fd, readAll(fd, icon, in->launcher_files[index].size));
    }
    if (ret >= 0) {
        hddInstallLog("Creating %s (%u MiB): %s", partition, HDD_INSTALL_APP_MB, title);
        ret = hddInstallPfsPartition(in, HDD_INSTALL_APP_MB, partition);
        ret = ret == HDD_INSTALL_APP_MB ? 0 : ret < 0 ? ret : -ENOSPC;
    }
    if (ret >= 0) ret = InjectHddAppLauncherWithArg(partition, elf, title, icon, in->launcher_files[index].size, arg);
    free(icon);
    if (ret < 0) return ret;
    snprintf(device, sizeof(device), "hdd0:%s", partition);
    ret = fileXioMount("pfs3:", device, FIO_MT_RDWR); if (ret < 0) return ret;
    ret = makeDirectory("pfs3:/res", 0);
    n = snprintf(info, sizeof(info),
        "title = [LCH] %s\ntitle_id = %s\ntitle_sub_id = 0\nrelease_date = \n"
        "developer_id = \npublisher_id = Homebrew\nnote = \ncontent_web = \n"
        "image_topviewflag = 0\nimage_type = 0\nimage_count = 1\nimage_viewsec = 600\n"
        "copyright_viewflag = 0\ncopyright_imgcount = 0\ngenre = \nparental_lock = 1\n"
        "effective_date = 0\nexpire_date = 0\nviolence_flag = 0\ncontent_type = 255\ncontent_subtype = 0\n", title, id);
    if (ret >= 0) ret = writeNew(in, "pfs3:/res/info.sys", info, n);
    if (ret >= 0) ret = launcherStageName(in->launcher_files[art].path, name);
    if (ret >= 0) ret = copyFile(in, name, in->launcher_files[art].size, "pfs3:/res/jkt_001.png", installMayReplace(in));
    { int closed = fileXioUmount("pfs3:"); if (ret >= 0) ret = closed; }
    return ret;
}

static int installGamePartition(HddInstall *in)
{
    if (!(in->flags & HDD_INSTALL_JAIL_SOFTWARE)) return 0;
    int riptopl = in->game_launcher >= HDD_GAME_RIPTOPL;
    const char *title = riptopl ? HDD_INSTALL_RIPTOPL_TITLE : hddInstallGameName(in->game_launcher);
    const char *id = riptopl ? "APP_RIPTOPL" : in->game_launcher == HDD_GAME_NEUTRINO ? "APP_NHDDL" : "APP_OPL";
    char elf[128];
    snprintf(elf, sizeof(elf), "hdd0:__system:pfs:/launcher/%s", hddInstallGameElf(in->game_launcher));
    int ret = installLauncherPartition(in, "PP.LAUNCHER", title, id, elf,
                                       in->game_launcher == HDD_GAME_NEUTRINO ? "-mode=ata" : NULL,
                                       launcherIcon(in), launcherArt(in));
    if (ret >= 0 && hddInstallHosdShortcut(in))
        ret = installLauncherPartition(in, HDD_INSTALL_HOSD_PARTITION, "HOSDMenu", "SYS_OSDMENU",
                                       "hdd0:__system:pfs:/osdmenu/hosdmenu.elf", NULL,
                                       HDD_INSTALL_HOSD_ICON, HDD_INSTALL_HOSD_ART);
    return ret;
}

int hddInstallWriteConfigs(HddInstall *in)
{
    char config[4096];
    int installed = installLaunchers(in);
    if (installed < 0) return installed;
    for (unsigned i = 0; i < 2; i++) {
        int ret = hddInstallConfig(in, i == 0, config, sizeof(config));
        if (ret >= 0) ret = writeNew(in, i ? "pfs1:/osdmenu/OSDMENU.CNF" : "pfs1:/osdmenu/OSDMBR.CNF", config, ret);
        if (ret < 0) return ret;
    }
    /* Install kernels after the system archive, which may contain older copies. */
    if (hddInstallSelectedAsset(in, HI_KERNEL_JPN)) {
        int ret = copyAsset(in, HI_KERNEL_JPN, "pfs0:/p2lboot/vmlinux");
        if (ret < 0) return ret;
    }
    if (in->flags & HDD_INSTALL_PS2LINUX) {
        int ret = makeDirectory("pfs0:/p2lboot", 0);
        if (ret >= 0) ret = copyAsset(in, HI_KERNEL_NTSC, "pfs0:/p2lboot/ps2-linux-ntsc");
        if (ret < 0) return ret;
        ret = copyAsset(in, HI_KERNEL_VGA, "pfs0:/p2lboot/ps2-linux-vga");
        if (ret < 0) return ret;
    }
    hddInstallOverall(980, 1000);
    return 0;
}

int hddInstallApply(HddInstall *in)
{
    int ret = -EINVAL, mounts = 0, stage_mounted = 0;
    static const char *const partitions[] = {"hdd0:__system", "hdd0:__sysconf"};
    static const char *const pfs[] = {"pfs0:", "pfs1:"};
    hddInstallPhase(HDD_INSTALL_PHASE_INSTALL);
    if (!in->ready || !hddInstallSoftwareValid(in) ||
        (in->jail && !(in->flags & HDD_INSTALL_JAIL_SOFTWARE))) goto failed;
    if (in->flags & HDD_INSTALL_EXISTING) {
        ret = hddInstallValidateExistingPartitions(in);
        if (ret < 0) goto failed;
    }
    ret = hddInstallMountStage(in);
    if (ret < 0) goto failed;
    stage_mounted = 1;
    ret = hddInstallFindStage(in);
    if (ret < 0) {
        hddInstallUnmountStage(in);
        snprintf(in->error, sizeof(in->error), "The temporary installer folder is missing or has a different owner. Software installation has not started.");
        return ret;
    }
    /* Size/format checks do not scan complete files or calculate hashes. */
    for (unsigned asset = 0; asset < HDD_INSTALL_ASSETS; asset++) {
        if (!hddInstallSelectedAsset(in, asset)) continue;
        ret = checkFileSize(in, hddInstallAssetName(asset), in->sizes[asset]);
        if (ret < 0) break;
    }
    if (ret >= 0) ret = checkLaunchers(in);
    if (ret < 0) goto failed;
    if (in->flags & HDD_INSTALL_JAIL_SOFTWARE) {
        /* Partition setup uses __common for Your Saves. With ATA staging,
         * mount it just for this step. PFS staging already holds the mount. */
        if (in->stage_on_ata) {
            ret = fileXioMount("pfs2:", "hdd0:__common", FIO_MT_RDWR);
            if (ret < 0) goto failed;
        }
        ret = in->flags & HDD_INSTALL_EXISTING ? hddInstallEnsureDirectory("pfs2:/Your Saves") :
              hddInstallPsbbnPartitions(in);
        if (in->stage_on_ata && !hddInstallRecoveryFault()) {
            int closed = fileXioUmount("pfs2:");
            if (ret >= 0) ret = closed;
        }
        if (ret < 0) goto failed;
    }
    for (unsigned i = 0; i < 2; i++) {
        hddInstallLog("MOUNT %s -> %s", partitions[i], pfs[i]);
        ret = fileXioMount(pfs[i], partitions[i], FIO_MT_RDWR);
        hddInstallLog("MOUNT rc=%d", ret);
        if (ret < 0) goto failed;
        mounts++;
    }
    if (in->flags & HDD_INSTALL_APPS) {
        ret = installApps(in);
        if (ret < 0) goto failed;
    }
    ret = installGamePartition(in);
    if (ret < 0) goto failed;
    if (in->flags & HDD_INSTALL_HOSD) {
        const char *dirs[] = {"pfs0:/osdmenu", "pfs0:/osd100", "pfs1:/osdmenu"};
        for (unsigned i = 0; i < 3; i++) { ret = makeDirectory(dirs[i], 0); if (ret < 0) goto failed; }
        ret = copyAsset(in, HI_HOSD, "pfs0:/osdmenu/hosdmenu.elf");
        if (ret >= 0 && !(in->flags & HDD_INSTALL_PSBBN)) ret = osdResources(in, "pfs0:/osd100");
        if (ret < 0) goto failed;
        if (!(in->flags & HDD_INSTALL_PSBBN)) {
            ret = hddInstallWriteConfigs(in);
            if (ret < 0) goto failed;
        }
    }
    ret = 0;
failed:
    if (ret < 0 && ret != -ECANCELED) hddInstallLog("ERROR apply rc=%d", ret);
    while (mounts && !hddInstallRecoveryFault()) {
        int closed = fileXioUmount(pfs[--mounts]);
        if (ret >= 0 && closed < 0) ret = closed;
    }
    if (stage_mounted) {
        int closed = hddInstallUnmountStage(in);
        if (ret >= 0) ret = closed;
    }
    if (ret < 0 && ret != -ECANCELED)
        snprintf(in->error, sizeof(in->error), "Software installation is incomplete (error %d).", ret);
    if (ret >= 0) hddInstallOverall(100, 1000);
    return ret;
}

#define PSBBN_VERSION_PATH "pfs0:/p2lboot/launchstation-version.txt"
#define HOSD_VERSION_PATH "pfs0:/osdmenu/version.txt"
#define MBR_VERSION_PATH "pfs0:/osdmenu/mbr-version.txt"
#define UPDATE_OWNER HDD_INSTALL_UPDATE_STAGE "/OWNER.TXT"
#define UPDATE_INDEX HDD_INSTALL_UPDATE_STAGE "/EXT2.IDX"
#define HOSD_ELF_PATH "pfs0:/osdmenu/hosdmenu.elf"
static const char updateOwner[] = "Launchstation PSBBN DP Update v1\n";

static int readSmallFile(const char *path, char *text, unsigned capacity)
{
    int fd = genOpen(path, FIO_O_RDONLY);
    text[0] = 0;
    if (fd < 0) {
        if (fd == -ENOENT || (!strncmp(path, "ata", 3) && (fd == -4 || fd == -5))) return 0;
        return fd;
    }
    s64 size = genLseek(fd, 0, SEEK_END);
    if (size < 0 || size >= capacity || genLseek(fd, 0, SEEK_SET) != 0)
        return closeResult(fd, -EINVAL);
    int ret = closeResult(fd, readAll(fd, text, size));
    if (ret >= 0) text[size] = 0;
    return ret;
}

static void readField(const char *text, const char *key, char *out, size_t size)
{
    out[0] = 0;
    size_t length = key ? strlen(key) : 0;
    for (const char *p = text; *p; ) {
        const char *end = strchr(p, '\n');
        if (!end) end = p + strlen(p);
        if (!key || ((size_t)(end - p) > length && !memcmp(p, key, length) &&
                     (p[length] == '=' || isspace((unsigned char)p[length])))) {
            const char *value = p + length;
            while (value < end && isspace((unsigned char)*value)) value++;
            if (!key || (value < end && *value++ == '=')) {
                while (value < end && isspace((unsigned char)*value)) value++;
                const char *last = end;
                while (last > value && isspace((unsigned char)last[-1])) last--;
                if ((size_t)(last - value) < size) {
                    memcpy(out, value, last - value);
                    out[last - value] = 0;
                }
                return;
            }
        }
        if (!*end) break;
        p = end + 1;
    }
}

#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
static unsigned versionParts(const char *version, unsigned parts[3])
{
    if (*version == 'v') version++;
    unsigned count = 0;
    for (; count < 3; count++) {
        if (!isdigit((unsigned char)*version)) return 0;
        char *end;
        unsigned long value = strtoul(version, &end, 10);
        if (value > 65535) return 0;
        parts[count] = value;
        if (!*end) return count + 1;
        if (*end != '.') return 0;
        version = end + 1;
    }
    return 0;
}

static int newerVersion(const char *available, const char *installed)
{
    unsigned latest[3] = {0}, current[3] = {0};
    if (!versionParts(available, latest)) return 0;
    if (!versionParts(installed, current)) return 1;
    for (unsigned i = 0; i < 3; i++) if (latest[i] != current[i]) return latest[i] > current[i];
    return 0;
}

#endif

static void archiveVersion(const char *name, char out[24])
{
    const char *start = strstr(name, "-v");
    out[0] = 0;
    if (!start) return;
    start += 2;
    const char *end = strstr(start, ".tar.gz");
    if (end && end - start < 24) snprintf(out, 24, "%.*s", (int)(end - start), start);
}

static int validLanguage(const char *code)
{
    return strlen(code) == 3 && strspn(code, "abcdefghijklmnopqrstuvwxyz") == 3;
}

static int markerWrite(const char *path, const char *contents)
{
    int fd = hddInstallOutputOpen(path, 1);
    if (fd < 0) return fd;
    int ret = closeResult(fd, writeAll(fd, contents, strlen(contents)));
    return hddInstallOutputFinish(path, 1, ret);
}

typedef struct {
    char magic[8];
    uint32_t serial, apa_sectors, assets, sizes[HI_EMBER_DEPS]; /* Keep the LSRBLD1 record size. */
    char language[4], enter;
    char archives[2][128], channels[128];
} UpdateRebuild;

int hddInstallUpdateSaveRebuild(HddInstall *in)
{
    if (in->update_rebuild) return 0;
    UpdateRebuild record = {.magic = "LSRBLD1", .serial = in->update_serial,
                            .apa_sectors = in->apa_sectors, .assets = in->update_assets,
                            .enter = in->update_enter};
    memcpy(record.sizes, in->sizes, sizeof(record.sizes));
    memcpy(record.language, in->language.code, sizeof(record.language));
    memcpy(record.archives, in->archives, sizeof(record.archives));
    memcpy(record.channels, in->channels, sizeof(record.channels));
    int fd = hddInstallOutputOpen(HDD_INSTALL_UPDATE_REBUILD, 0);
    if (fd < 0) return fd;
    int ret = closeResult(fd, writeAll(fd, &record, sizeof(record)));
    ret = hddInstallOutputFinish(HDD_INSTALL_UPDATE_REBUILD, 0, ret);
    if (ret >= 0) in->update_rebuild = 1;
    return ret;
}

static int readRebuild(HddInstall *in)
{
    UpdateRebuild record;
    int fd = genOpen(HDD_INSTALL_UPDATE_REBUILD, FIO_O_RDONLY);
    if (fd < 0) return fd;
    int ret = genLseek(fd, 0, SEEK_END) == sizeof(record) && genLseek(fd, 0, SEEK_SET) == 0
                  ? readAll(fd, &record, sizeof(record)) : -EINVAL;
    ret = closeResult(fd, ret);
    if (ret < 0) return ret;
    unsigned system = (1u << HI_SYSTEM) | (1u << HI_LANGUAGE);
    unsigned allowed = HDD_INSTALL_UPDATE_ARCHIVES | HDD_INSTALL_UPDATE_OSD | (1u << HI_KERNEL_JPN);
    if (memcmp(record.magic, "LSRBLD1", sizeof(record.magic)) ||
        record.serial != in->update_serial || record.apa_sectors != in->apa_sectors ||
        (record.assets & ~allowed) || !(record.assets & ((1u << HI_SYSTEM) | (1u << HI_CHANNELS))) ||
        ((record.assets & (1u << HI_SYSTEM)) && (record.assets & system) != system) ||
        record.language[3] || !validLanguage(record.language) ||
        (record.enter && record.enter != 'O' && record.enter != 'X') ||
        record.archives[0][127] || record.archives[1][127] || record.channels[127]) return -EINVAL;
    unsigned files = record.assets;
    if (files & HDD_INSTALL_UPDATE_OSD) files |= 1u << HI_HOSD_VERSION;
    for (unsigned i = 0; i < HDD_INSTALL_ASSETS; i++) {
        if (!(files & (1u << i))) continue;
        char path[MAX_PATH];
        iox_stat_t st;
        ret = pathJoin(path, sizeof(path), in->stage, hddInstallAssetName(i));
        if (ret >= 0) ret = genGetStat(path, &st);
        if (ret < 0) return ret;
        if (!FIO_S_ISREG(st.mode) || st.hisize || !st.size || st.size != record.sizes[i]) return -EINVAL;
    }
    memcpy(in->sizes, record.sizes, sizeof(record.sizes));
    memcpy(in->language.code, record.language, sizeof(in->language.code));
    memcpy(in->archives, record.archives, sizeof(in->archives));
    memcpy(in->channels, record.channels, sizeof(in->channels));
    in->update_assets = record.assets;
    in->update_enter = record.enter;
    return 0;
}

static int readUpdateMarkers(HddInstall *in)
{
    char text[2048], upstream[2048], code[8], value[24];
    memset(in->update_have, 0, sizeof(in->update_have));
    memset(in->update_osd, 0, sizeof(in->update_osd));
    int ret = readSmallFile("ata0:/version.txt", upstream, sizeof(upstream));
    if (ret < 0) return ret;
    ret = readSmallFile(PSBBN_VERSION_PATH, text, sizeof(text));
    if (ret < 0) return ret;
    const char *marker = text[0] ? text : upstream;
    readField(marker, NULL, in->update_have[0], sizeof(in->update_have[0]));
    readField(marker, "LANG_VER", in->update_have[1], sizeof(in->update_have[1]));
    readField(marker, "CHAN_VER", in->update_have[2], sizeof(in->update_have[2]));
    readField(marker, "LANG", code, sizeof(code));
    if (validLanguage(code)) memcpy(in->language.code, code, 4);
    readField(upstream, "ENTER", value, sizeof(value));
    if (!value[0]) readField(marker, "ENTER", value, sizeof(value));
    in->update_enter = value[0] && !value[1] && (value[0] == 'O' || value[0] == 'X') ? value[0] : 0;
    const char *paths[] = {HOSD_VERSION_PATH, MBR_VERSION_PATH};
    for (unsigned i = 0; i < 2; i++) {
        ret = readSmallFile(paths[i], text, sizeof(text));
        if (ret < 0) return ret;
        readField(text, NULL, in->update_osd[i], sizeof(in->update_osd[i]));
        if (!in->update_osd[i][0]) readField(upstream, "OSDMenu", in->update_osd[i], sizeof(in->update_osd[i]));
    }
    return 0;
}

static void updateStageReady(HddInstall *in)
{
    snprintf(in->stage, sizeof(in->stage), "%s", HDD_INSTALL_UPDATE_STAGE);
    in->stage_on_ata = in->owned = in->stage_ready = 1;
}

int hddInstallUpdateReadInstalled(HddInstall *in)
{
    HddFormatPlan plan;
    int ret = hddInstallUpdateDisk(&plan);
    if (ret < 0) {
        snprintf(in->error, sizeof(in->error), "Could not validate the drive's APA-Jail A2 layout (error %d).", ret);
        return ret;
    }
    iox_stat_t st;
    ret = genGetStat(UPDATE_INDEX, &st);
    if (ret < 0 && ret != -ENOENT) return ret;
    in->update_pending = ret == 0;
    ret = outputExists(HDD_INSTALL_UPDATE_REBUILD);
    if (ret < 0) return ret;
    in->update_rebuild = ret;
    in->update_pending |= in->update_rebuild;
    char owner[64];
    ret = readSmallFile(UPDATE_OWNER, owner, sizeof(owner));
    if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
    if (ret >= 0 && !strcmp(owner, updateOwner)) updateStageReady(in);
    else if (in->update_pending) return ret < 0 ? ret : -EINVAL;
    hddInstallLog("Existing APA-Jail: APA=%u sectors; exFAT starts at LBA %u",
                  (unsigned)plan.apa_sectors, (unsigned)plan.exfat_start);
    if (in->update_pending) hddInstallLog("Found an interrupted PSBBN filesystem update");
    in->update_serial = plan.serial;
    in->apa_sectors = plan.apa_sectors;
    ret = fileXioMount("pfs0:", "hdd0:__system", FIO_MT_RDONLY);
    if (ret < 0) return ret;
    ret = readUpdateMarkers(in);
    int closed = fileXioUmount("pfs0:");
    if (ret >= 0) ret = closed;
    if (ret >= 0 && in->update_rebuild) {
        ret = readRebuild(in);
        if (ret < 0)
            snprintf(in->error, sizeof(in->error), "Could not read the staged PSBBN rebuild (error %d).", ret);
    }
    return ret;
}

int hddInstallRecordVersions(HddInstall *in)
{
    unsigned updates = in->update_done;
    if (!in->update_assets) {
        if (in->sizes[HI_HOSD_VERSION]) updates |= HDD_INSTALL_UPDATE_OSD;
        if (in->flags & HDD_INSTALL_PSBBN) updates |= HDD_INSTALL_UPDATE_ARCHIVES;
    }
    if (!updates) return 0;
    int ret = fileXioMount("pfs0:", "hdd0:__system", FIO_MT_RDWR);
    if (ret < 0) return ret;
    if (updates & HDD_INSTALL_UPDATE_ARCHIVES) {
        char versions[3][24], record[160];
        memcpy(versions, in->update_have, sizeof(versions));
        if (updates & (1u << HI_SYSTEM)) archiveVersion(in->archives[0], versions[0]);
        if (updates & (1u << HI_LANGUAGE)) archiveVersion(in->archives[1], versions[1]);
        if (updates & (1u << HI_CHANNELS)) archiveVersion(in->channels, versions[2]);
        snprintf(record, sizeof(record), "%s\nLANG = %s\nLANG_VER = %s\nCHAN_VER = %s\nENTER = %c\n",
                 versions[0], in->language.code, versions[1], versions[2],
                 in->update_enter ? in->update_enter : hddInstallCircleConfirms(in) ? 'O' : 'X');
        ret = markerWrite(PSBBN_VERSION_PATH, record);
    }
    if (ret >= 0 && (updates & (1u << HI_HOSD)))
        ret = copyFile(in, hddInstallAssetName(HI_HOSD_VERSION), in->sizes[HI_HOSD_VERSION], HOSD_VERSION_PATH, 1);
    if (ret >= 0 && (updates & (1u << HI_MBR)))
        ret = copyFile(in, hddInstallAssetName(HI_HOSD_VERSION), in->sizes[HI_HOSD_VERSION], MBR_VERSION_PATH, 1);
    if (ret >= 0) ret = fileXioSync("pfs0:", 0);
    int closed = hddInstallRecoveryFault() ? HDD_INSTALL_ATA_TIMEOUT : fileXioUmount("pfs0:");
    if (ret >= 0) ret = closed;
    if (ret >= 0) ret = fileXioDevctl("hdd0:", HDIOC_FLUSH, NULL, 0, NULL, 0);
    return ret;
}

#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
static int updateStage(HddInstall *in)
{
    char marker[64];
    iox_stat_t st;
    int ret = genGetStat(HDD_INSTALL_UPDATE_STAGE, &st);
    if (ret == -ENOENT) {
        ret = genMkdir(HDD_INSTALL_UPDATE_STAGE, 0777);
        if (ret < 0) return ret;
        int fd = genOpen(UPDATE_OWNER, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_EXCL);
        ret = fd < 0 ? fd : closeResult(fd, writeAll(fd, updateOwner, sizeof(updateOwner) - 1));
        if (ret < 0 && !hddInstallRecoveryFault()) genRmdir(HDD_INSTALL_UPDATE_STAGE);
    } else {
        if (ret < 0 || !FIO_S_ISDIR(st.mode)) return ret < 0 ? ret : -EEXIST;
        ret = readSmallFile(UPDATE_OWNER, marker, sizeof(marker));
        if (ret >= 0 && strcmp(marker, updateOwner)) ret = -EEXIST;
    }
    if (ret >= 0) updateStageReady(in);
    return ret;
}

static void selectUpdates(HddInstall *in, const char *osd_version, int mbr_present, int hosd_present)
{
    char remote[24];
    archiveVersion(in->archives[0], remote);
    if (!newerVersion(in->update_have[0], remote)) {
        if (newerVersion(remote, in->update_have[0])) in->update_assets |= (1u << HI_SYSTEM) | (1u << HI_LANGUAGE);
        archiveVersion(in->archives[1], remote);
        if (newerVersion(remote, in->update_have[1])) in->update_assets |= 1u << HI_LANGUAGE;
        archiveVersion(in->channels, remote);
        if (in->channels[0] && newerVersion(remote, in->update_have[2])) in->update_assets |= 1u << HI_CHANNELS;
    }
    if ((in->update_assets & (1u << HI_SYSTEM)) && hddInstallSelectedAsset(in, HI_KERNEL_JPN) &&
        in->update_enter != 'X') in->update_assets |= 1u << HI_KERNEL_JPN;

    if (!mbr_present || newerVersion(osd_version, in->update_osd[1])) in->update_assets |= 1u << HI_MBR;
    if (!hosd_present || newerVersion(osd_version, in->update_osd[0]))
        in->update_assets |= 1u << HI_HOSD;
}

static int downloadUpdates(HddInstall *in, const char **phase)
{
    HttpsResponse response;
    char path[256], remote[24], local[MAX_PATH], unused[96] = {0};
    unsigned numbers[3] = {0};
    int ret;
    in->update_assets = 0;
    if (!in->commit[0]) {
        ret = request(in, HDD_INSTALL_API "/git/ref/heads/main", &response);
        if (ret < 0) return ret;
        ret = hddInstallCommit(response.body, in->commit) ? 0 : -EINVAL;
        httpsResponseFree(&response);
        if (ret < 0) return ret;
    }
    if (!in->archive_item[0]) {
        ret = upstreamText(in, "scripts/PSBBN-Installer.sh", &response);
        if (ret >= 0 && !hddInstallArchiveItem(response.body, in->archive_item)) ret = -EINVAL;
        httpsResponseFree(&response);
        if (ret < 0) return ret;
    }
    ret = psbbnArchiveManifest(in, unused, phase);
    if (ret < 0) return ret;
    *phase = "OSDMenu version";
    ret = upstreamText(in, hddInstallAssetPath(HI_HOSD_VERSION), &response);
    if (ret < 0) return ret;
    readField(response.body, NULL, remote, sizeof(remote));
    httpsResponseFree(&response);
    if (!versionParts(remote, numbers)) return -EINVAL;
    int mbr = hddInstallUpdateMbrPresent();
    if (mbr < 0) return mbr;
    ret = fileXioMount("pfs0:", "hdd0:__system", FIO_MT_RDONLY);
    if (ret < 0) return ret;
    iox_stat_t st;
    int hosd = genGetStat(HOSD_ELF_PATH, &st);
    ret = fileXioUmount("pfs0:");
    if (ret < 0) return ret;
    if (hosd < 0 && hosd != -ENOENT) return hosd;
    selectUpdates(in, remote, mbr, hosd >= 0 && FIO_S_ISREG(st.mode) && st.size);
    hddInstallLog("PSBBN repository revision %.7s, language %s, OSDMenu release %s", in->commit, in->language.code, remote);
    if (!in->update_assets) return 0;

    for (unsigned osd = 0; osd < 2; osd++) {
        unsigned mask = osd ? HDD_INSTALL_UPDATE_OSD : 1u << HI_KERNEL_JPN;
        if (!(in->update_assets & mask)) continue;
        snprintf(path, sizeof(path), HDD_INSTALL_API "/contents/scripts/assets/%s?ref=%s", osd ? "osdmenu" : "kernel", in->commit);
        ret = request(in, path, &response);
        if (ret < 0) return ret;
        for (unsigned i = 0; i < HDD_INSTALL_ASSETS; i++) {
            if (!(in->update_assets & mask & (1u << i))) continue;
            if (!hddInstallAssetMetadata(response.body, hddInstallAssetName(i), &in->sizes[i])) ret = -EINVAL;
        }
        httpsResponseFree(&response);
        if (ret < 0) return ret;
    }
    ret = updateStage(in);
    if (ret < 0) return ret;
    hddInstallLog("Update downloads and log: %s", in->stage);
    hddInstallLogFlush(in);
    if (in->update_assets & HDD_INSTALL_UPDATE_OSD) {
        snprintf(local, sizeof(local), "%s/%s", in->stage, hddInstallAssetName(HI_HOSD_VERSION));
        char version[32];
        int n = snprintf(version, sizeof(version), "%s\n", remote);
        ret = markerWrite(local, version);
        if (ret < 0) return ret;
        in->sizes[HI_HOSD_VERSION] = n;
    }
    uint64_t total = 0, done = 0;
    for (unsigned i = 0; i < HDD_INSTALL_ASSETS; i++) if (in->update_assets & (1u << i)) total += in->sizes[i];
    for (unsigned i = 0; i < HDD_INSTALL_ASSETS; i++) {
        if (!(in->update_assets & (1u << i))) continue;
        const char *name = hddInstallAssetName(i);
        char url[512];
        if ((1u << i) & HDD_INSTALL_UPDATE_ARCHIVES)
            snprintf(url, sizeof(url), "https://archive.org/download/%s/%s", in->archive_item,
                     i == HI_CHANNELS ? in->channels : in->archives[i - HI_SYSTEM]);
        else snprintf(url, sizeof(url), "https://raw.githubusercontent.com/" HDD_INSTALL_REPOSITORY "/%s/%s", in->commit, hddInstallAssetPath(i));
        *phase = name;
        hddInstallLog("Downloading %s (%u bytes)", name, (unsigned)in->sizes[i]);
        hddInstallLog("URL: %s", url);
        hddInstallLogFlush(in);
        InstallTransfer transfer = {name, done, total, in->sizes[i]};
        ret = downloadFile(in, url, name, in->sizes[i], &transfer);
        if (ret < 0) return ret;
        done += in->sizes[i];
    }
    hddInstallPhase(HDD_INSTALL_PHASE_CHECK);
    hddInstallStatus("Checking downloaded update files", 0, 0);
    return checkBootBinaries(in, in->update_assets);
}

int hddInstallUpdateDownload(HddInstall *in)
{
    const char *phase = "PSBBN DP repository";
    hddInstallPhase(HDD_INSTALL_PHASE_DOWNLOAD);
    httpsSetCaBundle(in->ca_data, in->ca_size);
    httpsSetStatusCallback(installerHttpsStatus, &phase);
    httpsDownloadBatchBegin();
    int ret = downloadUpdates(in, &phase);
    httpsDownloadBatchEnd();
    httpsSetStatusCallback(NULL, NULL);
    httpsSetCaBundle(NULL, 0);
    if (ret < 0 && !in->error[0]) snprintf(in->error, sizeof(in->error), "Could not check or stage %s (error %d).", phase, ret);
    return ret;
}
#else
int hddInstallUpdateDownload(HddInstall *in) { (void)in; return -ENOSYS; }
#endif

static int updatePfsAsset(HddInstall *in, unsigned asset, const char *path)
{
    int ret = fileXioMount("pfs0:", "hdd0:__system", FIO_MT_RDWR);
    if (ret < 0) return ret;
    if (asset == HI_HOSD) ret = hddInstallEnsureDirectory("pfs0:/osdmenu");
    if (ret >= 0) ret = copyFile(in, hddInstallAssetName(asset), in->sizes[asset], path, 1);
    if (ret >= 0) ret = fileXioSync("pfs0:", 0);
    int closed = hddInstallRecoveryFault() ? HDD_INSTALL_ATA_TIMEOUT : fileXioUmount("pfs0:");
    return ret < 0 ? ret : closed;
}

int hddInstallUpdateApply(HddInstall *in)
{
    HddFormatPlan plan;
    int started, ret = hddInstallUpdateDisk(&plan), failure = 0;
    if (ret < 0) return ret;
    if (plan.serial != in->update_serial || plan.apa_sectors != in->apa_sectors) return -EINVAL;
    unsigned archives = in->update_assets & HDD_INSTALL_UPDATE_ARCHIVES;
    if (in->update_assets) hddInstallPhase(HDD_INSTALL_PHASE_INSTALL);
    if (archives || in->update_pending) {
        hddInstallStatus(in->update_pending ? "Resuming PSBBN filesystem update" : "Applying PSBBN DP archives", 0, 0);
        ret = hddInstallFinishExisting(&plan, NULL, &started, hddInstallPsbbnUpdatePayload, in);
        if (ret >= 0 && (in->update_assets & (1u << HI_KERNEL_JPN)))
            ret = updatePfsAsset(in, HI_KERNEL_JPN, "pfs0:/p2lboot/vmlinux");
        if (ret >= 0) {
            hddInstallLog(in->update_pending ? "Resumed PSBBN filesystem update" : "PSBBN DP archives applied");
            in->update_pending = 0;
            in->update_done |= archives;
        } else {
            hddInstallLog("ERROR applying PSBBN DP archives: %d", ret);
            failure = ret;
        }
    }
    if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
    if (in->update_assets & (1u << HI_HOSD)) {
        hddInstallStatus("Updating HOSDMenu", 0, 0);
        ret = updatePfsAsset(in, HI_HOSD, HOSD_ELF_PATH);
        if (ret >= 0) in->update_done |= 1u << HI_HOSD;
        else if (!failure) failure = ret;
        hddInstallLog("%s (result %d)", ret < 0 ? "ERROR updating HOSDMenu" : "HOSDMenu updated", ret);
    }
    if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
    if (in->update_assets & (1u << HI_MBR)) {
        hddInstallStatus("Updating OSDMenu MBR", 0, 0);
        ret = hddInstallFinishExisting(&plan, HDD_INSTALL_UPDATE_STAGE "/OSDMBR.XLF", &started, NULL, NULL);
        if (ret >= 0) in->update_done |= 1u << HI_MBR;
        else if (!failure) failure = ret;
        hddInstallLog("%s (result %d)", ret < 0 ? "ERROR updating OSDMenu MBR" : "OSDMenu MBR updated", ret);
    }
    if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
    int versions_saved = 0;
    if (in->update_done) {
        hddInstallPhase(HDD_INSTALL_PHASE_FINISH);
        hddInstallStatus("Saving installed component versions", 0, 0);
        ret = hddInstallRecordVersions(in);
        versions_saved = ret >= 0;
        if (ret < 0 && !failure) failure = ret;
    }
    if (in->update_rebuild && archives && versions_saved && (in->update_done & archives) == archives) {
        char path[] = HDD_INSTALL_UPDATE_REBUILD;
        ret = genRemove(path);
        if (ret >= 0) ret = fileXioDevctl("hdd0:", HDIOC_FLUSH, NULL, 0, NULL, 0);
        if (ret >= 0) in->update_rebuild = 0;
        else if (!failure) failure = ret;
    }
    if (!failure && in->update_assets && in->update_done) {
        char path[MAX_PATH];
        for (unsigned i = 0; i < HDD_INSTALL_ASSETS; i++) {
            if (((in->update_assets | (1u << HI_HOSD_VERSION)) & (1u << i)) &&
                pathJoin(path, sizeof(path), in->stage, hddInstallAssetName(i)) == 0) genRemove(path);
        }
    }
    return failure;
}
