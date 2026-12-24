#include "launchelf.h"
#include "dash_internal.h"
#include "hdd_install.h"
#include "install_ext2.h"
#include "hdd_install_recovery.h"
#include "hdd_install_resume.h"
#include "hdd_install_overlay.h"

/* Match DP's creation order, using the standard driver's 128 MiB minimum.
 * All volumes are single APA extents, so Linux's 4 MiB main-header mapping
 * is unambiguous. The UI checks HDIOC_MAXSECTOR before any download/erase. */
static const char *const linux_names[HDD_INSTALL_LINUX_PARTITIONS] = {
    "__linux.1", "__linux.2", "__linux.4", "__linux.5",
    "__linux.6", "__linux.7", "__linux.9", "__linux.8", "__linux.3", "__linux.10"
};
static const char *const pfs_names[3] = {"__system", "__sysconf", "__contents"};
/* Reserve pfs2 for __common when the installer cache is on PFS. */
static const unsigned pfs_slots[3] = {0, 1, 3};
static const char *const required_paths[] = {
    "__system/p2lboot/osdboot.elf", "__system/p2lboot/vmlinux",
    "__linux.1/sbin/init", "__linux.1/bin/sh", "__linux.1/etc/fstab",
    "__linux.4/bn/script/utility/sysconf.xml"
};
enum {
    REQUIRED_PATHS = sizeof(required_paths) / sizeof(*required_paths),
    REQUIRED_OSD = 7,
    SYSTEM_REBUILD = (1u << 0) | (1u << 2) | (1u << 3), /* __linux.1, .4, .5 */
    CHANNEL_REBUILD = 1u << 6 /* __linux.9 */
};
static uint32_t le32(const unsigned char *p)
{ return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int existingExtent(const HddInstall *in, const char *name, unsigned type,
                          unsigned minimum_mb, unsigned maximum_mb, uint32_t *start, uint32_t *sectors)
{
    char path[64];
    iox_stat_t st;
    snprintf(path, sizeof(path), "hdd0:%s", name);
    int ret = fileXioGetStat(path, &st);
    if (ret == -ENOENT) return 0;
    if (ret < 0) return ret;
    if (st.mode != type || st.attr || st.private_0 ||
        st.size < minimum_mb * 2048u || st.size > maximum_mb * 2048u ||
        (st.size & (st.size - 1)) || st.private_5 < 2048 || st.private_5 % st.size ||
        st.size > in->apa_sectors || st.private_5 > in->apa_sectors - st.size) return 0;
    *start = st.private_5; *sectors = st.size;
    return 1;
}

int hddInstallInspectPartitions(HddInstall *in)
{
    HddInstall defaults = {.flags = HDD_INSTALL_PS2LINUX};
    unsigned available = in->jail ? HDD_INSTALL_PAYLOAD : HDD_INSTALL_PS2LINUX;
    memset(in->linux, 0, sizeof(in->linux));
    in->contents_mb = 0;
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
        unsigned dependent = i == HDD_INSTALL_SWAP_INDEX ? HDD_INSTALL_PAYLOAD :
            i < HDD_INSTALL_ROOT_INDEX ? HDD_INSTALL_PSBBN : HDD_INSTALL_PS2LINUX;
        if (!(available & dependent)) continue;
        unsigned minimum = hddInstallPartitionMb(&defaults, i);
        unsigned maximum = i == HDD_INSTALL_MUSIC_INDEX ? 32768 :
            i == HDD_INSTALL_HOME_INDEX ? HDD_INSTALL_HOME_MAX_MB : minimum;
        int ret = existingExtent(in, linux_names[i], i == HDD_INSTALL_SWAP_INDEX ? 0x82u : 0x83u,
                                 minimum, maximum, &in->linux[i].start, &in->linux[i].sectors);
        if (ret < 0) return ret;
        if (!ret) available &= ~dependent;
    }
    if (available & HDD_INSTALL_PSBBN) {
        uint32_t start, sectors;
        int ret = existingExtent(in, "__contents", 0x100, 1024, 32768, &start, &sectors);
        if (ret < 0) return ret;
        if (ret) in->contents_mb = sectors / 2048;
        else available &= ~HDD_INSTALL_PSBBN;
    }
    in->music_mb = in->linux[HDD_INSTALL_MUSIC_INDEX].sectors / 2048;
    in->linux_home_mb = in->linux[HDD_INSTALL_HOME_INDEX].sectors / 2048;
    return available;
}

int hddInstallValidateExistingPartitions(const HddInstall *in)
{
    HddInstall defaults = {.flags = HDD_INSTALL_PS2LINUX};
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
        if (!hddInstallUsesLinuxPartition(in->flags, i)) continue;
        uint32_t start, sectors;
        unsigned mb = hddInstallPartitionMb(in, i);
        unsigned minimum = hddInstallPartitionMb(&defaults, i);
        unsigned maximum = i == HDD_INSTALL_MUSIC_INDEX ? 32768 :
            i == HDD_INSTALL_HOME_INDEX ? HDD_INSTALL_HOME_MAX_MB : minimum;
        if (mb < minimum || mb > maximum) return -EINVAL;
        int ret = existingExtent(in, linux_names[i], i == HDD_INSTALL_SWAP_INDEX ? 0x82u : 0x83u,
                                 mb, mb, &start, &sectors);
        if (ret <= 0 || start != in->linux[i].start || sectors != in->linux[i].sectors)
            return ret < 0 ? ret : -EINVAL;
    }
    if (in->flags & HDD_INSTALL_PSBBN) {
        uint32_t start, sectors;
        if (in->contents_mb < 1024 || in->contents_mb > 32768) return -EINVAL;
        int ret = existingExtent(in, "__contents", 0x100, in->contents_mb, in->contents_mb, &start, &sectors);
        if (ret <= 0) return ret < 0 ? ret : -EINVAL;
    }
    return 0;
}

int hddInstallPsbbnPartitions(HddInstall *in)
{
    char path[96];
    int ret;
    if (!in->jail) return -EINVAL;
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
        unsigned mb = hddInstallPartitionMb(in, i);
        iox_stat_t st;
        if (!mb) continue;
        ret = hddInstallCancelPoint();
        if (ret < 0) return ret;
        hddInstallLog("Create %s: %u MiB type=%s", linux_names[i], mb, i == 1 ? "SWAP" : "EXT2");
        hddInstallLogFlush(in);
        snprintf(path, sizeof(path), "hdd0:%s", linux_names[i]);
        if (in->owned && (in->recovery_attempts || in->resumed) && fileXioGetStat(path, &st) >= 0) {
            if (st.size != mb * 2048u || st.attr || st.private_0 || st.mode != (i == 1 ? 0x82u : 0x83u) ||
                in->apa_sectors < st.size || st.private_5 < 2048 || st.private_5 > in->apa_sectors - st.size) return -EINVAL;
            in->linux[i].start = st.private_5; in->linux[i].sectors = st.size;
            hddInstallLog("RECOVERY reusing %s: LBA=%u sectors=%u", linux_names[i],
                          (unsigned)st.private_5, (unsigned)st.size);
            continue;
        }
        if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
        ret = hddCheckAllocation(mb * 2048u);
        hddInstallLog("Allocation check %s: rc=%d", linux_names[i], ret);
        if (ret < 0) return ret;
        hddInstallStatus("Creating APA partitions", i, in->flags & HDD_INSTALL_PS2LINUX ? 11 : 9);
        /* The stock driver's size lookup accepts 1G/2G, not 1024M/2048M. */
        snprintf(path, sizeof(path), "hdd0:%s,,,%u%c,%s", linux_names[i],
                 mb >= 1024 ? mb / 1024 : mb,
                 mb >= 1024 ? 'G' : 'M', i == 1 ? "EXT2SWAP" : "EXT2");
        hddInstallLog("OPEN %s", path);
        hddInstallLogFlush(in);
        ret = fileXioOpen(path, FIO_O_CREAT | FIO_O_EXCL | FIO_O_RDWR, 0);
        hddInstallLog("OPEN %s: rc=%d", linux_names[i], ret);
        if (ret < 0) return ret;
        ret = fileXioClose(ret);
        hddInstallLog("CLOSE %s: rc=%d", linux_names[i], ret);
        if (ret < 0) return ret;
        snprintf(path, sizeof(path), "hdd0:%s", linux_names[i]);
        ret = fileXioGetStat(path, &st);
        hddInstallLog("STAT %s: rc=%d", linux_names[i], ret);
        if (ret < 0) return ret;
        hddInstallLog("Partition %s: LBA=%u sectors=%u type=0x%x flags=0x%x subs=%u", linux_names[i],
                      (unsigned)st.private_5, (unsigned)st.size, (unsigned)st.mode, (unsigned)st.attr, (unsigned)st.private_0);
        if (st.private_0 || st.attr || st.size != mb * 2048u || st.mode != (i == 1 ? 0x82 : 0x83) ||
            st.private_5 < 2048 || st.private_5 > 131072u * 2048 - st.size) return -EINVAL;
        in->linux[i].start = st.private_5;
        in->linux[i].sectors = st.size;
    }
    ret = hddInstallPfsPartition(in, in->contents_mb ? in->contents_mb : 1024, "__contents");
    if (ret != (int)(in->contents_mb ? in->contents_mb : 1024)) return ret < 0 ? ret : -ENOSPC;
    /* The caller mounts __common on pfs2. */
    ret = hddInstallEnsureDirectory("pfs2:/Your Saves");
    if (ret >= 0) ret = fileXioSync("pfs2:", 0);
    return ret < 0 ? ret : fileXioDevctl("hdd0:", HDIOC_FLUSH, NULL, 0, NULL, 0);
}

typedef struct PendingPfsFile {
    struct PendingPfsFile *next;
    char path[];
} PendingPfsFile;

typedef struct {
    HddInstall *in;
    InstallExt2 *fs[HDD_INSTALL_LINUX_PARTITIONS];
    PendingPfsFile *pending;
    int input, output, route, entry_finished;
    int updating, checking;
    unsigned mounted, rebuild, full_volumes, touched;
    const HddFormatIo *patch_io;
    char archive_path[MAX_PATH];
    unsigned entries, required, archive, linux_required;
    uint64_t archive_done, archive_total;
    uint32_t input_offset, file_done, file_size;
    uint32_t blocks[HDD_INSTALL_LINUX_PARTITIONS + 3], inodes[HDD_INSTALL_LINUX_PARTITIONS + 3];
    char current[INSTALL_TAR_PATH];
    unsigned char loader_header[20];
} Payload;
static int routePath(const char *name, const char **relative)
{
    const char *slash = strchr(name, '/');
    unsigned n = slash ? (unsigned)(slash - name) : strlen(name);
    *relative = slash ? slash + 1 : name + n;
    if (!n) return -1;
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) if (strlen(linux_names[i]) == n && !memcmp(name, linux_names[i], n)) return i;
    for (unsigned i = 0; i < 3; i++) if (strlen(pfs_names[i]) == n && !memcmp(name, pfs_names[i], n)) return i + HDD_INSTALL_LINUX_PARTITIONS;
    return -2;
}
static int mkdirParents(const char *path)
{
    char buf[MAX_PATH];
    size_t n = strlen(path);
    if (n >= sizeof(buf)) return -ENAMETOOLONG;
    strcpy(buf, path);
    for (char *p = strchr(buf, ':'); p && *p; p++) if (*p == '/' && p[1]) {
        *p = 0;
        if (p > buf && p[-1] != ':') {
            int ret = hddInstallEnsureDirectory(buf);
            if (ret < 0) return ret;
        }
        *p = '/';
    }
    return 0;
}
static int stagePfsFile(Payload *p, const char *path)
{
    PendingPfsFile *file;
    for (file = p->pending; file; file = file->next) {
        /* A later entry with the same name replaces its staged copy. */
        if (!strcmp(file->path, path)) {
            p->output = hddInstallOutputOpen(path, 1);
            return p->output < 0 ? p->output : 0;
        }
    }
    file = malloc(sizeof(*file) + strlen(path) + 1);
    if (!file) return -ENOMEM;
    p->output = hddInstallOutputOpen(path, 1);
    if (p->output < 0) { free(file); return p->output; }
    strcpy(file->path, path);
    file->next = p->pending;
    p->pending = file;
    return 0;
}
static int mountTargets(Payload *p)
{
    unsigned count = p->updating || (p->in->flags & HDD_INSTALL_EXISTING) ? 2 : 3;
    for (unsigned i = 0; i < count; i++) {
        unsigned bit = 1u << pfs_slots[i];
        if (p->mounted & bit) continue;
        char mount[8], partition[32];
        snprintf(mount, sizeof(mount), "pfs%u:", pfs_slots[i]);
        snprintf(partition, sizeof(partition), "hdd0:%s", pfs_names[i]);
        int ret = fileXioMount(mount, partition, FIO_MT_RDWR);
        if (ret < 0) return ret;
        p->mounted |= bit;
    }
    return 0;
}

static int unmountTargets(Payload *p, int result)
{
    for (unsigned i = 3; i && !hddInstallRecoveryFault(); i--) {
        unsigned slot = pfs_slots[i - 1], bit = 1u << slot;
        if (!(p->mounted & bit)) continue;
        char mount[8];
        snprintf(mount, sizeof(mount), "pfs%u:", slot);
        int ret = fileXioUmount(mount);
        if (ret >= 0) p->mounted &= ~bit;
        else if (result >= 0) result = ret;
    }
    return result;
}

static int finishPfsFiles(Payload *p, int result)
{
    while (p->pending) {
        PendingPfsFile *file = p->pending;
        if (!hddInstallRecoveryFault() && (p->mounted & (1u << (file->path[3] - '0')))) {
            int ret = hddInstallOutputFinish(file->path, 1, result);
            if (result >= 0 && ret < 0) {
                snprintf(p->in->error, sizeof(p->in->error), "Could not publish %.130s (error %d).", file->path, ret);
                result = ret;
            }
        }
        p->pending = file->next;
        free(file);
    }
    return result;
}
static int checkRequiredEntry(Payload *p, const InstallTarEntry *entry, const char *relative)
{
    int regular = entry->type == '0' && entry->size;
    int symlink = entry->type == '2' && *entry->link;
    if (p->archive == HI_PS2LINUX) {
        if (!strcmp(entry->name, "sbin/init")) {
            if (!regular) goto invalid;
            p->linux_required |= 1;
        }
        if (!strcmp(entry->name, "bin/sh")) {
            if (!regular && !symlink) goto invalid;
            p->linux_required |= 2;
        }
        return 0;
    }
    for (unsigned i = 0; i < REQUIRED_PATHS; i++) {
        if (strcmp(entry->name, required_paths[i])) continue;
        if (!regular && !(i == 3 && symlink)) goto invalid;
        p->required |= 1u << i;
    }
    if (p->route == HDD_INSTALL_LINUX_PARTITIONS && !strncmp(relative, "osd100/", 7)) {
        for (unsigned i = 0; i < REQUIRED_OSD; i++) {
            if (strcmp(relative + 7, hddInstallOsdFiles[i])) continue;
            if (!regular) goto invalid;
            p->required |= 1u << (i + REQUIRED_PATHS);
        }
    }
    return 0;
invalid:
    snprintf(p->in->error, sizeof(p->in->error), "A required archive entry is invalid (%.60s %.130s).",
             hddInstallAssetName(p->archive), entry->name);
    return -EINVAL;
}
static int begin(void *context, const InstallTarEntry *entry)
{
    Payload *p = context;
    InstallTarEntry e = *entry;
    const char *relative, *link;
    int r, ret = hddInstallCancelPoint(), previous = p->route;
    if (ret < 0) return ret;
    p->entry_finished = 0;
    snprintf(p->current, sizeof(p->current), "%s", entry->name);
    if (p->archive == HI_PS2LINUX) { r = HDD_INSTALL_ROOT_INDEX; relative = entry->name; }
    else if (!(p->in->flags & HDD_INSTALL_PSBBN)) {
        /* Use just the patched bootloader from the system archive. Its
         * standalone path keeps it distinct from BB Navigator's entry point. */
        if (strcmp(entry->name, required_paths[0])) { p->route = -3; return 0; }
        if (entry->type != '0' || entry->size < 52 || entry->size > 1024 * 1024 || (p->required & 1))
            return -EINVAL;
        r = HDD_INSTALL_LINUX_PARTITIONS;
        relative = HDD_INSTALL_LINUX_LOADER + 1;
    } else r = routePath(entry->name, &relative);
    p->route = r;
    if ((p->in->flags & HDD_INSTALL_EXISTING) && r == HDD_INSTALL_LINUX_PARTITIONS + 2) {
        p->route = -3; return 0; /* Preserve the user's Contents PFS volume. */
    }
    if (p->updating && r >= 0) {
        int preserve = r == 5 || r == HDD_INSTALL_LINUX_PARTITIONS + 2;
        if (r == HDD_INSTALL_LINUX_PARTITIONS + 1)
            preserve = !strcmp(relative, "conf/system.ini") || !strncmp(relative, "etc/", 4) ||
                       !strncmp(relative, "osdmenu/", 8);
        if (r == HDD_INSTALL_LINUX_PARTITIONS)
            preserve = !strncmp(relative, "osdmenu/", 8) || !strncmp(relative, "launcher/", 9);
        /* A user-selected button mapping uses a matching kernel and textures. */
        if (p->in->update_enter && p->in->update_enter != (hddInstallCircleConfirms(p->in) ? 'O' : 'X')) {
            if (r == HDD_INSTALL_LINUX_PARTITIONS && !strcmp(relative, "p2lboot/vmlinux")) preserve = 1;
            if (r == 2 && (!strcmp(relative, "bn/data/tex/btn_r.tm2") ||
                           !strcmp(relative, "bn/data/tex/btn_d.tm2"))) {
                /* On a fresh volume, use the language pack's two icons in reverse order. */
                if (p->rebuild & (1u << r))
                    relative = !strcmp(relative, "bn/data/tex/btn_r.tm2") ? "bn/data/tex/btn_d.tm2" : "bn/data/tex/btn_r.tm2";
                else preserve = 1;
            }
        }
        if (preserve) { p->route = -3; return 0; }
    }
    if (r == -1) return entry->type == '5' ? 0 : -EINVAL;
    if (r < 0 || r == 1 || r == 7 || (r < HDD_INSTALL_LINUX_PARTITIONS && !hddInstallPartitionMb(p->in, r))) return -EINVAL;
    if (p->archive != HI_PS2LINUX && (r == 8 || r == 9)) return -EINVAL;
    if (!p->checking && r != previous) {
        const char *destination = r < HDD_INSTALL_LINUX_PARTITIONS ? linux_names[r] : pfs_names[r - HDD_INSTALL_LINUX_PARTITIONS];
        hddInstallLog("Archive destination: %s (%s)", destination, r < HDD_INSTALL_LINUX_PARTITIONS ? "ext2/raw HDD" : "PFS");
        hddInstallLogFlush(p->in);
    }
    p->entries++;
    if (entry->type == '1') {
        if (p->archive == HI_PS2LINUX) link = entry->link;
        else if (routePath(entry->link, &link) != r) return -EINVAL;
        if (!*link) return -EINVAL;
        memmove(e.link, link, strlen(link) + 1);
    }
    if (r >= HDD_INSTALL_LINUX_PARTITIONS && ((entry->type != '0' && entry->type != '5') || strchr(relative, ':') || strchr(relative, '\\'))) return -EINVAL;
    ret = checkRequiredEntry(p, entry, relative);
    if (ret < 0) return ret;
    {
        /* These are installed separately from the commit-pinned repository,
         * and configs are generated from this install's actual paths. */
        if (entry->type != '5' && (r == HDD_INSTALL_LINUX_PARTITIONS || r == HDD_INSTALL_LINUX_PARTITIONS + 1) && !strncmp(relative, "osdmenu/", 8)) return -EINVAL;
        /* Conservative accounting: count language replacements a second time,
         * and charge one inode plus two indirect blocks for every entry. */
        p->inodes[r]++;
        p->blocks[r] += (entry->size + 4095) / 4096 + (entry->type == '5') + 2;
        if (r < HDD_INSTALL_LINUX_PARTITIONS && (!p->updating || (p->rebuild & (1u << r))) &&
            (p->inodes[r] > (hddInstallPartitionMb(p->in, r) / 128) * 8192 - 10 ||
            p->blocks[r] > (hddInstallPartitionMb(p->in, r) - 4) * 256 - (hddInstallPartitionMb(p->in, r) / 128) * 260)) return -ENOSPC;
        if (r >= HDD_INSTALL_LINUX_PARTITIONS && p->blocks[r] > 32u * 256) return -EFBIG;
    }
    if (p->checking) {
        if (r < HDD_INSTALL_LINUX_PARTITIONS) {
            unsigned volume = 1u << r;
            p->touched |= volume;
            if (entry->type == '0' && entry->size &&
                ((p->archive == HI_SYSTEM && (volume & SYSTEM_REBUILD)) ||
                 (p->archive == HI_CHANNELS && (volume & CHANNEL_REBUILD))))
                p->full_volumes |= volume;
        }
        return 0;
    }
    p->file_done = 0; p->file_size = entry->size;
    hddInstallProgress(p->current, 0, p->file_size);
    if (r < HDD_INSTALL_LINUX_PARTITIONS) {
        memmove(e.name, relative, strlen(relative) + 1);
        if (p->updating && !p->fs[r]) {
            uint32_t start = p->in->linux[r].start, sectors = p->in->linux[r].sectors;
            if (!p->patch_io || sectors <= 8192) return -EINVAL;
            ret = installExt2Open(&p->fs[r], p->patch_io, start + 8192, sectors - 8192, (uint32_t)time(NULL));
            if (ret < 0) return ret;
        }
        return installExt2Begin(p->fs[r], &e);
    }
    if (!*relative) return entry->type == '5' ? 0 : -EINVAL;
    if (snprintf(e.name, sizeof(e.name), "pfs%u:/%s", pfs_slots[r - HDD_INSTALL_LINUX_PARTITIONS], relative) >= (int)sizeof(e.name)) return -ENAMETOOLONG;
    /* A staged file already occupies its destination in this archive. */
    for (PendingPfsFile *file = p->pending; file; file = file->next) {
        size_t length = strlen(file->path);
        if (!strncmp(e.name, file->path, length) &&
            (e.name[length] == '/' || (!e.name[length] && entry->type == '5'))) return -ENOTDIR;
    }
    ret = mkdirParents(e.name); if (ret < 0) return ret;
    if (entry->type == '5') return hddInstallEnsureDirectory(e.name);
    return stagePfsFile(p, e.name);
}
static int data(void *context, const void *bytes, unsigned size)
{
    Payload *p = context;
    if (p->checking) return 0;
    unsigned done = 0;
    int check = hddInstallCancelPoint();
    if (check < 0) return check;
    if (p->route == -3) return 0;
    if (p->route >= 0 && p->route < HDD_INSTALL_LINUX_PARTITIONS) {
        int ret = installExt2Data(p->fs[p->route], bytes, size);
        if (ret >= 0) {
            p->file_done += size;
            hddInstallProgress(p->current, p->file_done, p->file_size);
        }
        return ret;
    }
    if (p->output < 0) return -EINVAL;
    if (!(p->in->flags & HDD_INSTALL_PSBBN) && p->archive == HI_SYSTEM &&
        p->file_done < sizeof(p->loader_header)) {
        unsigned count = sizeof(p->loader_header) - p->file_done;
        if (count > size) count = size;
        memcpy(p->loader_header + p->file_done, bytes, count);
    }
    while (done < size) {
        int n = genWrite(p->output, (void *)((const unsigned char *)bytes + done), size - done);
        if (n <= 0 || (unsigned)n > size - done) return n < 0 ? n : -EIO;
        done += n;
        p->file_done += n;
        hddInstallProgress(p->current, p->file_done, p->file_size);
    }
    return 0;
}
static int end(void *context)
{
    Payload *p = context;
    int ret = hddInstallCancelPoint();
    if (ret < 0) return ret;
    if (p->checking) {
        p->entry_finished = 1;
        return 0;
    }
    if (p->route >= 0 && p->route < HDD_INSTALL_LINUX_PARTITIONS)
        ret = installExt2End(p->fs[p->route]);
    else if (p->output >= 0) {
        if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
        ret = genClose(p->output); p->output = -1;
    }
    if (ret >= 0 && !(p->in->flags & HDD_INSTALL_PSBBN) && p->archive == HI_SYSTEM &&
        p->route == HDD_INSTALL_LINUX_PARTITIONS &&
        (p->file_done < sizeof(p->loader_header) || memcmp(p->loader_header, "\x7f" "ELF\x01\x01", 6) ||
         p->loader_header[18] != 8 || p->loader_header[19]))
        ret = -EINVAL;
    p->entry_finished = ret >= 0;
    return ret;
}
static int readArchive(void *context, uint32_t offset, void *bytes, unsigned size)
{
    Payload *p = context;
    unsigned done = 0;
    if (p->input_offset != offset) {
        int64_t position = genLseek(p->input, offset, SEEK_SET);
        if (position < 0) return position;
        if (position != offset) return -EIO;
        p->input_offset = offset;
    }
    while (done < size) {
        int n = genRead(p->input, (unsigned char *)bytes + done, size - done);
        if (n <= 0 || (unsigned)n > size - done) return n < 0 ? n : -EIO;
        done += n;
        p->input_offset += n;
    }
    if (p->archive_total) {
        uint64_t completed = p->archive_done + offset + size;
        unsigned start = p->rebuild && !p->checking ? 300 : 100;
        unsigned finish = p->checking ? 300 : 900;
        hddInstallOverall(start + (finish - start) * completed / p->archive_total, 1000);
    }
    return 0;
}
static int archives(Payload *p)
{
    InstallArchiveIo io = {p, readArchive, NULL};
    InstallTarSink sink = {p, begin, data, end};
    int ret = 0;
    unsigned assets[4] = {HI_SYSTEM, HI_LANGUAGE}, count = p->in->flags & HDD_INSTALL_PSBBN ? 2 : 1;
    if (hddInstallSelectedAsset(p->in, HI_CHANNELS)) assets[count++] = HI_CHANNELS;
    if (p->in->flags & HDD_INSTALL_PS2LINUX) assets[count++] = HI_PS2LINUX;
    if (p->updating) {
        count = 0;
        for (unsigned i = HI_SYSTEM; i <= HI_LANGUAGE; i++)
            if (p->in->update_assets & (1u << i)) assets[count++] = i;
        if (p->in->update_assets & (1u << HI_CHANNELS)) assets[count++] = HI_CHANNELS;
    }
    p->archive_done = p->archive_total = 0;
    for (unsigned a = 0; a < count; a++) p->archive_total += p->in->sizes[assets[a]];
    for (unsigned a = 0; a < count; a++) {
        unsigned i = assets[a];
        const char *name = hddInstallAssetName(i);
        if (snprintf(p->archive_path, sizeof(p->archive_path), "%s/%s", p->in->stage, name) >= (int)sizeof(p->archive_path))
            return -ENAMETOOLONG;
        p->archive = i; p->route = -1; p->current[0] = 0; p->entry_finished = 0;
        p->input_offset = 0;
        p->input = genOpen(p->archive_path, FIO_O_RDONLY);
        if (p->input < 0) {
            snprintf(p->in->error, sizeof(p->in->error), "Could not open %s (error %d).", name, p->input);
            return p->input;
        }
        hddInstallStatus(p->checking ? "Validating PSBBN archives" :
                         p->in->flags & HDD_INSTALL_PSBBN ? "Installing PSBBN archives" :
                         "Installing standalone PS2 Linux", a, count);
        hddInstallLog("%s %s (%u compressed bytes)", p->checking ? "CHECK" : "EXTRACT", p->archive_path, (unsigned)p->in->sizes[i]);
        hddInstallLogFlush(p->in);
        if (p->checking) {
            iox_stat_t st;
            ret = genGetStat(p->archive_path, &st);
            if (ret >= 0 && (!FIO_S_ISREG(st.mode) || st.size != p->in->sizes[i] || st.hisize)) ret = -EINVAL;
        }
        if (ret >= 0) ret = installTarGzip(&io, p->in->sizes[i], &sink);
        if (ret < 0 && ret != -ECANCELED && !*p->in->error) {
            if (!*p->current)
                snprintf(p->in->error, sizeof(p->in->error), "Could not start extracting %s (error %d).", name, ret);
            else if (p->entry_finished)
                snprintf(p->in->error, sizeof(p->in->error),
                         "Reading or validating %s failed (error %d) after extracting %.130s.", name, ret, p->current);
            else
                snprintf(p->in->error, sizeof(p->in->error),
                         "Extraction of %s failed (error %d) while processing %.130s.", name, ret, p->current);
        }
        hddInstallLog("ARCHIVE completed rc=%d entries=%u last=%s", ret, p->entries, p->current);
        hddInstallLogFlush(p->in);
        if (p->input >= 0) {
            int closed = hddInstallRecoveryFault() ? HDD_INSTALL_ATA_TIMEOUT : genClose(p->input);
            p->input = -1;
            if (ret >= 0) ret = closed;
        }
        if (p->output >= 0) {
            int closed = hddInstallRecoveryFault() ? HDD_INSTALL_ATA_TIMEOUT : genClose(p->output);
            p->output = -1;
            if (ret >= 0) ret = closed;
        }
        /* The gzip trailer can reject an archive after all entries have closed. */
        if (!p->updating) ret = finishPfsFiles(p, ret);
        if (ret < 0) {
            if (ret != -ECANCELED && !*p->in->error)
                snprintf(p->in->error, sizeof(p->in->error), "Could not close %s (error %d).", name, ret);
            break;
        }
        p->archive_done += p->in->sizes[i];
    }
    return ret;
}
static int verifyRequired(const Payload *p)
{
    char osd_path[64];
    const char *missing = NULL;
    unsigned required = p->in->flags & HDD_INSTALL_PSBBN ? REQUIRED_PATHS + REQUIRED_OSD : 1;
    for (unsigned i = 0; i < required; i++) {
        if ((p->required & (1u << i)) ||
            (i == 1 && p->updating && p->in->update_enter &&
             p->in->update_enter != (hddInstallCircleConfirms(p->in) ? 'O' : 'X'))) continue;
        if (i < REQUIRED_PATHS) missing = required_paths[i];
        else {
            snprintf(osd_path, sizeof(osd_path), "__system/osd100/%s", hddInstallOsdFiles[i - REQUIRED_PATHS]);
            missing = osd_path;
        }
        break;
    }
    if (!missing && (p->in->flags & HDD_INSTALL_PS2LINUX) && p->linux_required != 3)
        missing = (p->linux_required & 1) ? "PS2Linux.tar.gz bin/sh" : "PS2Linux.tar.gz sbin/init";
    if (!missing) return 0;
    snprintf(p->in->error, sizeof(p->in->error), "A required archive entry is missing or invalid (%s).", missing);
    return -EINVAL;
}
int hddInstallPsbbnPayload(void *context, const HddFormatIo *io)
{
    HddInstall *in = context;
    Payload *p;
    int ret;
    unsigned char header[1024] __attribute__((aligned(64)));
    if (!in || !(in->flags & HDD_INSTALL_PAYLOAD) || (!in->jail && !(in->flags & HDD_INSTALL_EXISTING))) return -EINVAL;
    int psbbn = !!(in->flags & HDD_INSTALL_PSBBN);
    const char *step = psbbn ? "Preparing PSBBN filesystems" : "Preparing PS2 Linux filesystems";
    p = calloc(1, sizeof(*p)); if (!p) return -ENOMEM;
    in->error[0] = 0;
    p->in = in; p->input = p->output = -1;
    unsigned filesystems = psbbn ? (in->flags & HDD_INSTALL_PS2LINUX ? 10 : 8) : 3;
    unsigned prepared = 0;
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
        if (!hddInstallUsesLinuxPartition(in->flags, i)) continue;
        uint32_t sum = 0, start = in->linux[i].start, sectors = in->linux[i].sectors;
        ret = hddInstallCancelPoint();
        if (ret < 0) goto done;
        /* Revalidate each exact extent through raw I/O before writing it. */
        uint32_t limit = in->flags & HDD_INSTALL_EXISTING ? in->apa_sectors : 131072u * 2048;
        if (sectors <= 8192 || sectors != hddInstallPartitionMb(in, i) * 2048u ||
            start < 2048 || sectors > limit || start > limit - sectors) { ret = -EINVAL; goto done; }
        ret = io->read(io->context, start, 2, header); if (ret < 0) goto done;
        for (unsigned w = 1; w < 256; w++) sum += le32(header + 4 * w);
        hddInstallLog("APA header %s: checksum=0x%08x calculated=0x%08x start=%u length=%u type/flags=0x%x subs=%u",
                      linux_names[i], (unsigned)le32(header), (unsigned)sum, (unsigned)le32(header + 64),
                      (unsigned)le32(header + 68), (unsigned)le32(header + 72), (unsigned)le32(header + 76));
        if (sum != le32(header) || le32(header + 4) != 0x00415041 ||
            memcmp(header + 16, linux_names[i], strlen(linux_names[i]) + 1) ||
            le32(header + 64) != start || le32(header + 68) != sectors ||
            le32(header + 72) != (i == HDD_INSTALL_SWAP_INDEX ? 0x82u : 0x83u) || le32(header + 76)) { ret = -EINVAL; goto done; }
        hddInstallStatus(step, prepared++, filesystems);
        if ((i == HDD_INSTALL_MUSIC_INDEX && (in->flags & HDD_INSTALL_KEEP_MUSIC)) ||
            (i == HDD_INSTALL_HOME_INDEX && (in->flags & HDD_INSTALL_KEEP_HOME))) {
            hddInstallLog("Keeping filesystem in %s", linux_names[i]);
            continue;
        }
        hddInstallLog("MKFS %s: data LBA=%u sectors=%u", linux_names[i], (unsigned)(start + 8192), (unsigned)(sectors - 8192));
        hddInstallLogFlush(in);
        if (i == HDD_INSTALL_SWAP_INDEX) ret = installPsbbnSwap(io, start + 8192, sectors - 8192);
        else if (i == HDD_INSTALL_MUSIC_INDEX) ret = installPsbbnMusic(io, start + 8192, sectors - 8192, (uint32_t)time(NULL));
        else ret = installExt2Create(&p->fs[i], io, start + 8192, sectors - 8192, (uint32_t)time(NULL));
        hddInstallLog("MKFS %s rc=%d", linux_names[i], ret);
        if (ret < 0) goto done;
    }
    step = "Mounting archive destinations";
    ret = mountTargets(p); if (ret < 0) goto done;
    step = psbbn ? "Extracting PSBBN archives" : "Extracting PS2 Linux archives";
    ret = archives(p); if (ret < 0) goto done;
    ret = hddInstallCancelPoint(); if (ret < 0) goto done;
    /* Every archive is decompressed exactly once. Its CRC, routes, bounds
     * and required boot files must pass before marking clean or enabling boot. */
    ret = verifyRequired(p); if (ret < 0) goto done;
    if (psbbn) {
        step = "Writing the PSBBN game shortcut";
        InstallTarEntry entry = {0}; char shortcut[1024];
        ret = hddInstallGameShortcut(in, shortcut, sizeof(shortcut));
        if (ret < 0) goto done;
        strcpy(entry.name, "bn/sysconf/shortcut_0"); entry.type = '0';
        entry.size = ret; entry.mode = 0644; entry.mtime = (uint32_t)time(NULL);
        ret = installExt2Begin(p->fs[5], &entry);
        if (ret >= 0) ret = installExt2Data(p->fs[5], shortcut, entry.size);
        if (ret >= 0) ret = installExt2End(p->fs[5]);
        if (ret < 0) goto done;
        /* Tar overlays never supply our generated component-specific settings. */
        step = "Installing launchers and boot configuration";
        ret = hddInstallWriteConfigs(in); if (ret < 0) goto done;
    }
    step = "Finalizing archive filesystems";
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) if (p->fs[i]) {
        ret = hddInstallCancelPoint();
        if (ret >= 0) ret = installExt2Finish(p->fs[i]);
        if (ret < 0) goto done;
    }
    ret = io->flush(io->context);
done:
    if (ret >= 0) step = "Unmounting archive destinations";
    ret = unmountTargets(p, ret);
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) installExt2Free(p->fs[i]);
    if (ret >= 0) {
        step = "Saving the filesystem installation checkpoint";
        in->populated = 1; ret = hddInstallResumeSave(in);
    }
    if (ret < 0 && ret != -ECANCELED) {
        if (!*in->error) snprintf(in->error, sizeof(in->error), "%s failed (error %d).", step, ret);
        hddInstallLog("ERROR: %s", in->error);
    }
    hddInstallLog("Filesystem population finished rc=%d entries=%u last=%s", ret, p->entries, p->current);
    hddInstallLogFlush(in);
    free(p); return ret;
}

/* Validate every extent the update can touch, including on recovery. */
static int updateExtents(HddInstall *in, const HddFormatIo *io)
{
    static const unsigned volumes[] = {0, 2, 3, 4, 6};
    for (unsigned i = 0; i < sizeof(volumes) / sizeof(volumes[0]); i++) {
        unsigned volume = volumes[i];
        unsigned char header[1024];
        char path[32];
        iox_stat_t st;
        snprintf(path, sizeof(path), "hdd0:%s", linux_names[volume]);
        int ret = fileXioGetStat(path, &st);
        if (ret < 0) return ret;
        uint32_t start = st.private_5, sectors = st.size;
        if (st.mode != 0x83 || st.private_0 || st.attr || start < 262144 || start % 8 ||
            sectors != hddInstallPartitionMb(in, volume) * 2048u || sectors > in->apa_sectors ||
            start > in->apa_sectors - sectors) return -EINVAL;
        ret = io->read(io->context, start, 2, header);
        if (ret < 0) return ret;
        uint32_t sum = 0;
        for (unsigned w = 1; w < 256; w++) sum += le32(header + 4 * w);
        if (sum != le32(header) || le32(header + 4) != 0x00415041 ||
            memcmp(header + 16, linux_names[volume], strlen(linux_names[volume]) + 1) || le32(header + 64) != start ||
            le32(header + 68) != sectors || le32(header + 72) != 0x83 || le32(header + 76)) return -EINVAL;
        for (unsigned j = 0; j < i; j++) {
            unsigned other = volumes[j];
            if (start < in->linux[other].start + in->linux[other].sectors &&
                in->linux[other].start < start + sectors) return -EINVAL;
        }
        in->linux[volume].start = start;
        in->linux[volume].sectors = sectors;
    }
    return 0;
}

int hddInstallPsbbnUpdatePayload(void *context, const HddFormatIo *io)
{
    HddInstall *in = context;
    HddInstallOverlay *overlay = NULL;
    HddFormatIo staged;
    int ret = updateExtents(in, io);
    if (ret < 0) {
        snprintf(in->error, sizeof(in->error), "Could not validate the existing PSBBN partitions (error %d).", ret);
        return ret;
    }
    ret = hddInstallOverlayReplay(in, io);
    if (ret < 0 || !(in->update_assets & HDD_INSTALL_UPDATE_ARCHIVES)) return ret;
    if ((in->update_assets & (1u << HI_SYSTEM)) && !(in->update_assets & (1u << HI_LANGUAGE))) return -EINVAL;
    Payload *p = calloc(1, sizeof(*p));
    if (!p) return -ENOMEM;
    p->in = in;
    p->updating = 1;
    p->input = p->output = -1;
    if (in->update_assets & (1u << HI_SYSTEM)) p->rebuild |= SYSTEM_REBUILD;
    if (in->update_assets & (1u << HI_CHANNELS)) p->rebuild |= CHANNEL_REBUILD;

    unsigned rebuild = p->rebuild, patch = 1;
    if (rebuild) {
        p->checking = 1;
        ret = archives(p);
        if (ret >= 0 && (in->update_assets & (1u << HI_SYSTEM))) ret = verifyRequired(p);
        if (ret >= 0 && (p->full_volumes & rebuild) != rebuild) {
            snprintf(in->error, sizeof(in->error), "The archives lack a complete PSBBN filesystem payload.");
            ret = -EINVAL;
        }
        patch = p->touched & ~rebuild;
        memset(p, 0, sizeof(*p));
        p->in = in;
        p->updating = 1;
        p->input = p->output = -1;
        p->rebuild = rebuild;
    }
    if (ret >= 0) ret = mountTargets(p);
    if (ret >= 0 && patch) {
        ret = hddInstallOverlayOpen(&overlay, in, io, &staged);
        if (ret >= 0) p->patch_io = &staged;
    }
    if (ret >= 0 && rebuild) ret = hddInstallUpdateSaveRebuild(in);
    if (ret >= 0 && rebuild) ret = io->flush(io->context);
    for (unsigned i = 0; ret >= 0 && i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
        if (!(rebuild & (1u << i))) continue;
        hddInstallStatus("Rebuilding PSBBN filesystems", 0, 0);
        hddInstallLog("Rebuilding ext2 in %s at its existing APA location", linux_names[i]);
        hddInstallLogFlush(in);
        ret = installExt2Create(&p->fs[i], io, in->linux[i].start + 8192,
                                in->linux[i].sectors - 8192, (uint32_t)time(NULL));
    }
    if (ret >= 0) ret = archives(p);
    if (ret >= 0 && (in->update_assets & (1u << HI_SYSTEM))) ret = verifyRequired(p);
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
        if (ret >= 0 && p->fs[i]) ret = installExt2Finish(p->fs[i]);
        installExt2Free(p->fs[i]);
    }
    ret = finishPfsFiles(p, ret);
    int closed = unmountTargets(p, ret);
    if (ret >= 0) ret = closed;
    if (ret >= 0 && overlay) ret = hddInstallOverlaySeal(overlay);
    hddInstallOverlayFree(overlay);
    free(p);
    if (ret >= 0 && patch) ret = hddInstallOverlayReplay(in, io);
    if (ret < 0 && !in->error[0])
        snprintf(in->error, sizeof(in->error), "Could not apply the PSBBN archives to the existing filesystems (error %d).", ret);
    return ret;
}
