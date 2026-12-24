//--------------------------------------------------------------
//File name:   dash_hdd.c
//Dashboard HDD Manager for Tools, Files and launch keys.
//
//* The partition list is read by the background worker; PFS usage is
//  probed while browsing. HDL titles load only when the user explicitly
//  requests a game rename.
//* Create / remove / rename / rename game / format / header injection
//  run on the worker behind an overlay that cannot be backed out of
//  (they must not be interrupted halfway).
//* IOP modules (HDD stack, HDL info, header source devices) are only
//  loaded on the UI thread.
//--------------------------------------------------------------
#include "dash_internal.h"
#include "cdvd_rip.h"
#include "filer_size_cache.h"
#include "filer_shared.h"
#include "dash_sound.h"
#include "hdd_header_injector.h"
#include "hdd_filesystem.h"
#include "hdd_backup.h"
#include "hdd_partition_dates.h"
#include "hdd_system_passwords.h"
#include "hdd_app.h"
#include "hdd_format.h"
#include "hdd_format_psx.h"
#include "hdd_partition_size.h"
#include "hdd_install.h"
#include "hdd_install_recovery.h"
#include "hdd_install_resume.h"
#include <time.h>
#include "gui_sort.h"
#include "hdl_rpc.h"
#include "init.h"

#define SECTORS_PER_MB 2048
#define HDD_MB 1048576
#define MAX_PART_MB (128 * 1024) /* 128 GB, as the classic manager */

enum {
	HP_PFS = 0, /* PFS partition: normal file access */
	HP_HDL,     /* HDL game partition */
	HP_SYSTEM,  /* __mbr: protected from partition edits */
	HP_OTHER    /* anything else: not accessible */
};

typedef struct
{
	char name[MAX_PART_NAME + 1];
	u32 raw_mb;
	u32 main_sector;
	u32 date_sector;
	HddPartitionDate created;
	int nsub;      /* extra segments (stat.private_0) */
	int type;
	int pfs_state; /* 0 unknown/retry, 1 loaded, 2 loading, -1 failed */
	int pfs_error;
	u64 pfs_retry_after;
	u32 pfs_total, pfs_free;
	int hdl_state; /* 0 unknown, 1 loaded, -1 failed */
	GameInfo game;
} HddPart;

static struct
{
	int status;
	int present, formatted;
	unsigned filesystem;
	int filesystem_error;
	u32 size_mb, apa_mb, used_mb, free_mb;
	int scanned, scanning, overflow, scan_error;
	int resume_checked, resume_available;
	HddPart *parts;
	int n;
	int changed; /* partitions were modified: file browser caches refresh */
} hm;

//--------------------------------------------------------------
// Background jobs
//--------------------------------------------------------------
enum {
	HOP_SCAN = 0,
	HOP_PFS,
	HOP_CREATE,
	HOP_REMOVE,
	HOP_RENAME,
	HOP_RENAME_GAME,
	HOP_FORMAT,
	HOP_INJECT,
	HOP_LIST_HEADERS,
	HOP_UNMOUNT,
	HOP_DOWNLOAD_INSTALLER,
	HOP_INSTALL_SOFTWARE,
	HOP_RESUME_LOOKUP,
	HOP_RESUME_AVAILABLE,
	HOP_SYSTEM_APPS,
	HOP_ENABLE_BOOT_FLAG,
	HOP_READ_BOOT_FLAG,
	HOP_PARTITION_DATES,
	HOP_SYSTEM_PASSWORDS,
	HOP_UPDATE_READ,
	HOP_UPDATE_DOWNLOAD,
	HOP_UPDATE_APPLY,
	HOP_INSPECT_INSTALL,
	HOP_BACKUP
};

typedef struct
{
	int op;
	char a[MAX_PART_NAME + 8];
	char b[80];
	int size;
	int nsub;
	int ret;
	/* scan */
	HddPart *parts;
	int n, overflow, status, present, formatted;
	unsigned filesystem;
	int filesystem_error;
	u32 size_mb, apa_mb, used_mb;
	HddFormatPlan format_plan;
	HddInstall *installer;
	int format_started;
	unsigned resume_sequence;
	/* pfs */
	u32 pfs_total, pfs_free;
	/* inject */
	char source_dir[MAX_PATH];
	int pfs_copied, pfs_error;
	/* header list */
	HddHeaderSourcePartition *sources;
	int nsources, invalid;
	HddSystemPasswords passwords;
	HddBackupJob backup;
	HddPartitionDateUpdate *date_updates;
	int dates_written;
	int abandoned;
} HddJob;

/* Match File Browser: retain up to MOUNT_LIMIT partitions and reuse the
 * first eligible slot, protecting the latest mount and VMC mounts. Scans
 * make room for their APA handle only when needed. Cached usage survives
 * eviction, so revisiting needs no remount. */

static int pfsMakeRoom(int limit)
{
	unsigned tried = 0;
	int i, count, first;

	for (;;) {
		count = 0;
		first = -1;
		for (i = 0; i < MOUNT_LIMIT; i++) {
			if (mountedParty[i][0] == 0)
				continue;
			count++;
			if (i == latestMount || Party_vmcIndex[i] >= 0 || (tried & (1u << i)))
				continue;
			if (first < 0)
				first = i;
		}
		if (count <= limit)
			return 0;
		if (first < 0)
			return -EBUSY;
		tried |= 1u << first;
		unmountParty(first);
		/* A failed unmount retains its bookkeeping; try another eligible mount. */
	}
}

static int pfsMountForInfo(const char *dev)
{
	int i, ret;
	char pfs[16];

	for (i = 0; i < MOUNT_LIMIT; i++) {
		if (!strcmp(mountedParty[i], dev)) {
			latestMount = i;
			return i;
		}
	}
	ret = pfsMakeRoom(MOUNT_LIMIT - 1);
	if (ret < 0)
		return ret;
	for (i = 0; i < MOUNT_LIMIT; i++) {
		if (mountedParty[i][0] == 0)
			break;
	}
	if (i == MOUNT_LIMIT)
		return -EBUSY;
	snprintf(pfs, sizeof(pfs), "pfs%d:", i);
	/* Keep File Browser bookkeeping and access mode, but do not clear other
	 * mounts when the target itself is invalid or cannot be mounted. */
	ret = fileXioMount(pfs, dev, FIO_MT_RDWR);
	if (ret < 0)
		return ret;
	dashStrCopy(mountedParty[i], dev, sizeof(mountedParty[i]));
	latestMount = i;
	return i;
}

static int hddReadFormatSector(void *context, uint32_t lba, void *sector)
{
	hddAtaTransfer_t transfer __attribute__((aligned(64)));

	memset(&transfer, 0, sizeof(transfer));
	transfer.lba = lba;
	transfer.size = 1;
	return fileXioDevctl((const char *)context, HDIOC_READSECTOR, &transfer,
	                     sizeof(transfer), sector, 512);
}

static void scanRun(HddJob *j)
{
	iox_dirent_t de;
	int fd, i, read;

	j->status = fileXioDevctl("hdd0:", HDIOC_STATUS, NULL, 0, NULL, 0);
	j->present = (hddCheckPresent() >= 0);
	if (!j->present)
		return;
	j->formatted = (hddCheckFormatted() >= 0);
	if (j->formatted)
		j->filesystem = HDD_FS_APA;
	if (j->status == 0 || j->status == 1) {
		int sectors = fileXioDevctl("hdd0:", HDIOC_TOTALSECTOR, NULL, 0, NULL, 0);
		/* The capacity is an unsigned sector count carried in a signed RPC
		 * result. Preserve capacities above 1 TiB without treating errno as size. */
		if (sectors > 0 || sectors < -4095) {
			unsigned additional = HDD_FS_UNKNOWN;

			j->size_mb = (u32)sectors / SECTORS_PER_MB;
			if (j->formatted) {
				uint32_t limit = 0;
				if (hddApaLimit(hddReadFormatSector, "hdd0:", (u32)sectors, &limit) == 0)
					j->apa_mb = limit / SECTORS_PER_MB;
			}
			/* APA-Jail can contain both APA and FAT/exFAT metadata. Check
			 * independently and retain the driver-confirmed APA result. */
			j->filesystem_error = hddProbeFilesystem(hddReadFormatSector, "hdd0:", (u32)sectors, &additional);
			if (j->filesystem_error == 0)
				j->filesystem |= additional;
		} else
			j->filesystem_error = sectors < 0 ? sectors : -EIO;
	}
	if (!j->formatted)
		return;
	j->parts = (HddPart *)malloc(sizeof(HddPart) * MAX_PARTITIONS);
	if (j->parts == NULL) {
		j->ret = -ENOMEM;
		return;
	}
	j->ret = pfsMakeRoom(MOUNT_LIMIT - 1);
	if (j->ret < 0)
		return;
	fd = fileXioDopen("hdd0:");
	if (fd < 0) {
		j->ret = fd;
		return;
	}
	while ((read = fileXioDread(fd, &de)) > 0) {
		u32 mb = de.stat.size / SECTORS_PER_MB;

		if (de.stat.mode == APA_TYPE_FREE)
			continue;
		j->used_mb += mb;
		for (i = 0; i < j->n; i++)
			if (!strcmp(de.name, j->parts[i].name))
				break;
		if (i >= MAX_PARTITIONS) {
			j->overflow = 1;
			break;
		}
		HddPart *part = &j->parts[i];
		if (i == j->n)
			memset(part, 0, sizeof(*part));
		if (!(de.stat.attr & APA_FLAG_SUB)) {
			/* Refuse ambiguous duplicate main IDs during password repair. */
			part->main_sector = part->main_sector ? UINT32_MAX : de.stat.private_5;
		}
		if (!(de.stat.attr & APA_FLAG_SUB) && de.stat.mode != APA_TYPE_MBR &&
		    !strncmp(de.name, "PP.", 3)) {
			part->date_sector = de.stat.private_5;
			memcpy(&part->created, de.stat.ctime, sizeof(part->created));
		}
		part->raw_mb += mb;
		if (i < j->n)
			continue;
		snprintf(part->name, sizeof(part->name), "%.32s", de.name);
		part->nsub = de.stat.private_0;
		if (de.stat.mode == APA_TYPE_MBR)
			part->type = HP_SYSTEM;
		else if (de.stat.mode == 0x1337)
			part->type = HP_HDL;
		else if (de.stat.mode == APA_TYPE_PFS)
			part->type = HP_PFS;
		else
			part->type = HP_OTHER;
		j->n++;
		if ((j->n & 31) == 0) {
			char s[48];
			snprintf(s, sizeof(s), "%d partitions", j->n);
			dashWorkerStatus(s, 0, 0);
		}
	}
	fileXioDclose(fd);
	if (read < 0)
		j->ret = read;
}

static void pfsRun(HddJob *j)
{
	char dev[48], pfs[16];
	int idx, zfree, zsize;

	snprintf(dev, sizeof(dev), "hdd0:%s", j->a);
	idx = pfsMountForInfo(dev);
	if (idx < 0) {
		j->ret = idx;
		return;
	}
	snprintf(pfs, sizeof(pfs), "pfs%d:", idx);
	zfree = fileXioDevctl(pfs, PDIOC_ZONEFREE, NULL, 0, NULL, 0);
	zsize = fileXioDevctl(pfs, PDIOC_ZONESZ, NULL, 0, NULL, 0);
	if (zfree < 0 || zsize <= 0) {
		j->ret = zfree < 0 ? zfree : (zsize < 0 ? zsize : -EIO);
		return;
	}
	j->pfs_free = (u32)((u64)(u32)zfree * (u32)zsize / HDD_MB);
	/* Total APA size already includes every segment from the scan. Opening
	 * the raw partition again would fail if PFS already has it mounted. */
	j->ret = 0;
}

enum { HDD_MENU_HOSDMENU = 1, HDD_MENU_PSBBN_DP = 2, HDD_MENU_PSBBN_REBUILD = 4 };

static int systemAppExists(int slot, const char *relative_path)
{
    iox_stat_t stat;
    char path[64];

    snprintf(path, sizeof(path), "pfs%d:/%s", slot, relative_path);
    return fileXioGetStat(path, &stat) >= 0 && FIO_S_ISREG(stat.mode);
}

/* Use the shared retained mount for both executables. */
static void systemAppsRun(HddJob *j)
{
    int slot = pfsMountForInfo("hdd0:__system");

    j->ret = 0;
#if defined(ETH) && defined(WLE_NATIVE_HTTPS) && defined(EXFAT)
    iox_stat_t rebuild;
    if ((hm.filesystem & (HDD_FS_APA | HDD_FS_EXFAT)) == (HDD_FS_APA | HDD_FS_EXFAT) &&
        genGetStat(HDD_INSTALL_UPDATE_REBUILD, &rebuild) >= 0 && FIO_S_ISREG(rebuild.mode))
        j->ret |= HDD_MENU_PSBBN_REBUILD;
#endif
    if (slot < 0) return;
    if (systemAppExists(slot, "osdmenu/hosdmenu.elf")) j->ret |= HDD_MENU_HOSDMENU;
    if (systemAppExists(slot, "p2lboot/osdboot.elf")) j->ret |= HDD_MENU_PSBBN_DP;
}

static void releaseMounts(void)
{
	unmountAll();
	unmountParty(0);
	unmountParty(1);
}

/* A rename or password update needs only the target volume closed.
 * Keep other mounts and refuse a partition pinned by a VMC. */
static int unmountForRename(const char *partition)
{
	for (int i = 0; i < MOUNT_LIMIT; i++) {
		if (strcmp(mountedParty[i], partition)) continue;
		if (Party_vmcIndex[i] >= 0) return -EBUSY;
		unmountParty(i);
		if (mountedParty[i][0]) return -EBUSY;
	}
	return 0;
}

static void partitionDatesRun(HddJob *j)
{
	dashWorkerStatus(NULL, 0, j->size);
	while (j->dates_written < j->size) {
		int count = j->size - j->dates_written;
		if (count > HDD_PARTITION_DATE_BATCH)
			count = HDD_PARTITION_DATE_BATCH;
		j->ret = fileXioDevctl("hdd0:", HDD_DEVCTL_SET_PARTITION_DATES, j->date_updates + j->dates_written,
		                       count * sizeof(*j->date_updates), NULL, 0);
		if (j->ret < 0)
			return;
		j->dates_written += count;
		dashWorkerStatus(NULL, j->dates_written, j->size);
	}
}

static int unmountForFormat(void)
{
	int ret;
	for (int i = 0; i < 2; i++) {
		if (vmcMounted[i] && (ret = filerUnmountVmc(i)) < 0) return ret;
	}
	for (int i = 0; i < MOUNT_LIMIT; i++) {
		unmountParty(i);
		if (mountedParty[i][0]) return -EBUSY;
	}
	return 0;
}

static void hddJobRun(void *arg)
{
	HddJob *j = (HddJob *)arg;
	char in[48], out[48];

	if (j->op == HOP_CREATE || j->op == HOP_REMOVE || j->op == HOP_RENAME ||
	    j->op == HOP_FORMAT || j->op == HOP_INJECT)
		filerSizeCacheInvalidate("hdd0:/");
	switch (j->op) {
		case HOP_SCAN:
			scanRun(j);
			break;
		case HOP_PFS:
			pfsRun(j);
			break;
		case HOP_CREATE:
			releaseMounts();
			j->ret = hddMakeFilesystem(j->size, j->a, FS_GROUP_APPLICATION);
			break;
		case HOP_REMOVE:
			releaseMounts();
			snprintf(in, sizeof(in), "hdd0:%s", j->a);
			j->ret = fileXioRemove(in);
			break;
		case HOP_RENAME:
			snprintf(in, sizeof(in), "hdd0:%.32s", j->a);
			snprintf(out, sizeof(out), "hdd0:%.32s", j->b);
			j->ret = unmountForRename(in);
			if (j->ret >= 0) j->ret = fileXioRename(in, out);
			break;
		case HOP_RENAME_GAME:
			j->ret = HdlRenameGame(j->a, j->b);
			break;
		case HOP_BACKUP:
			if (j->size == HDD_BACKUP_SAVE || j->size == HDD_BACKUP_ESTIMATE) {
				snprintf(in, sizeof(in), "hdd0:%s", j->backup.name);
				j->ret = unmountForRename(in);
				if (j->ret < 0) break;
			}
			j->ret = pfsMakeRoom(MOUNT_LIMIT - 1);
			if (j->ret >= 0) j->ret = hddBackupRun(&j->backup, j->size, j->source_dir);
			if (j->backup.changed) filerSizeCacheInvalidate("hdd0:/");
			break;
		case HOP_SYSTEM_PASSWORDS:
			if (j->passwords.repair) {
				j->ret = unmountForRename("hdd0:__net");
				if (j->ret >= 0) j->ret = unmountForRename("hdd0:__system");
				if (j->ret < 0) break;
			}
			j->ret = fileXioDevctl("hdd0:", HDD_DEVCTL_SYSTEM_PASSWORDS, &j->passwords,
			                       sizeof(j->passwords), NULL, 0);
			break;
		case HOP_PARTITION_DATES:
			partitionDatesRun(j);
			break;
		case HOP_FORMAT:
			j->ret = unmountForFormat();
			if (j->ret >= 0)
				j->ret = hddFormatDisk(&j->format_plan, &j->format_started);
			break;
		case HOP_INJECT:
			releaseMounts();
			j->ret = InjectHddPartitionHeaderFromSource(j->a, j->b, j->source_dir, sizeof(j->source_dir),
			                                            &j->pfs_copied, &j->pfs_error);
			break;
		case HOP_LIST_HEADERS:
			j->sources = (HddHeaderSourcePartition *)malloc(sizeof(HddHeaderSourcePartition) * MAX_PARTITIONS);
			j->nsources = j->sources ? HddHeaderListSourcePartitions(j->b, j->sources, MAX_PARTITIONS, &j->invalid) : -ENOMEM;
			break;
		case HOP_SYSTEM_APPS:
			systemAppsRun(j);
			break;
		case HOP_READ_BOOT_FLAG:
			j->ret = hddReadBootFlag();
			break;
		case HOP_ENABLE_BOOT_FLAG:
			j->ret = hddEnableBootFlag();
			break;
		case HOP_RESUME_AVAILABLE:
			j->ret = hddInstallResumeAvailable(j->nsub);
			break;
		case HOP_RESUME_LOOKUP:
			j->ret = hddInstallResumeLoad(j->installer, &j->format_plan, &j->resume_sequence);
			break;
#if defined(ETH) && defined(WLE_NATIVE_HTTPS) && defined(EXFAT)
		case HOP_UPDATE_READ:
			releaseMounts();
			j->ret = hddInstallUpdateReadInstalled(j->installer);
			hddInstallLogFlush(j->installer);
			break;
		case HOP_UPDATE_DOWNLOAD:
			j->ret = hddInstallUpdateDownload(j->installer);
			hddInstallLogFlush(j->installer);
			break;
		case HOP_UPDATE_APPLY:
			releaseMounts();
			j->ret = hddInstallUpdateApply(j->installer);
			hddInstallLogFlush(j->installer);
			break;
#endif
		case HOP_INSPECT_INSTALL:
			j->ret = hddInstallExistingDisk(&j->format_plan);
			if (j->ret >= 0) {
				j->installer->jail = j->format_plan.kind == HDD_FORMAT_APA_JAIL;
				j->installer->apa_sectors = j->format_plan.apa_sectors;
				j->ret = hddInstallInspectPartitions(j->installer);
			}
			if (j->ret > 0) {
				/* Record which data filesystems predate this installation, so
				 * a retry can finish initializing any newly created ones. */
				unsigned char sector[512] __attribute__((aligned(64)));
				if (j->ret & HDD_INSTALL_PSBBN) {
					int ret = hddReadFormatSector("hdd0:", j->installer->linux[HDD_INSTALL_MUSIC_INDEX].start + 8192, sector);
					if (ret < 0) j->ret = ret;
					else if (!memcmp(sector + 82, "FAT32   ", 8) && sector[510] == 0x55 && sector[511] == 0xaa)
						j->size |= HDD_INSTALL_KEEP_MUSIC;
				}
				if (j->ret > 0 && (j->ret & HDD_INSTALL_PS2LINUX)) {
					int ret = hddReadFormatSector("hdd0:", j->installer->linux[HDD_INSTALL_HOME_INDEX].start + 8194, sector);
					if (ret < 0) j->ret = ret;
					else if (sector[56] == 0x53 && sector[57] == 0xef)
						j->size |= HDD_INSTALL_KEEP_HOME;
				}
			}
			break;
		case HOP_DOWNLOAD_INSTALLER:
			hddInstallLog("JOB download: opening temporary storage");
			j->ret = hddInstallMountStage(j->installer);
			if (j->ret >= 0) {
				j->ret = j->installer->stage_ready ? hddInstallFindStage(j->installer) : hddInstallCreateStage(j->installer);
				if (j->ret >= 0) j->ret = hddInstallCancelPoint();
				if (j->ret >= 0) j->ret = hddInstallDownload(j->installer);
				if (j->ret >= 0) j->ret = hddInstallCancelFinish();
				hddInstallLog("JOB download finished rc=%d; closing staging before local installation", j->ret);
				hddInstallLogFlush(j->installer);
				{ int closed = hddInstallUnmountStage(j->installer); if (j->ret >= 0) j->ret = closed; }
				if (j->ret >= 0) j->ret = fileXioDevctl("hdd0:", HDIOC_FLUSH, NULL, 0, NULL, 0);
			}
			break;
		case HOP_INSTALL_SOFTWARE:
			j->installer->apa_sectors = j->format_plan.apa_sectors;
			hddInstallLog("JOB install: verifying staged files and installing software");
			filerSizeCacheInvalidate("hdd0:/");
			filerSizeCacheInvalidate("ata0:/");
			j->ret = hddInstallCancelPoint();
			if (j->ret >= 0 && (j->installer->flags & HDD_INSTALL_EXISTING)) {
				HddFormatPlan actual;
				j->ret = hddInstallExistingDisk(&actual);
				if (j->ret >= 0 && memcmp(&actual, &j->format_plan, sizeof(actual))) j->ret = -EINVAL;
				if (j->ret >= 0 && j->installer->applied) j->ret = hddInstallValidateExistingPartitions(j->installer);
				if (j->ret < 0)
					snprintf(j->installer->error, sizeof(j->installer->error),
					         "The current HDD does not match the confirmed installation layout (error %d).", j->ret);
			}
			if (j->ret >= 0 && !j->installer->applied) j->ret = hddInstallApply(j->installer);
			if (j->ret >= 0) j->installer->applied = 1;
			if (j->ret >= 0) j->ret = hddInstallMountStage(j->installer);
			if (j->ret >= 0 && (!j->installer->committed || j->installer->owned)) {
				hddInstallLog("Checking %s/owner.bin before finishing installation", j->installer->stage);
				j->ret = hddInstallFindStage(j->installer);
			}
			if (j->ret >= 0 && !j->installer->committed) {
				hddInstallLog("Saving resume checkpoint before finishing installation");
				j->ret = hddInstallResumeSave(j->installer);
			}
			if (j->ret >= 0) {
				char mbr[sizeof(j->installer->stage) + sizeof("/OSDMBR.XLF")];
				const char *payload = NULL;
				if (j->installer->flags & HDD_INSTALL_HOSD) {
					snprintf(mbr, sizeof(mbr), "%s/OSDMBR.XLF", j->installer->stage);
					payload = mbr;
				}
				HddInstallPopulate populate = (j->installer->flags & HDD_INSTALL_PAYLOAD) && !j->installer->populated ?
				                             hddInstallPsbbnPayload : NULL;
				if (j->installer->committed) j->ret = 0;
				else if (j->installer->flags & HDD_INSTALL_EXISTING)
					j->ret = hddInstallFinishExisting(&j->format_plan, payload, &j->format_started, populate, j->installer);
				else j->ret = hddInstallFinish(&j->format_plan, payload, &j->format_started, populate, j->installer);
				if (j->ret >= 0 && !j->installer->committed) j->ret = hddInstallRecordVersions(j->installer);
				if (j->ret >= 0 && !j->installer->committed) j->ret = hddInstallEnableBoot(j->installer);
				if (j->ret >= 0) { j->installer->committed = 1; j->ret = hddInstallResumeSave(j->installer); }
				hddInstallLog("JOB install finished rc=%d raw-started=%d", j->ret, j->format_started);
				hddInstallLogFlush(j->installer);
				if (j->ret >= 0) hddInstallCleanup(j->installer);
				{ int closed = hddInstallUnmountStage(j->installer); if (j->ret >= 0) j->ret = closed; }
			}
			break;
		case HOP_UNMOUNT:
			releaseMounts();
			break;
	}
}

static void hddJobFree(HddJob *j)
{
	free(j->parts);
	free(j->sources);
	free(j->date_updates);
	free(j);
}

static void hddJobDone(void *arg)
{
	HddJob *j = (HddJob *)arg;

	if (j->abandoned)
		hddJobFree(j);
}

static HddJob *jobNew(int op)
{
	HddJob *j = (HddJob *)malloc(sizeof(HddJob));

	if (j != NULL) {
		memset(j, 0, sizeof(*j));
		j->op = op;
	}
	return j;
}

/* Runs `j` and waits. 1 = finished (caller owns j); 0 = the user backed
 * out (cancelable only) or it could not be queued (j freed or abandoned). */
static int runJob(HddJob *j, const char *title, int cancelable)
{
	int probing = j->op == HOP_RESUME_LOOKUP || j->op == HOP_RESUME_AVAILABLE || j->op == HOP_INSPECT_INSTALL;
	int recoverable = j->installer && (probing || j->op == HOP_DOWNLOAD_INSTALLER || j->op == HOP_INSTALL_SOFTWARE);
	int show_fault_log = j->installer && (j->installer->flags & (HDD_INSTALL_JAIL_SOFTWARE | HDD_INSTALL_EXISTING)) &&
	                     j->op == HOP_INSTALL_SOFTWARE;
	int can_cancel = recoverable && !probing && !j->installer->committed &&
	                 (j->installer->flags & (HDD_INSTALL_JAIL_SOFTWARE | HDD_INSTALL_EXISTING));
	int owns_loading = recoverable && !dashLoadingActive();
	if (owns_loading) dashLoadingBegin(title);
	/* Both fresh and resumed installs reach here after the download worker has
	 * closed/unmounted staging. Reset on the UI thread before any raw session
	 * or archive is open. Never reset an already populated/committed install. */
	if (j->installer && j->op == HOP_INSTALL_SOFTWARE && !j->installer->committed) {
		j->ret = (j->installer->flags & HDD_INSTALL_PAYLOAD) && !j->installer->populated ?
		         dashHddInstallPrepareExtraction(j->installer) : hddFormatLoad();
		if (j->ret < 0) { if (owns_loading) dashLoadingEnd(); return 1; }
	}
	for (;;) {
		int fault, was_reset;
		if (recoverable) {
			hddInstallRecoveryBegin();
			if (can_cancel) hddInstallCancelStart();
		}
		int id = dashWorkerSubmit(title, DASH_JOB_VISIBLE, hddJobRun, hddJobDone, j);
		if (id < 0) {
			if (recoverable) hddInstallRecoveryEnd();
			dashToast(DASH_TOAST_WARN, "Busy, try again in a moment");
			hddJobFree(j);
			if (owns_loading) dashLoadingEnd();
			return 0;
		}
		if (!(recoverable || (j->installer && (j->installer->flags & HDD_INSTALL_JAIL_SOFTWARE)) ?
		      dashHddInstallAwait(id, title, show_fault_log) : dashWorkerAwait(id, title, cancelable))) {
			j->abandoned = 1; return 0;
		}
		if (!recoverable) return 1;
		fault = hddInstallRecoveryFault(); was_reset = hddInstallRecoveryWasReset();
		hddInstallRecoveryEnd();
		if (!fault) {
			/* Review failed PSBBN installs without the post-install IOP reboot. */
			if (show_fault_log && j->ret < 0) j->format_started = 0;
			if (owns_loading) dashLoadingEnd();
			return 1;
		}
		hddInstallLog("ATA timeout: recovering %s (completed %u retries)", title, j->installer->recovery_attempts);
		hddInstallProgress("Recovering storage and controller", 0, 0);
		/* The worker has unwound. No old file/RPC buffers may be in use now. */
		j->format_started = 0;
		if ((!was_reset && !resetInstallerIopTransport()) || !reloadInstallerCoreAfterReset())
			dashHddInstallRecoveryFailed();
		if (probing) { j->ret = HDD_INSTALL_ATA_TIMEOUT; if (owns_loading) dashLoadingEnd(); return 1; }
		/* Local installation retries do not need to restore TCP/IP or HTTPS. */
		j->ret = j->op == HOP_DOWNLOAD_INSTALLER ? dashHddInstallPrepareStorage(j->installer) :
		         loadHddModules() ? 0 : -ENODEV;
		if (j->ret < 0) {
			j->installer->stage_ready = 0;
			snprintf(j->installer->error, sizeof(j->installer->error), "Could not reload storage after the ATA timeout (error %d). Cached downloads are retained.", j->ret);
			if (owns_loading) dashLoadingEnd();
			return 1;
		}
		if (j->installer->recovery_attempts >= HDD_INSTALL_RECOVERY_LIMIT) {
			j->ret = HDD_INSTALL_ATA_TIMEOUT;
			snprintf(j->installer->error, sizeof(j->installer->error), "ATA timeout persisted after %u retries. Installation is incomplete; cached downloads are retained.", HDD_INSTALL_RECOVERY_LIMIT);
			if (owns_loading) dashLoadingEnd();
			return 1;
		}
		j->installer->recovery_attempts++;
		if (j->op == HOP_INSTALL_SOFTWARE) j->ret = hddFormatLoad();
		if (j->ret < 0) { if (owns_loading) dashLoadingEnd(); return 1; }
		j->installer->error[0] = 0;
		hddInstallLog("RECOVERY retry %u/%u: %s; downloaded files and completed stages retained",
		              j->installer->recovery_attempts, HDD_INSTALL_RECOVERY_LIMIT, title);
	}
}

//--------------------------------------------------------------
// Model
//--------------------------------------------------------------
static void recomputeFree(void)
{
	hm.free_mb = (hm.apa_mb > hm.used_mb) ? ((hm.apa_mb - hm.used_mb) & 0x7FFFFFF8) : 0;
}

static int partCmp(const void *a, const void *b)
{
	const HddPart *x = (const HddPart *)a, *y = (const HddPart *)b;

	static const int order[] = {0, 1, 2, 2}; /* PFS, HDL games, other types */
	int xrank = hddPartitionPriority(x->name), yrank = hddPartitionPriority(y->name);

	if (xrank != yrank)
		return xrank - yrank;
	if (order[x->type] != order[y->type])
		return order[x->type] - order[y->type];
	return stricmp(x->name, y->name);
}

/* 1 = scanned (or the user can still look at what is known) */
static int scan(void)
{
	HddJob *j = jobNew(HOP_SCAN);

	if (j == NULL)
		return 0;
	if (!runJob(j, "Reading the HDD", 1))
		return 0;
	free(hm.parts);
	hm.parts = j->parts;
	j->parts = NULL;
	hm.n = hm.parts ? j->n : 0;
	hm.status = j->status;
	hm.present = j->present;
	hm.formatted = j->formatted;
	hm.filesystem = j->filesystem;
	hm.filesystem_error = j->filesystem_error;
	hm.size_mb = j->size_mb;
	hm.apa_mb = j->apa_mb;
	hm.used_mb = j->used_mb;
	hm.overflow = j->overflow;
	hm.scan_error = j->ret;
	hm.scanned = 1;
	hm.resume_checked = hm.resume_available = 0;
	recomputeFree();
	if (hm.n > 1)
		qsort(hm.parts, hm.n, sizeof(HddPart), partCmp);
	if (j->ret < 0 && hm.formatted)
		dashToast(DASH_TOAST_ERROR, "The partition list could not be read");
	hddJobFree(j);
	return 1;
}

static int findPart(const char *name)
{
	int i;

	for (i = 0; i < hm.n; i++)
		if (!strcmp(hm.parts[i].name, name))
			return i;
	return -1;
}

/* name, or name1, name2... when it is taken (like the classic manager) */
static void uniqueName(const char *want, char *out, int size, int skip_index)
{
	int num = 1, i, clash;

	dashStrCopy(out, want, size);
	do {
		clash = 0;
		for (i = 0; i < hm.n; i++)
			if (i != skip_index && !strcmp(hm.parts[i].name, out))
				clash = 1;
		if (clash)
			snprintf(out, size, "%.28s%d", want, num++);
	} while (clash && num < 100);
}

extern int Hdl_Inited;

static int hdlReady(void)
{
	static int tried;

	if (Hdl_Inited)
		return 1;
	if (tried)
		return 0;
	/* module load: UI thread, nothing else running */
	if (!dashWorkerAwaitAll("Finishing up"))
		return 0;
	tried = 1;
	dashLoadingBegin("Loading game information");
	loadHdlInfoModule();
	dashLoadingEnd();
	return Hdl_Inited;
}

static void loadGameInfo(HddPart *p)
{
	if (p->type != HP_HDL || p->hdl_state != 0 || dashWorkerIoBusy())
		return;
	if (!hdlReady()) {
		p->hdl_state = -1;
		return;
	}
	/* HdlGetGameInfo shares one RPC buffer: UI thread only */
	p->hdl_state = (HdlGetGameInfo(p->name, &p->game) == 0) ? 1 : -1;
}

static HddJob *pfs_job;

static void pfsDone(void *arg)
{
	HddJob *j = (HddJob *)arg;
	int i;

	if (!j->abandoned && hm.parts != NULL) {
		i = findPart(j->a);
		if (i >= 0) {
			if (j->ret == 0) {
				hm.parts[i].pfs_state = 1;
				hm.parts[i].pfs_error = 0;
				hm.parts[i].pfs_retry_after = 0;
				hm.parts[i].pfs_total = j->pfs_total;
				hm.parts[i].pfs_free = j->pfs_free;
			} else {
				hm.parts[i].pfs_error = j->ret;
				if (j->ret == -EBUSY || j->ret == -EMFILE || j->ret == -EAGAIN) {
					hm.parts[i].pfs_state = 0;
					hm.parts[i].pfs_retry_after = Timer() + 1000;
				} else
					hm.parts[i].pfs_state = -1;
			}
		}
	}
	if (pfs_job == j)
		pfs_job = NULL;
	hddJobFree(j);
}

static void loadPfsInfo(int i)
{
	HddPart *p = &hm.parts[i];
	HddJob *j;

	if (p->type != HP_PFS || pfs_job != NULL || dashWorkerBusy())
		return;
	if (p->pfs_state == 1) {
		char dev[48];
		int slot;

		snprintf(dev, sizeof(dev), "hdd0:%s", p->name);
		for (slot = 0; slot < MOUNT_LIMIT; slot++) {
			if (!strcmp(mountedParty[slot], dev) && latestMount != slot) {
				latestMount = slot;
				break;
			}
		}
		return;
	}
	if (p->pfs_state != 0 || Timer() < p->pfs_retry_after)
		return;
	j = jobNew(HOP_PFS);
	if (j == NULL)
		return;
	dashStrCopy(j->a, p->name, sizeof(j->a));
	j->pfs_total = p->raw_mb;
	if (dashWorkerSubmit("Reading partition", 0, hddJobRun, pfsDone, j) < 0) {
		hddJobFree(j);
		return;
	}
	pfs_job = j;
	p->pfs_state = 2;
}

//--------------------------------------------------------------
// Size picker
//--------------------------------------------------------------
enum { SIZE_RESERVE, SIZE_PARTITION, SIZE_PSX_LBA28, SIZE_PSX_LBA48 };

static int pickSizeMenu(const char *title, int minimum, int maximum, int initial, int mode)
{
	int size = initial;
	const int limited = mode == SIZE_PSX_LBA28;
	const int psx = limited || mode == SIZE_PSX_LBA48;
	const float w = 600.0f, h = limited ? 316.0f : 244.0f;
	const float x = (DASH_VW - w) * 0.5f, y = (DASH_VH - h) * 0.5f;
	float open = 0.0f;
	DashInput in;

	if (maximum < minimum)
		return -1;
	if (mode == SIZE_PARTITION) {
		maximum = hddPartitionSizeStep(maximum, 0, minimum, maximum);
		size = hddPartitionSizeStep(initial, 0, minimum, maximum);
		if (size < 0) return -1;
	}
	dashInputFlush();
	while (1) {
		int step = 0;

		dashInputPoll(&in);
		if (in.pressed & DASH_IN_RIGHT)
			step = psx ? 1 : 128;
		if (in.pressed & DASH_IN_LEFT)
			step = psx ? -1 : -128;
		if (in.pressed & DASH_IN_R1)
			step = psx ? 10 : 1024;
		if (in.pressed & DASH_IN_L1)
			step = psx ? -10 : -1024;
		if (in.pressed & DASH_IN_R2)
			step = psx ? 100 : 10240;
		if (in.pressed & DASH_IN_L2)
			step = psx ? -100 : -10240;
		if (psx && (in.pressed & DASH_IN_UP)) step = -10;
		if (psx && (in.pressed & DASH_IN_DOWN)) step = 10;
		if (step) {
			if (mode == SIZE_PARTITION) size = hddPartitionSizeStep(size, step, minimum, maximum);
			else {
				size += step;
				if (size < minimum) size = minimum;
				if (size > maximum) size = maximum;
				if (!psx) size -= size % 128;
				if (size < minimum) size = minimum;
			}
			dashSoundPlay(DASH_SND_CURSOR);
		}
		if (in.pressed & DASH_IN_OK) {
			dashSoundPlay(DASH_SND_CONFIRM);
			dashInputFlush();
			return size;
		}
		if (in.pressed & (DASH_IN_BACK | DASH_IN_MENU)) {
			dashSoundPlay(DASH_SND_CANCEL);
			dashInputFlush();
			return -1;
		}
		open = dashApproach(open, 1.0f, 16.0f * dashAnimSpeed(), dashVisualUpdate());
		{
			char num[32], lo[24], hi[24];
			float bx = x + 30, bw = w - 60, by = y + 116;
			float k = (maximum > minimum) ? (float)(size - minimum) / (float)(maximum - minimum) : 1.0f;

			dashRenderScene();
			dashModalBackdrop(dashEaseOutCubic(open));
			dashModalPanel(x, y, w, h, 1.0f);
			dashIcon(DI_HDD, x + 24, y + 18, 22, DASH_C_ACCENT);
			dashTextFit(x + 56, y + 18, w - 80, title, DASH_FS_LABEL, DASH_C_TEXT);
			if (psx)
				snprintf(num, sizeof(num), "%d GB", size);
			else if (size >= 1024)
				snprintf(num, sizeof(num), "%.1f GB  (%d MB)", size / 1024.0f, size);
			else
				snprintf(num, sizeof(num), "%d MB", size);
			dashTextCenter(x + w * 0.5f, y + 64, num, DASH_FS_TITLE, DASH_C_ACCENT);
			dashPanel(bx, by, bw, 8, 4, dashColorA(DASH_C_TEXT3, 0.3f));
			dashPanel(bx, by, bw * k + 8, 8, 4, DASH_C_ACCENT);
			snprintf(lo, sizeof(lo), psx ? "%d GB" : "%d MB", minimum);
			if (psx)
				snprintf(hi, sizeof(hi), "%d GB", maximum);
			else if (maximum >= 1024)
				snprintf(hi, sizeof(hi), "%.1f GB", maximum / 1024.0f);
			else
				snprintf(hi, sizeof(hi), "%d MB", maximum);
			dashText(bx, by + 14, lo, DASH_FS_CAPTION, DASH_C_TEXT3);
			dashTextRight(bx + bw, by + 14, hi, DASH_FS_CAPTION, DASH_C_TEXT3);
			if (limited) {
				const float center = x + w * 0.5f;
				dashTextScrollCenter(center, y + 157, bw, "The 137 GB limit includes 2 GiB for the DVR.", DASH_FS_SMALL, DASH_C_TEXT2);
				dashTextScrollCenter(center, y + 188, bw, "To use over 137 GB or a non-Sony PSX HDD,", DASH_FS_SMALL, DASH_C_TEXT);
				dashTextScrollCenter(center, y + 210, bw, "please install DVRPwned by PCM720.", DASH_FS_SMALL, DASH_C_TEXT);
				dashTextScrollCenter(center, y + 237, bw, "https://github.com/pcm720/dvrpwned/releases", DASH_FS_SMALL, DASH_C_ACCENT);
			}
			{
				float hx = x + 24, hy = y + h - 36;
				/* Tighten the chevrons without overlapping button backings. */
				hx += dashDrawButton(hx, hy, DI_BTN_LEFT, NULL) + (dashCfg.icon_backing ? 0 : -6);
				hx += dashDrawButton(hx, hy, DI_BTN_RIGHT, NULL) + 4;
				hx = dashTextS(hx, dashButtonTextY(hy, DASH_FS_SMALL), psx ? "1 GB" : "128 MB", DASH_FS_SMALL, DASH_C_TEXT2) + 10;
				hx += dashDrawButton(hx, hy, -1, "L1") + 2;
				hx += dashDrawButton(hx, hy, -1, "R1") + 4;
				hx = dashTextS(hx, dashButtonTextY(hy, DASH_FS_SMALL), psx ? "10 GB" : "1 GB", DASH_FS_SMALL, DASH_C_TEXT2) + 10;
				hx += dashDrawButton(hx, hy, -1, "L2") + 2;
				hx += dashDrawButton(hx, hy, -1, "R2") + 4;
				hx = dashTextS(hx, dashButtonTextY(hy, DASH_FS_SMALL), psx ? "100 GB" : "10 GB", DASH_FS_SMALL, DASH_C_TEXT2) + 16;
				dashModalHintRow(hx, hy, dashOkIcon(), "OK", dashBackIcon(), "Cancel");
			}
			dashGfxPresent();
		}
	}
}

//--------------------------------------------------------------
// Actions
//--------------------------------------------------------------
static int sel, top;
static float sel_anim;
static float top_anim = -1.0f;

static void afterChange(void)
{
	hm.changed = 1;
	invalidatePartitionCaches();
	scan();
}

static int pickSize(const char *title, int min_mb, int max_mb, int start_mb)
{
	return pickSizeMenu(title, min_mb, max_mb, start_mb, SIZE_RESERVE);
}

static void actCreate(void)
{
	char name[MAX_PART_NAME + 1], unique[MAX_PART_NAME + 1], body[160];
	int size, max_mb;
	HddJob *j;

	name[0] = '\0';
	if (!dashModalKeyboard("New partition name", name, MAX_PART_NAME - 3) || name[0] == '\0')
		return;
	if (!strncmp(name, "__", 2) &&
	    !dashModalConfirm("System partition name", "Names starting with \"__\" are reserved for the system and for PSBBN. Create it anyway?", "Create", 1))
		return;
	max_mb = hm.free_mb < MAX_PART_MB ? (int)hm.free_mb : MAX_PART_MB;
	if (max_mb < 8) {
		dashModalMessage(DI_WARNING, "HDD full", "There is not enough free space for a new partition (8 MB minimum).", NULL);
		return;
	}
	size = pickSizeMenu("Partition size", 8, max_mb, 8, SIZE_PARTITION);
	if (size <= 0)
		return;
	uniqueName(name, unique, sizeof(unique), -1);
	snprintf(body, sizeof(body), "Create hdd0:%s with %d MB?", unique, size);
	if (!dashModalConfirm("Create partition", body, "Create", 0))
		return;
	j = jobNew(HOP_CREATE);
	if (j == NULL)
		return;
	dashStrCopy(j->a, unique, sizeof(j->a));
	j->size = size;
	if (!runJob(j, "Creating partition", 0))
		return;
	if (j->ret > 0) {
		dashToast(DASH_TOAST_OK, "Partition created");
		afterChange();
		sel = findPart(unique) >= 0 ? findPart(unique) : sel;
	} else
		dashModalMessage(DI_WARNING, "Partition not created", "The HDD refused to create the partition. Check the free space.", unique);
	hddJobFree(j);
}

static void actRemove(HddPart *p)
{
	char body[200], name[MAX_PART_NAME + 1];
	HddJob *j;

	snprintf(body, sizeof(body), "Delete hdd0:%s and everything on it? This cannot be undone.", p->name);
	if (!dashModalConfirm("Remove partition", body, "Remove", 1))
		return;
	dashStrCopy(name, p->name, sizeof(name));
	j = jobNew(HOP_REMOVE);
	if (j == NULL)
		return;
	dashStrCopy(j->a, name, sizeof(j->a));
	if (!runJob(j, "Removing partition", 0))
		return;
	if (j->ret == 0) {
		dashToast(DASH_TOAST_OK, "Partition removed");
		afterChange();
	} else
		dashModalMessage(DI_WARNING, "Partition not removed", "The HDD refused to remove the partition.", name);
	hddJobFree(j);
}

static void renamePartition(HddPart *p, const char *name)
{
	char target[MAX_PART_NAME + 1], detail[160];
	HddJob *j;
	if (!p || p->type == HP_SYSTEM || !strncmp(p->name, "__", 2) || !strcmp(p->name, name)) return;
	if (!name[0] || strlen(name) > MAX_PART_NAME || strpbrk(name, "/\\:,\r\n") ||
	    !strncmp(name, "__", 2) || !strcmp(name, ".") || !strcmp(name, "..")) {
		dashModalMessage(DI_WARNING, "Invalid partition name", "Use 1-32 characters without path separators, commas or the reserved __ prefix.", NULL);
		return;
	}
	dashStrCopy(target, name, sizeof(target));
	j = jobNew(HOP_RENAME);
	if (j == NULL) return;
	dashStrCopy(j->a, p->name, sizeof(j->a));
	dashStrCopy(j->b, target, sizeof(j->b));
	if (!runJob(j, "Renaming partition", 0)) return;
	if (j->ret == 0) {
		dashToast(DASH_TOAST_OK, "Partition renamed");
		afterChange();
		int index = findPart(target);
		if (index >= 0) sel = index;
	} else {
		snprintf(detail, sizeof(detail), "%s (error %d)", target, j->ret);
		dashModalMessage(DI_WARNING, "Partition not renamed",
		    j->ret == -EACCES ? (strlen(p->name) < 8 ?
		        "This password-protected name is shorter than 8 bytes. Any change would invalidate its password." :
		        "This partition is password-protected. Keep the first 8 bytes of its name unchanged.") :
		    j->ret == -EBUSY ? "The partition is in use. Unmount its VMC or close other applications/FTP using it." :
		    j->ret == -EEXIST ? "A partition with that name already exists. Choose a different name." : "The HDD refused the new name.", detail);
	}
	hddJobFree(j);
}

static void actRename(HddPart *p)
{
	char name[MAX_PART_NAME + 1];
	dashStrCopy(name, p->name, sizeof(name));
	if (dashModalKeyboard("Partition name", name, MAX_PART_NAME)) renamePartition(p, name);
}

static int partitionHidden(const char *name)
{
	size_t length = strlen(name);
	return length > 7 && !strcmp(name + length - 7, ".HIDDEN");
}

static void actVisibility(HddPart *p)
{
	char name[MAX_PART_NAME + 1], body[256];
	int hidden = partitionHidden(p->name);
	if (hidden) snprintf(name, sizeof(name), "%.*s", (int)strlen(p->name) - 7, p->name);
	else {
		if (strlen(p->name) > MAX_PART_NAME - 7) {
			dashModalMessage(DI_WARNING, "Partition name too long", "Adding .HIDDEN would exceed 32 characters. Rename the partition to 25 characters or fewer first.", p->name);
			return;
		}
		snprintf(name, sizeof(name), "%.25s.HIDDEN", p->name);
	}
	snprintf(body, sizeof(body), "Rename %s to %s? This controls HOSDMenu visibility. PSBBN DP entries and other saved partition paths are not updated.", p->name, name);
	if (dashModalConfirm(hidden ? "Show in HOSDMenu HDD Browser" : "Hide in HOSDMenu HDD Browser", body, hidden ? "Show" : "Hide", 0))
		renamePartition(p, name);
}

static void actRenameGame(HddPart *p)
{
	char name[64 + 1];
	HddJob *j;

	loadGameInfo(p);
	if (p->hdl_state != 1) {
		dashModalMessage(DI_WARNING, "No game information", "The game title of this partition could not be read.", p->name);
		return;
	}
	dashStrCopy(name, p->game.Name, sizeof(name));
	if (!dashModalKeyboard("Game title", name, MAX_PART_NAME - 1) || name[0] == '\0' || !strcmp(name, p->game.Name))
		return;
	j = jobNew(HOP_RENAME_GAME);
	if (j == NULL)
		return;
	dashStrCopy(j->a, p->game.Name, sizeof(j->a));
	dashStrCopy(j->b, name, sizeof(j->b));
	if (!runJob(j, "Renaming game", 0))
		return;
	/* HdlRenameGame returns 0 on success (the classic screen had this
	 * check backwards and reported success as a failure) */
	if (j->ret == 0) {
		dashStrCopy(p->game.Name, name, sizeof(p->game.Name));
		dashToast(DASH_TOAST_OK, "Game renamed");
	} else
		dashModalMessage(DI_WARNING, "Game not renamed", "The game title could not be changed.", name);
	hddJobFree(j);
}

#ifndef NO_IOP_RESET
static int runInstallerJob(HddInstall *install, const HddFormatPlan *plan, int operation, const char *title)
{
	HddJob *j = jobNew(operation);
	if (!j) return -ENOMEM;
	j->installer = install;
	j->format_plan = *plan;
	if (!runJob(j, title, 0)) return -EBUSY;
	int ret = j->ret;
	if (j->format_started) {
		hddInstallLog("Install completed rc=%d; resetting IOP", ret);
		rebootIopAndReloadCoreStackSilent();
		loadHddModules();
	}
	hddJobFree(j);
	return ret;
}
#endif

#if defined(DVRP) && !defined(NO_IOP_RESET)
static void actFormatPsx(void)
{
	PsxFormatLimits limits;
	char size[48], message[192];
	const char *stage = "Starting PSX storage drivers";
	int gb, ret, started = 0;

	if ((hm.status != 0 && hm.status != 1) || hm.scan_error || hm.filesystem_error == -EIO) {
		dashModalMessage(DI_WARNING, "PSX HDD unavailable",
		                 "Check that the drive is unlocked and readable, then refresh HDD Manager.", NULL);
		return;
	}
	if (!dashWorkerAwaitAll("Preparing PSX HDD")) return;
	dashSoundShutdown();
	if (unmountForFormat() < 0) {
		dashModalMessage(DI_WARNING, "HDD busy", "A memory card image or partition could not be unmounted.", NULL);
		dashSoundMaintain();
		dashBgmStart();
		return;
	}

	/* The two IOP resets and their controller handoffs must run on the UI
	 * thread. Cooperative RPC waits keep the loading screen responsive. */
	dashLoadingBegin("Checking PSX HDD");
	ret = resetPsxFormatIop(0);
	if (ret >= 0) {
		stage = "Checking PSX drive and partitions";
		ret = psxFormatProbe(&limits);
		if (ret == 0 && (limits.layout == PSX_LAYOUT_UNFORMATTED) != (hm.status == 1))
			ret = -EIO;
	}
	dashLoadingEnd();
	if (ret < 0) goto restore;
	int can_keep = limits.layout == PSX_LAYOUT_PRESERVABLE;
	const char *subtitle = can_keep ? "Both erase user partitions after __common and all DVR recordings." :
	    limits.layout == PSX_LAYOUT_UNFORMATTED ? "No APA format detected. Creating partitions erases the HDD." :
	    "The existing layout cannot be preserved. Rebuilding erases the HDD.";
	DashMenuItem options[] = {
	    {can_keep ? DI_HDD : DI_CLOSE, can_keep ? "Keep default partitions" : "Cancel", NULL, 0},
	    {DI_WARNING, "Erase entire HDD and create default partitions", NULL, 0}
	};
	int choice = dashModalMenu("PSX default partitions", subtitle, options, 2, 0);
	if (choice != 1 && !(can_keep && choice == 0)) goto restore;
	PsxFormatMode mode = choice == 1 ? PSX_REBUILD : PSX_KEEP_SYSTEM;
	int minimum = mode == PSX_REBUILD ? 2 : limits.min_keep_gb;
	int initial = limits.max_gb < 40 ? limits.max_gb : 40;
	gb = pickSizeMenu(limits.lba48 ? "PS2 area size (DVRP LBA48)" : "PS2 area size (LBA28 limit)",
	                  minimum, limits.max_gb, initial < minimum ? minimum : initial,
	                  limits.lba48 ? SIZE_PSX_LBA48 : SIZE_PSX_LBA28);
	if (gb < 0) goto restore;
	snprintf(size, sizeof(size), "%d GB (%u MiB)", gb, (unsigned)(psxFormatTarget(&limits, gb) / 2048));
	DashTableRow rows[] = {
	    {"PS2 area", size},
	    {"DVRP capacity", limits.lba48 ? "LBA48 detected" : "LBA28 limit"},
	    {"Default partitions", mode == PSX_REBUILD ? "Erase and recreate all" : "Keep all, including __common"},
	    {"PS2 user partitions", mode == PSX_REBUILD ? "Erase all" : "Erase those after __common"},
	    {"DVR area", "Erase all recordings and data"},
	    {"XMB 2.x", "Write restore flag to internal flash"},
	    {"After format", "Return to the PSX system menu"}
	};
	const char *warning = mode == PSX_REBUILD ?
	    "All HDD data will be lost, including XMB system files and DVR recordings. You may need to reinstall the XMB. Do not turn off the PSX." :
	    "This keeps the default partitions but erases user partitions after __common and all DVR recordings. Do not turn off the PSX.";
	if (!dashModalConfirmTable("Review PSX HDD format", rows, sizeof(rows) / sizeof(rows[0]), "Continue", 1) ||
	    !dashModalConfirm(mode == PSX_REBUILD ? "Erase entire PSX HDD?" : "Format PSX HDD?",
	                      warning, mode == PSX_REBUILD ? "Erase all" : "Format", 1)) goto restore;

	dashLoadingBegin("Formatting PSX HDD");
	ret = psxFormatExecute(&limits, gb, mode, &started, &stage);
	dashLoadingEnd();
	if (started) {
		if (ret < 0) {
			snprintf(message, sizeof(message), "%s failed (%d). The HDD may be partially formatted.", stage, ret);
			dashModalMessage(DI_WARNING, "PSX format incomplete", message, "Returning to the PSX system menu.");
		} else {
			dashModalMessage(DI_INFO, "PSX HDD formatted", "Returning to the PSX system menu.", NULL);
		}
		CleanUpForExec();
		ExecOSD(0, NULL);
		Exit(1);
	}
restore:
	rebootIopAndReloadCoreStackSilent();
	loadHddModules();
	dashSoundMaintain();
	dashBgmStart();
	if (ret < 0) {
		snprintf(message, sizeof(message), "%s failed (%d). The HDD was not formatted.", stage, ret);
		dashModalMessage(DI_WARNING, "PSX format unavailable", message,
		                 ret == -ENOSPC ? "The PS2 area must fit the existing system partitions." : NULL);
	}
}
#endif

static void actFormat(void)
{
#ifndef NO_IOP_RESET
	static const char *const formats[] = {"APA", "exFAT", "APA-Jail (APA + exFAT)"};
	HddFormatPlan plan;
	HddInstall install;
	HddJob *j;
	char body[640], choice_title[128];
	int kind, reserve = 0, total, ret, began, format_ok;
#endif

#ifdef NO_IOP_RESET
	dashModalMessage(DI_WARNING, "Not available", "Formatting requires a build with IOP reset support.", NULL);
#else
#ifdef ETH
	if (isFtpServerRunning()) {
		dashModalMessage(DI_WARNING, "HDD busy", "Stop the FTP server before formatting the HDD.", NULL);
		return;
	}
#endif
	if (console_is_PSX) {
#ifdef DVRP
		actFormatPsx();
#else
		dashModalMessage(DI_WARNING, "Not available", "PSX formatting requires a build with DVR support.", NULL);
#endif
		return;
	}
	total = fileXioDevctl("hdd0:", HDIOC_TOTALSECTOR, NULL, 0, NULL, 0);
	if ((total >= -4095 && total <= 0) || (u32)total == UINT32_MAX) {
		dashModalMessage(DI_WARNING, "Not available", "The drive capacity could not be determined within the supported 2 TiB range.", NULL);
		return;
	}
	kind = dashModalSelect("Format HDD", formats, 3, 0);
	if (kind < 0) return;
	memset(&install, 0, sizeof(install));
	if (kind != HDD_FORMAT_EXFAT && !dashHddInstallChoose(&install, kind == HDD_FORMAT_APA_JAIL)) return;
	if (kind == HDD_FORMAT_APA_JAIL) {
		int max = (int)hddFormatMaxReserve((u32)total);
		int minimum = install.flags & HDD_INSTALL_APPS ? 256 : 0;
		if (install.flags & HDD_INSTALL_JAIL_SOFTWARE) {
			HddFormatPlan base;
			int needed, free_reserve;
			int extent = fileXioDevctl("hdd0:", HDIOC_MAXSECTOR, NULL, 0, NULL, 0);
			if (extent < 2048 * 2048 || hddFormatPlan(&base, kind, (u32)total, 0, 0) < 0) {
				dashModalMessage(DI_WARNING, "Drive too small for this layout", "The HDD driver needs to support a single 2 GiB APA extent for the selected APA-Jail layout.", NULL);
				return;
			}
			if (max > 131072 - (int)(base.apa_sectors / 2048)) max = 131072 - (int)(base.apa_sectors / 2048);
			needed = hddInstallRequiredMb(&install, base.apa_sectors / 2048);
			if (needed < 0 || needed > max) {
				dashModalMessage(DI_WARNING, "Not enough APA space", "This drive cannot fit the minimum APA-Jail layout for the selected software.", NULL);
				return;
			}
			for (;;) {
				if (!dashHddInstallConfigure(&install, (unsigned)extent / 2048)) return;
				install.reserved_mb = 0;
				needed = hddInstallRequiredMb(&install, base.apa_sectors / 2048);
				if (needed >= 0 && needed <= max) break;
				dashModalMessage(DI_WARNING, "Not enough APA space", "The selected Music, Contents and Linux sizes do not fit. Choose smaller sizes or cancel.", NULL);
			}
			free_reserve = pickSize(dashHddInstallChoiceTitle(&install, HDD_CHOICE_RESERVE, "Reserved APA space for future use", choice_title, sizeof(choice_title)), 0, max - needed, 0);
			if (free_reserve < 0) return;
			install.reserved_mb = free_reserve;
			reserve = hddInstallRequiredMb(&install, base.apa_sectors / 2048);
		} else {
			if (max < minimum) {
				dashModalMessage(DI_WARNING, "Not enough APA space", "This drive cannot reserve enough APA space for the selected software.", NULL);
				return;
			}
			reserve = pickSize("Additional APA space", minimum, max, max < 8192 ? max : 8192);
			if (reserve < 0) return;
		}
	}
	ret = hddFormatPlan(&plan, kind, (u32)total, reserve, (u32)time(NULL));
	if (ret < 0) {
		dashModalMessage(DI_WARNING, "Not available", "The drive is too small for this layout or its capacity is unsupported.", NULL);
		return;
	}
	if (install.flags) {
		dashHddInstallDebugBegin(&install, &plan);
		ret = dashHddInstallPrepare(&install);
		if (ret <= 0) { dashHddInstallDebugEnd(&install, ret == -ECANCELED ? ret : -EIO); hddInstallRelease(&install); return; }
		/* Network preparation may have reloaded the IOP. */
		loadHddModules();
	}
	{
		DashTableRow rows[18];
		char values[18][96];
		int count = 0;
#define REVIEW(label_, ...) do { snprintf(values[count], sizeof(values[count]), __VA_ARGS__); rows[count].label = label_; rows[count].value = values[count]; count++; } while (0)
		REVIEW("Format", "%s", formats[kind]);
		REVIEW("Drive Capacity", "%u MiB", (unsigned)((u32)total / 2048));
		if (kind != HDD_FORMAT_EXFAT) REVIEW("APA total space", "%u MiB", (unsigned)(plan.apa_sectors / 2048));
		if (kind != HDD_FORMAT_APA) {
			REVIEW("exFAT space", "%u MiB", (unsigned)(plan.exfat_sectors / 2048));
			REVIEW("exFAT label / cluster", "PS2 / 32 KiB");
		}
		REVIEW("Software", "%s", install.flags & HDD_INSTALL_PSBBN ? "PSBBN DP, HOSDMenu (EXPERIMENTAL)" :
		       (install.flags & HDD_INSTALL_APPS) && (install.flags & HDD_INSTALL_HOSD) ? "MBR, HOSDMenu and apps" :
		       install.flags & HDD_INSTALL_HOSD ? "MBR and HOSDMenu" : install.flags & HDD_INSTALL_APPS ? "WLE-R3Z and R3CONFIGURATOR" : "No software, format only");
		if (install.flags & HDD_INSTALL_PSBBN) REVIEW("PSBBN language", "%s", install.language.name);
		if (install.flags & HDD_INSTALL_JAIL_SOFTWARE) {
			REVIEW("Download temp location", "%s", HDD_INSTALL_ATA_TEMP);
			REVIEW("Default game launcher", "%s", hddInstallGameName(install.game_launcher));
			REVIEW("Music", "%u MiB", install.music_mb);
			REVIEW("Contents", "%u MiB", install.contents_mb);
			REVIEW("Standalone PS2 Linux", "%s", install.flags & HDD_INSTALL_PS2LINUX ? "On (2 GiB system)" : "Off");
			if (install.flags & HDD_INSTALL_PS2LINUX) REVIEW("PS2 Linux home", "%u MiB", install.linux_home_mb);
			REVIEW("APA future reserve", "%u MiB", install.reserved_mb);
		} else if (kind == HDD_FORMAT_APA_JAIL) REVIEW("Additional APA space", "%u MiB", (unsigned)plan.reserve_mb);
		if (kind == HDD_FORMAT_APA_JAIL) REVIEW("Recovery", "32 MiB");
		if (install.flags & HDD_INSTALL_HOSD) REVIEW("Console HDD boot", "Enable");
#undef REVIEW
		hddInstallLogPauseElapsed(1);
		int confirmed = dashModalConfirmTable("Review HDD format", rows, count, "Continue", 1);
		hddInstallLogPauseElapsed(0);
		if (!confirmed) { hddInstallCleanup(&install); dashHddInstallDebugEnd(&install, -ECANCELED); hddInstallRelease(&install); return; }
	}
	hddInstallLogPauseElapsed(1);
	int confirmed = dashModalConfirm("Are you sure?", "Every partition, game and file on this HDD will be erased. This cannot be undone.", "Format", 1);
	hddInstallLogPauseElapsed(0);
	if (!confirmed) { hddInstallCleanup(&install); dashHddInstallDebugEnd(&install, -ECANCELED); hddInstallRelease(&install); return; }
	j = jobNew(HOP_FORMAT);
	if (!j) { hddInstallCleanup(&install); dashHddInstallDebugEnd(&install, -ENOMEM); hddInstallRelease(&install); return; }
	j->format_plan = plan;
	j->installer = install.flags ? &install : NULL;
	hddInstallPhase(HDD_INSTALL_PHASE_FORMAT);
	hddInstallLog("Starting disk-format RPC service");
	if (hddFormatLoad() < 0) {
		hddJobFree(j);
		hddInstallCleanup(&install);
		dashModalMessage(DI_WARNING, "Format unavailable", "The disk formatting service could not be started. The HDD has not been changed.", NULL);
		dashHddInstallDebugEnd(&install, -EIO); hddInstallRelease(&install); return;
	}
	if (install.flags) hddInstallResumeBegin(&install, &plan, 0);
	/* Release audio file handles before the formatter detaches ATA volumes. */
	dashSoundShutdown();
	if (!runJob(j, "Formatting the HDD", 0)) {
		hddInstallCleanup(&install);
		dashSoundMaintain(); dashBgmStart();
		hddInstallResumeEnd();
		dashHddInstallDebugEnd(&install, -EBUSY); hddInstallRelease(&install); return;
	}
	ret = j->ret;
	began = j->format_started;
	if (began) {
		hddInstallLog("Format completed rc=%d; resetting IOP and reloading HDD", ret);
		/* Discard all APA and BDM caches, including after partial failures.
		 * This is the existing runtime reset path, with PAD/audio recovery. */
		rebootIopAndReloadCoreStackSilent();
		loadHddModules();
	}
	hddJobFree(j);
	format_ok = ret == 0;
	if (ret == 0 && install.flags) {
		hddInstallPhase(HDD_INSTALL_PHASE_DOWNLOAD);
		hddInstallLog("Preparing network and storage after format");
		ret = dashHddInstallPrepareStorage(&install);
		hddInstallLog("Storage preparation rc=%d stage=%s", ret, install.stage);
		if (ret >= 0) ret = runInstallerJob(&install, &plan, HOP_DOWNLOAD_INSTALLER, "Downloading system software");
		if (ret >= 0) ret = runInstallerJob(&install, &plan, HOP_INSTALL_SOFTWARE, "Installing system software");
		if (ret == -ECANCELED) {
			dashModalMessage(DI_INFO, "Installation cancelled",
			                 "Completed downloads and the last checkpoint are kept. Resume from HDD Manager.", NULL);
		} else if (ret < 0) {
			if (!install.error[0]) snprintf(install.error, sizeof(install.error), "Installer error %d.", ret);
			snprintf(body, sizeof(body), "The HDD is formatted, but software installation is incomplete. %s", install.error);
			dashModalMessage(DI_WARNING, "Software installation incomplete", body, install.stage[0] ? install.stage : NULL);
		} else {
			dashToast(DASH_TOAST_OK, "HDD formatted and software installed");
		}
	} else if (ret == 0) {
		hddInstallCleanup(&install);
		dashToast(DASH_TOAST_OK, "HDD formatted");
	}
	hddInstallResumeEnd();
	dashHddInstallDebugEnd(&install, ret);
	hddInstallRelease(&install);
	dashSoundMaintain(); dashBgmStart();
	if (ret < 0 && !format_ok) {
		if (began)
			snprintf(body, sizeof(body), "Formatting failed (error %d). The drive may be partially formatted. Refresh its status before using it.", ret);
		else
			snprintf(body, sizeof(body), "Formatting could not start (error %d). The HDD has not been changed.", ret);
		dashModalMessage(DI_WARNING, "Format failed", body, NULL);
	}
	sel = top = 0;
	top_anim = -1.0f;
	afterChange();
#endif
}

/* Resume is deliberately separate from formatting: no format command is
 * reachable from this action, and reading the cache precedes confirmation. */
static void actResume(void)
{
#ifndef NO_IOP_RESET
	HddInstall install = {0}; HddFormatPlan plan; unsigned sequence;
	HddJob *j; int ret;
	if (console_is_PSX) return;
#ifdef ETH
	if (isFtpServerRunning()) { dashModalMessage(DI_WARNING, "HDD busy", "Stop the FTP server before resuming installation.", NULL); return; }
#endif
	if (!dashWorkerAwaitAll("Preparing installer resume")) return;
	dashSoundShutdown(); releaseMounts();
	if (!loadHddModules()) { dashSoundMaintain(); dashBgmStart(); return; }
	j = jobNew(HOP_RESUME_LOOKUP); if (!j) { dashSoundMaintain(); dashBgmStart(); return; }
	j->installer = &install;
	if (!runJob(j, "Reading installer checkpoint", 0)) { hddInstallRelease(&install); dashSoundMaintain(); dashBgmStart(); return; }
	ret = j->ret; plan = j->format_plan; sequence = j->resume_sequence; hddJobFree(j);
	if (ret < 0) {
		dashModalMessage(DI_WARNING, "Cannot resume installation", "No valid checkpoint matching this drive and cache owner could be read. Installations started with older builds have no resume checkpoint. The HDD has not been formatted.", install.error[0] ? install.error : NULL);
		hddInstallRelease(&install); dashSoundMaintain(); dashBgmStart(); return;
	}
	DashTableRow rows[14]; char values[14][96]; int count = 0;
#define RESUME_ROW(label_, ...) do { snprintf(values[count], sizeof(values[count]), __VA_ARGS__); rows[count].label = label_; rows[count].value = values[count]; count++; } while (0)
	RESUME_ROW("Layout", "%s", install.jail ? "APA-Jail (APA + exFAT)" : "APA");
	RESUME_ROW("Drive capacity", "%u MiB", (unsigned)(plan.sectors / 2048));
	RESUME_ROW("Cache", "%.95s", (install.flags & HDD_INSTALL_JAIL_SOFTWARE) && !install.stage_on_ata ? HDD_INSTALL_PFS_TEMP : install.stage);
	RESUME_ROW("Repository", "%.7s", install.commit);
	RESUME_ROW("Software", "%s", install.flags & HDD_INSTALL_PSBBN ? "PSBBN DP (Experimental), MBR, HOSDMenu, apps" : (install.flags & HDD_INSTALL_APPS) && (install.flags & HDD_INSTALL_HOSD) ? "MBR, HOSDMenu and apps" : install.flags & HDD_INSTALL_HOSD ? "MBR and HOSDMenu" : "WLE-R3Z and R3CONFIGURATOR");
	if (install.flags & HDD_INSTALL_PSBBN) RESUME_ROW("Language", "%s", install.language.name);
	if (install.flags & HDD_INSTALL_JAIL_SOFTWARE) {
		RESUME_ROW("Default game launcher", "%s", hddInstallGameName(install.game_launcher));
		if ((install.flags & HDD_INSTALL_PSBBN) || !(install.flags & HDD_INSTALL_EXISTING))
			RESUME_ROW("Music / Contents", "%u / %u MiB", install.music_mb, install.contents_mb);
		if (!(install.flags & HDD_INSTALL_EXISTING))
			RESUME_ROW("APA future reserve", "%u MiB", install.reserved_mb);
	}
	if (install.flags & (HDD_INSTALL_JAIL_SOFTWARE | HDD_INSTALL_PS2LINUX)) {
		RESUME_ROW("Standalone PS2 Linux", "%s", install.flags & HDD_INSTALL_PS2LINUX ? "On" : "Off");
		if (install.flags & HDD_INSTALL_PS2LINUX) RESUME_ROW("Linux home", "%u MiB", install.linux_home_mb);
	}
	RESUME_ROW("Continue from", "%s", install.committed ? "Finishing cleanup" : install.populated ? "MBR and HDD boot setup" : install.applied ? (install.flags & HDD_INSTALL_PAYLOAD ? "Filesystem population" : "MBR and HDD boot setup") : "Downloads and software setup");
	RESUME_ROW("Formatting", "Keep existing drive layout");
#undef RESUME_ROW
	if (!dashModalConfirmTable("Resume HDD installation", rows, count, "Resume", 0)) {
		hddInstallRelease(&install); dashSoundMaintain(); dashBgmStart(); return;
	}
	dashHddInstallDebugBegin(&install, &plan);
	hddInstallLog("RESUME checkpoint %u; applied=%u populated=%u committed=%u", sequence, install.applied, install.populated, install.committed);
	hddInstallResumeBegin(&install, &plan, sequence);
	if (!install.committed) {
		ret = dashHddInstallPrepareStorage(&install);
		if (ret >= 0) ret = runInstallerJob(&install, &plan, HOP_DOWNLOAD_INSTALLER, "Checking cached installer downloads");
	}
	if (ret >= 0) ret = runInstallerJob(&install, &plan, HOP_INSTALL_SOFTWARE, "Resuming system software installation");
	hddInstallResumeEnd();
	if (ret == -ECANCELED)
		dashModalMessage(DI_INFO, "Installation cancelled",
		                 "Completed downloads and the last checkpoint are kept. Resume from HDD Manager.", NULL);
	else if (ret < 0) dashModalMessage(DI_WARNING, "Installation incomplete", install.error[0] ? install.error : "The installer could not finish. Cached files and the last checkpoint are retained.", install.stage);
	else dashToast(DASH_TOAST_OK, "HDD software installation completed");
	dashHddInstallDebugEnd(&install, ret); hddInstallRelease(&install);
	dashSoundMaintain(); dashBgmStart(); sel = top = 0; top_anim = -1; afterChange();
#else
	dashModalMessage(DI_WARNING, "Not available", "Installer resume requires IOP reset support.", NULL);
#endif
}

static void actStatus(void)
{
	char body[320], detail[48];

	if ((hm.filesystem & HDD_FS_APA) && (hm.filesystem & (HDD_FS_EXFAT | HDD_FS_FAT32)))
		snprintf(body, sizeof(body), "This drive contains APA partitions and %s volumes, a hybrid layout used by APA-Jail. HDD Manager lists APA partitions. Browse FAT/exFAT files in File Browser.",
		         hddFilesystemName(hm.filesystem & ~HDD_FS_APA));
	else if (hm.filesystem == HDD_FS_APA && hm.filesystem_error < 0)
		snprintf(body, sizeof(body), "APA partitions were detected. Checking for additional exFAT/FAT32 volumes failed (error %d). Refresh to try again.", hm.filesystem_error);
	else if (hm.filesystem && hm.filesystem != HDD_FS_APA)
		snprintf(body, sizeof(body), "The internal HDD contains %s volumes. Browse their files in File Browser. HDD Manager manages APA partitions.",
		         hddFilesystemName(hm.filesystem));
	else if (hm.status == 1 && hm.filesystem_error < 0)
		snprintf(body, sizeof(body), "No APA format was found. The filesystem check failed (error %d). Refresh to try again.", hm.filesystem_error);
	else if (hm.status == 1)
		snprintf(body, sizeof(body), "No supported filesystem was identified. The drive may be unformatted, use another format, or contain damaged filesystem metadata.");
	else
		snprintf(body, sizeof(body), "%s", hddStatusInfoText(hm.status));
	snprintf(detail, sizeof(detail), "HDIOC_STATUS %d: %s", hm.status, hddStatusShortText(hm.status));
	dashModalMessage(DI_HDD, "HDD status", body, detail);
}

/* the device holding __Headers/: its driver starts on the UI thread */
static const char *pickHeaderSource(void)
{
	static const char *const devs[] = {
	    "usb:",
#ifdef MMCE
	    "mmce0:",
	    "mmce1:",
#endif
#ifdef UDPFS
	    "udpfs:",
#endif
	};
	DashMenuItem items[4];
	int n = (int)(sizeof(devs) / sizeof(devs[0])), i, r;

	for (i = 0; i < n; i++) {
		items[i].icon = !strncmp(devs[i], "usb", 3) ? DI_USB : !strncmp(devs[i], "udpfs", 5) ? DI_NETWORK_FOLDER : DI_SDCARD;
		items[i].label = devs[i];
		items[i].detail = "__Headers/";
		items[i].disabled = 0;
	}
	r = dashModalMenu("Header source", "Device with a __Headers/<partition>/ folder", items, n, 0);
	if (r < 0)
		return NULL;
	dashDevicesStartForPath(devs[r]);
	return devs[r];
}

static void injectOne(HddPart *p, const char *src)
{
	char body[240];
	HddJob *j;

	snprintf(body, sizeof(body),
	         "Write the APA header of hdd0:%s from %s__Headers/%s/? Required: system.cnf; PS2 titles also icon.sys and list.ico.",
	         p->name, src, p->name);
	if (!dashModalConfirm("Inject header", body, "Inject", 1))
		return;
	j = jobNew(HOP_INJECT);
	if (j == NULL)
		return;
	dashStrCopy(j->a, p->name, sizeof(j->a));
	dashStrCopy(j->b, src, sizeof(j->b));
	if (!runJob(j, "Injecting header", 0))
		return;
	if (j->ret < 0) {
		char d[48];
		snprintf(d, sizeof(d), "error %d", j->ret);
		dashModalMessage(DI_WARNING, "Header not injected", "Check that the header folder has a system.cnf.", d);
	} else if (j->pfs_error < 0)
		dashToast(DASH_TOAST_WARN, "Header injected; copying the PFS files failed");
	else
		dashToast(DASH_TOAST_OK, j->pfs_copied > 0 ? "Header and PFS files injected" : "Header injected");
	hddJobFree(j);
}

static void injectMatching(const char *src, int create_missing)
{
	HddJob *list = jobNew(HOP_LIST_HEADERS);
	int injected = 0, created = 0, skipped = 0, failed = 0, stopped = 0, i;
	char body[240];

	if (list == NULL)
		return;
	dashStrCopy(list->b, src, sizeof(list->b));
	if (!runJob(list, "Reading header folders", 1))
		return;
	if (list->nsources < 0) {
		snprintf(body, sizeof(body), "%s__Headers/ could not be read (error %d).", src, list->nsources);
		dashModalMessage(DI_WARNING, "No header folders", body, NULL);
		hddJobFree(list);
		return;
	}
	if (list->nsources == 0) {
		snprintf(body, sizeof(body), "%s__Headers/ has no usable partition folders (%d invalid).", src, list->invalid);
		dashModalMessage(DI_INFO, "Nothing to inject", body, NULL);
		hddJobFree(list);
		return;
	}
	snprintf(body, sizeof(body), "%d header folder%s in %s__Headers/. Inject them into the matching partitions%s?",
	         list->nsources, list->nsources == 1 ? "" : "s", src, create_missing ? ", creating missing ones" : "");
	if (!dashModalConfirm("Inject headers", body, "Inject", 1)) {
		hddJobFree(list);
		return;
	}
	for (i = 0; i < list->nsources && !stopped; i++) {
		const char *name = list->sources[i].name;
		int idx = findPart(name);
		HddJob *j;

		if (idx >= 0 && hm.parts[idx].type != HP_PFS) {
			skipped++;
			continue;
		}
		if (idx < 0) {
			DashMenuItem items[] = {{DI_PLUS, "Create it", NULL, 0}, {DI_BACK, "Skip it", NULL, 0}, {DI_CLOSE, "Stop", NULL, 0}};
			int r, size;
			if (!create_missing) {
				skipped++;
				continue;
			}
			snprintf(body, sizeof(body), "hdd0:%s does not exist", name);
			r = dashModalMenu("Missing partition", body, items, 3, 0);
			if (r == 1) {
				skipped++;
				continue;
			}
			if (r != 0) {
				stopped = 1;
				break;
			}
			size = pickSizeMenu("Partition size", 8, hm.free_mb < MAX_PART_MB ? (int)hm.free_mb : MAX_PART_MB, 8, SIZE_PARTITION);
			if (size <= 0) {
				stopped = 1;
				break;
			}
			j = jobNew(HOP_CREATE);
			if (j == NULL)
				break;
			dashStrCopy(j->a, name, sizeof(j->a));
			j->size = size;
			if (!runJob(j, "Creating partition", 0)) {
				stopped = 1;
				break;
			}
			if (j->ret <= 0) {
				failed++;
				hddJobFree(j);
				continue;
			}
			hddJobFree(j);
			created++;
			hm.changed = 1;
		}
		j = jobNew(HOP_INJECT);
		if (j == NULL)
			break;
		dashStrCopy(j->a, name, sizeof(j->a));
		dashStrCopy(j->b, src, sizeof(j->b));
		if (!runJob(j, "Injecting headers", 0)) {
			stopped = 1;
			break;
		}
		if (j->ret >= 0)
			injected++;
		else
			failed++;
		hddJobFree(j);
	}
	snprintf(body, sizeof(body), "Injected: %d   Created: %d   Skipped: %d   Failed: %d%s",
	         injected, created, skipped, failed, stopped ? "   (stopped)" : "");
	dashModalMessage(failed ? DI_WARNING : DI_CHECK, "Header injection finished", body,
	                 list->invalid ? "Some header folders were incomplete and were ignored." : NULL);
	hddJobFree(list);
	if (created)
		afterChange();
}

static void actInject(HddPart *p)
{
	DashMenuItem items[] = {
	    {DI_HDD, "This partition", NULL, 0},
	    {DI_VIEW_LIST, "All matching partitions", NULL, 0},
	    {DI_PLUS, "Matching, and create missing ones", NULL, 0}};
	const char *src;
	int r;

	r = dashModalMenu("Inject APA header", p->name, items, 3, 0);
	if (r < 0)
		return;
	src = pickHeaderSource();
	if (src == NULL)
		return;
	if (r == 0)
		injectOne(p, src);
	else
		injectMatching(src, r == 2);
}

static int editorForHeader(char *path)
{
	return dashTextEditor(path);
}

static void actSystemCnf(HddPart *p)
{
	int ret;

	/* raw sector access plus a temporary file: on the UI thread, with
	 * the worker idle; the text is edited in the dashboard Text Editor */
	if (!dashWorkerAwaitAll("Finishing up"))
		return;
	releaseMounts();
	ret = EditHddPartitionHeaderSystemCnf(p->name, editorForHeader);
	if (ret > 0)
		dashToast(DASH_TOAST_OK, "SYSTEM.CNF updated");
	else if (ret == 0)
		dashToast(DASH_TOAST_INFO, "SYSTEM.CNF unchanged");
	else {
		char d[32];
		snprintf(d, sizeof(d), "error %d", ret);
		dashModalMessage(DI_WARNING, "SYSTEM.CNF not saved", "The partition header could not be updated.", d);
	}
}

/* Cache the read-only probe until refresh or an installer/disk action. The
 * selected partition has no bearing on whether the drive can resume. */
static int resumeAvailable(void)
{
#ifndef NO_IOP_RESET
	HddInstall probe = {0};
	HddJob *j;
	int jail = !!(hm.filesystem & (HDD_FS_EXFAT | HDD_FS_FAT32));
	if (console_is_PSX || !hm.present || !hm.formatted) return 0;
#ifdef ETH
	if (isFtpServerRunning()) return 0;
#endif
	if (hm.resume_checked) return hm.resume_available;
	if (!dashWorkerAwaitAll("Checking installer status")) return 0;
#ifndef EXFAT
	if (jail) return 0;
#endif
	j = jobNew(HOP_RESUME_AVAILABLE);
	if (!j) return 0;
	j->installer = &probe; j->nsub = jail;
	if (!runJob(j, "Checking installer status", 0)) return 0;
	int ret = j->ret;
	hddJobFree(j); hddInstallRelease(&probe);
	if (ret == HDD_INSTALL_ATA_TIMEOUT) loadHddModules();
	hm.resume_checked = ret >= 0;
	hm.resume_available = ret > 0;
	return hm.resume_available;
#else
	return 0;
#endif
}

/* Check each time Options opens so software changes take effect. */
static int installedSystemApps(void)
{
    if (!dashWorkerAwaitAll("Checking HDD software")) return 0;
    HddJob *j = jobNew(HOP_SYSTEM_APPS);
    if (!j || !runJob(j, "Checking HDD software", 0)) return 0;
    int installed = j->ret;
    hddJobFree(j);
    return installed;
}

typedef struct
{
	HddPart *part;
	int original_rank;
	int marked;
} HddDateRow;

static uint64_t partitionDateKey(const HddPartitionDate *date)
{
	if (!hddPartitionDateValid(date))
		return 0;
	return ((uint64_t)date->year << 40) | ((uint64_t)date->month << 32) |
	       ((uint64_t)date->day << 24) | ((uint64_t)date->hour << 16) |
	       ((uint64_t)date->minute << 8) | date->second;
}

static int partitionDateRowCmp(const void *a, const void *b)
{
	const HddDateRow *x = a, *y = b;
	uint64_t xdate = partitionDateKey(&x->part->created), ydate = partitionDateKey(&y->part->created);
	if (xdate != ydate)
		return xdate > ydate ? -1 : 1;
	return (x->part->date_sector > y->part->date_sector) - (x->part->date_sector < y->part->date_sector);
}

/* Insert at the gap before target, including the gap after the last row. */
static int partitionDatesDrop(HddDateRow *rows, HddDateRow *scratch, int count, int target)
{
	int i, next = 0, first;
	for (i = 0; i < target; i++)
		if (!rows[i].marked)
			scratch[next++] = rows[i];
	first = next;
	for (i = 0; i < count; i++)
		if (rows[i].marked) {
			scratch[next] = rows[i];
			scratch[next++].marked = 0;
		}
	for (i = target; i < count; i++)
		if (!rows[i].marked)
			scratch[next++] = rows[i];
	memcpy(rows, scratch, count * sizeof(*rows));
	return first;
}

static int partitionDatesEdit(HddDateRow *rows, HddDateRow *scratch, int count)
{
	enum { visible = 10 };
	const float w = 576.0f, h = 356.0f;
	const float x = (DASH_VW - w) * 0.5f, y = (DASH_VH - h) * 0.5f;
	const float ly = y + 72.0f, row_h = DASH_LIST_ROW_H;
	float open = 0.0f, scroll = -1.0f;
	int cursor = 0, marked = 0, carrying = 0, save = 0;
	DashInput in;

	dashInputFlush();
	for (;;) {
		int prev = cursor, wrapped = 0;
		int length = count + carrying;
		float dt, opacity;
		char status[32];
		const char *pick_label;
		DashHint hints[4];

		dashInputPoll(&in);
		if (in.pressed & DASH_IN_UP) {
			wrapped = cursor == 0;
			cursor = wrapped ? length - 1 : cursor - 1;
		}
		if (in.pressed & DASH_IN_DOWN) {
			wrapped |= cursor == length - 1;
			cursor = (cursor + 1) % length;
		}
		if (in.pressed & DASH_IN_LEFT)
			cursor = listPageIndex(cursor, length, visible, -1);
		if (in.pressed & DASH_IN_RIGHT)
			cursor = listPageIndex(cursor, length, visible, 1);
		if (cursor != prev)
			dashSoundPlay(DASH_SND_CURSOR);
		if (in.pressed & DASH_IN_BACK) {
			dashSoundPlay(DASH_SND_CANCEL);
			if (!carrying)
				break;
			carrying = 0;
			if (cursor == count)
				cursor--;
		} else if (!carrying && (in.pressed & DASH_IN_START)) {
			save = 1;
			break;
		} else if (in.pressed & DASH_IN_OK) {
			if (carrying) {
				cursor = partitionDatesDrop(rows, scratch, count, cursor);
				carrying = marked = 0;
				wrapped = 1;
			} else {
				if (!marked) {
					rows[cursor].marked = 1;
					marked = 1;
				}
				carrying = 1;
			}
			dashSoundPlay(DASH_SND_CONFIRM);
		} else if (!carrying && (in.pressed & DASH_IN_FAV)) {
			rows[cursor].marked = !rows[cursor].marked;
			marked += rows[cursor].marked ? 1 : -1;
			wrapped |= cursor == count - 1;
			cursor = (cursor + 1) % count;
			dashSoundPlay(DASH_SND_CURSOR);
		}

		length = count + carrying;
		if (wrapped)
			scroll = -1.0f;
		dt = dashVisualUpdate();
		scroll = listSlideTop(scroll, listCenteredTop(cursor, length, visible), cursor, length, visible,
		                      dashApproach(0.0f, 1.0f, 14.0f * dashAnimSpeed(), dt));
		open = dashApproach(open, 1.0f, 16.0f * dashAnimSpeed(), dt);
		opacity = dashEaseOutCubic(open);
		snprintf(status, sizeof(status), carrying ? "%d to move" : "%d marked", marked);

		dashRenderScene();
		dashModalBackdrop(opacity);
		dashGfxPushAlpha(opacity);
		dashModalPanel(x, y, w, h, opacity);
		dashIcon(DI_CLOCK, x + 24, y + 18, 24, DASH_C_ACCENT);
		dashTextS(x + 58, y + 18, "Partition dates", DASH_FS_LABEL, DASH_C_TEXT);
		dashTextS(x + 58, y + 45, "Newest first", DASH_FS_CAPTION, DASH_C_TEXT3);
		dashTextRight(x + w - 24, y + 22, status, DASH_FS_CAPTION, DASH_C_TEXT2);
		dashGfxScissor(x + 15, ly - 2, w - 30, visible * row_h + 2);
		for (int i = (int)scroll; i < length && i < (int)scroll + visible + 1; i++) {
			float ry = ly + (i - scroll) * row_h;
			if (i == cursor) {
				if (carrying)
					dashRect(x + 22, ry, w - 50, 2.0f, DASH_C_ACCENT);
				else
					dashDrawSelection(x + 18, ry, w - 42, row_h - 2, 6, 1.0f);
			}
			if (i == count) {
				dashTextS(x + 50, ry + 3, "End of list", DASH_FS_SMALL, DASH_C_TEXT3);
				continue;
			}
			DashColor col = rows[i].marked ? DASH_C_OK : dashItemColor(!carrying && i == cursor);
			dashIcon(rows[i].marked ? DI_CHECK : DI_PARTITION, x + 26, ry + 4, 16, col);
			dashTextFit(x + 50, ry + 2, w - 83, rows[i].part->name, DASH_FS_SMALL, col);
		}
		dashGfxScissorReset();
		dashDrawScrollbar(x + w - 14, ly, visible * row_h, scroll, visible, length);
		pick_label = carrying ? "Drop here" : "Pick up";
		hints[0] = (DashHint){dashOkIcon(), NULL, pick_label};
		hints[1] = (DashHint){DI_BTN_SQUARE, NULL, "Mark"};
		hints[2] = (DashHint){dashBackIcon(), NULL, carrying ? "Cancel move" : "Cancel"};
		hints[3] = (DashHint){DI_BTN_START, NULL, "Save"};
		for (int i = 0; i < 4; i++) {
			if (carrying && (i == 1 || i == 3))
				continue;
			float hx = x + 24 + i * 123.0f, hy = y + h - 34;
			hx += dashDrawButton(hx, hy, hints[i].button, NULL) + 4;
			dashTextS(hx, dashButtonTextY(hy, DASH_FS_SMALL), hints[i].label, DASH_FS_SMALL, DASH_C_TEXT2);
		}
		dashGfxPopAlpha();
		dashGfxPresent();
	}
	dashInputFlush();
	return save;
}

/* Step back one second in APA's calendar without relying on time_t or TZ. */
static int partitionDatePrevious(HddPartitionDate *date)
{
	if (date->second) { date->second--; return 1; }
	date->second = 59;
	if (date->minute) { date->minute--; return 1; }
	date->minute = 59;
	if (date->hour) { date->hour--; return 1; }
	date->hour = 23;
	if (date->day > 1) { date->day--; return 1; }
	if (date->month > 1) {
		date->month--;
	} else {
		if (date->year == 1)
			return 0;
		date->month = 12;
		date->year--;
	}
	date->day = hddPartitionDateDays(date->year, date->month);
	return 1;
}

/* Reuse the original date at each rank where possible. Break ties and fill
 * invalid dates so HDD-OSD has a strict newest-first order. */
static int partitionDatesPlan(const HddDateRow *rows, const HddDateRow *original, int count,
                              HddPartitionDateUpdate *updates, int reuse_dates)
{
	HddPartitionDate date = {.day = 2, .month = 1, .year = 2000};
	int changed = 0;
	for (int i = 0; i < count; i++) {
		const HddPart *p = rows[i].part;
		const HddPartitionDate *slot = &original[i].part->created;
		uint64_t slot_key = partitionDateKey(slot);
		if (reuse_dates && slot_key && (!i || slot_key < partitionDateKey(&date)))
			date = *slot;
		else if (i && !partitionDatePrevious(&date))
			return -ERANGE;
		if (partitionDateKey(&date) == partitionDateKey(&p->created))
			continue;
		HddPartitionDateUpdate *update = &updates[changed++];
		update->sector = p->date_sector;
		memcpy(update->id, p->name, sizeof(update->id));
		update->before = p->created;
		date.reserved = p->created.reserved;
		update->after = date;
	}
	return changed;
}

static int partitionDateUpdateCmp(const void *a, const void *b)
{
	const HddPartitionDateUpdate *x = a, *y = b;
	return (x->sector > y->sector) - (x->sector < y->sector);
}

static void actPartitionDates(void)
{
	HddDateRow *rows, *scratch;
	HddJob *j;
	int i, count = 0;

	if (hm.overflow || hm.scan_error < 0) {
		dashModalMessage(DI_WARNING, "Partition dates", "Refresh the HDD and check that the full partition list can be read.", NULL);
		return;
	}
	for (i = 0; i < hm.n; i++)
		count += hm.parts[i].date_sector != 0;
	if (count < 2) {
		dashModalMessage(DI_INFO, "Partition dates", "At least two PP.* partitions are needed to change their order.", NULL);
		return;
	}
	rows = malloc(2 * count * sizeof(*rows));
	if (!rows) {
		dashToast(DASH_TOAST_ERROR, "Out of memory");
		return;
	}
	scratch = rows + count;
	for (int row = 0, n = 0; n < hm.n; n++)
		if (hm.parts[n].date_sector)
			rows[row++] = (HddDateRow){.part = &hm.parts[n]};
	qsort(rows, count, sizeof(*rows), partitionDateRowCmp);
	for (i = 0; i < count; i++)
		rows[i].original_rank = i;
	if (!partitionDatesEdit(rows, scratch, count)) {
		free(rows);
		return;
	}
	int moved = 0;
	for (i = 0; i < count; i++) {
		scratch[rows[i].original_rank] = rows[i];
		moved |= rows[i].original_rank != i;
	}
	if (!moved) {
		free(rows);
		return;
	}

	j = jobNew(HOP_PARTITION_DATES);
	if (j)
		j->date_updates = malloc(count * sizeof(*j->date_updates));
	if (!j || !j->date_updates) {
		if (j) hddJobFree(j);
		free(rows);
		dashToast(DASH_TOAST_ERROR, "Out of memory");
		return;
	}
	j->size = partitionDatesPlan(rows, scratch, count, j->date_updates, 1);
	if (j->size < 0)
		j->size = partitionDatesPlan(rows, scratch, count, j->date_updates, 0);
	free(rows);
	qsort(j->date_updates, j->size, sizeof(*j->date_updates), partitionDateUpdateCmp);
	if (!runJob(j, "Saving partition dates", 0))
		return;
	for (i = 0; i < j->dates_written; i++) {
		const HddPartitionDateUpdate *update = &j->date_updates[i];
		for (int p = 0; p < hm.n; p++)
			if (hm.parts[p].date_sector == update->sector) {
				hm.parts[p].created = update->after;
				break;
			}
	}
	if (j->dates_written)
		hm.changed = 1;
	if (j->ret < 0) {
		char body[152];
		snprintf(body, sizeof(body), "%d of %d date changes confirmed. %s", j->dates_written, j->size,
		         j->ret == -EINPROGRESS ? "Restart the console to recover the APA journal before trying again." :
		         j->ret == -ESTALE ? "Refresh the HDD before trying again." : "The HDD refused a date update.");
		dashModalMessage(DI_WARNING, "Partition dates could not be saved", body, NULL);
	} else {
		dashToast(DASH_TOAST_OK, "Partition dates saved");
	}
	hddJobFree(j);
}

static int runSystemPasswordJob(const HddSystemPasswords *request)
{
	HddJob *j = jobNew(HOP_SYSTEM_PASSWORDS);
	if (!j) return -ENOMEM;
	j->passwords = *request;
	if (!runJob(j, request->repair ? "Repairing APA passwords" : "Checking APA passwords", 0))
		return -EBUSY;
	int result = j->ret;
	hddJobFree(j);
	return result;
}

static void actSystemPasswords(void)
{
	HddSystemPasswords request = {0};
	const char *title = "System partition passwords";
	int result;
#ifdef ETH
	if (isFtpServerRunning()) {
		dashModalMessage(DI_WARNING, "HDD busy", "Stop the FTP server before repairing APA passwords.", NULL);
		return;
	}
#endif
	if (!hm.formatted || hm.status || hm.scan_error || hm.overflow || hm.filesystem_error == -EIO) {
		dashModalMessage(DI_WARNING, title, "Refresh the HDD and check that the full APA partition list can be read.", NULL);
		return;
	}
	for (int i = 0; i < hm.n; i++) {
		const HddPart *part = &hm.parts[i];
		if (part->type != HP_PFS) continue;
		if (!strcmp(part->name, "__net")) request.sector[HDD_PW_NET] = part->main_sector;
		if (!strcmp(part->name, "__system")) request.sector[HDD_PW_SYSTEM] = part->main_sector;
	}
	if (!request.sector[HDD_PW_NET] || !request.sector[HDD_PW_SYSTEM] ||
	    request.sector[HDD_PW_NET] == UINT32_MAX || request.sector[HDD_PW_SYSTEM] == UINT32_MAX) {
		dashModalMessage(DI_WARNING, title, "Repair requires both __net and __system as PFS partitions.", NULL);
		return;
	}
	if (!dashWorkerAwaitAll("Preparing HDD")) return;
	result = runSystemPasswordJob(&request);
	if (result == 0) {
		dashModalMessage(DI_CHECK, title, "Both __net and __system already have the expected passwords.", NULL);
		return;
	}
	if (result > 0) {
		request.repair = result;
		DashTableRow rows[] = {
			{"__net", result & (1 << HDD_PW_NET) ? "Set missing passwords" : "Already correct"},
			{"__system", result & (1 << HDD_PW_SYSTEM) ? "Set missing passwords" : "Already correct"},
			{"Changes", "APA headers only. Files are kept."}
		};
		if (!dashModalConfirmTable("Repair APA passwords?", rows, 3, "Repair", 1)) return;
		result = runSystemPasswordJob(&request);
		if (!result) {
			dashModalMessage(DI_CHECK, title, "Repaired and verified the APA passwords. No partitions were formatted.", NULL);
			return;
		}
	}
	char detail[48];
	snprintf(detail, sizeof(detail), "HDD error %d", result);
	dashModalMessage(DI_WARNING, title,
	    result == -EEXIST ? "A password differs from the expected value. Both partitions were left unchanged." :
	    result == -EBUSY ? "Close any open files or VMCs on __net and __system, then try again." :
	    result == -ESTALE ? "The partition headers changed. Refresh the HDD before trying again." :
	    result == -EINPROGRESS ? "The write failed. Restart the console for APA journal recovery before using the HDD." :
	    "Could not verify the system partition passwords.", detail);
}

static int runBootFlagJob(int op, int *result)
{
	if (!dashWorkerAwaitAll("Preparing console HDD boot")) return 0;
	loadCdModules();
	HddJob *j = jobNew(op);
	if (j == NULL || !runJob(j, "Checking console HDD boot flag", 0)) return 0;
	*result = j->ret;
	hddJobFree(j);
	return 1;
}

static void actEnableBootFlag(void)
{
	int ret;

	if (!runBootFlagJob(HOP_ENABLE_BOOT_FLAG, &ret)) return;
	if (ret == HDD_BOOT_ALREADY_ENABLED)
		dashModalMessage(DI_CHECK, "Already enabled!", "The console HDD boot flag is already enabled.", NULL);
	else if (ret == HDD_BOOT_ENABLED)
		dashModalMessage(DI_CHECK, "HDD boot is enabled", "The console HDD boot flag was enabled and verified.", NULL);
	else {
		char body[96];
		snprintf(body, sizeof(body), "Could not enable or verify the console HDD boot flag (error %d).", ret);
		dashModalMessage(DI_WARNING, "HDD boot flag could not be verified", body, NULL);
	}
}

#if defined(ETH) && defined(WLE_NATIVE_HTTPS) && defined(EXFAT)
static int runUpdateJob(HddInstall *in, int op, const char *title)
{
    HddJob *j = jobNew(op);
    if (!j) return -ENOMEM;
    j->installer = in;
    hddInstallStatus(title, 0, 0);
    hddInstallRecoveryBegin();
    int completed = runJob(j, title, 0);
    int fault = hddInstallRecoveryFault(), reset = hddInstallRecoveryWasReset();
    hddInstallRecoveryEnd();
    if (!completed) return -EBUSY;
    int ret = j->ret;
    hddJobFree(j);
    if (fault) {
        if ((!reset && !resetInstallerIopTransport()) || !reloadInstallerCoreAfterReset() || !loadHddModules())
            dashHddInstallRecoveryFailed();
        return HDD_INSTALL_ATA_TIMEOUT;
    }
    return ret;
}

static void actUpdatePsbbn(void)
{
    HddInstall *in = calloc(1, sizeof(*in));
    if (!in) return;
    in->jail = in->stage_on_ata = 1;
    in->flags = HDD_INSTALL_PSBBN | HDD_INSTALL_HOSD;
    dashHddInstallDebugBegin(in, NULL);
    int log_open = hddInstallLogEnabled();
    int ret = runUpdateJob(in, HOP_UPDATE_READ, "Reading PSBBN installation");
    if (ret >= 0 && in->update_pending) {
        int rebuilding = in->update_rebuild;
        ret = dashHddInstallPrepareExtraction(in);
        if (ret >= 0) ret = runUpdateJob(in, HOP_UPDATE_APPLY, "Resuming PSBBN filesystem update");
        if (rebuilding) goto report;
    }
    if (ret >= 0 && !in->language.code[0]) {
        dashModalMessage(DI_INFO, "Confirm installed language",
                         "This installation has no saved PSBBN language. Select the language it uses now.", NULL);
        int prepared = dashHddInstallPrepare(in);
        if (prepared <= 0) {
            dashHddInstallDebugEnd(in, prepared < 0 ? prepared : -EIO);
            goto done;
        }
    } else if (ret >= 0) {
        hddInstallLog("Preparing the network for update checks");
        dashHttpsCaPath(in->ca_path, sizeof(in->ca_path));
        ret = hddInstallLoadCa(in);
        if (ret >= 0 && !dashPrepareHttpsNetwork()) {
            snprintf(in->error, sizeof(in->error), "%s", dashboardIpNetworkError());
            ret = -EIO;
        }
    }
    if (ret >= 0 && !loadHddModules()) ret = -ENODEV;
    if (ret >= 0) ret = runUpdateJob(in, HOP_UPDATE_DOWNLOAD, "Checking for PSBBN DP updates");
    if (ret >= 0 && in->update_assets) {
        if (in->update_assets & (HDD_INSTALL_UPDATE_ARCHIVES | (1u << HI_MBR)))
            ret = dashHddInstallPrepareExtraction(in);
        if (ret >= 0) ret = runUpdateJob(in, HOP_UPDATE_APPLY, "Updating PS2 system software");
    }
report:
    if (log_open) {
        dashHddInstallDebugEnd(in, ret);
    } else if (ret >= 0 && in->update_done) {
        char components[72];
        snprintf(components, sizeof(components), "%s%s%s",
                 in->update_done & HDD_INSTALL_UPDATE_ARCHIVES ? "PSBBN DP\n" : "",
                 in->update_done & (1u << HI_HOSD) ? "HOSDMenu\n" : "",
                 in->update_done & (1u << HI_MBR) ? "OSDMenu MBR" : "");
        dashModalMessage(DI_CHECK, "System software updated", components, NULL);
    } else if (ret >= 0) {
        dashToast(DASH_TOAST_OK, "PS2 system software is up to date");
    } else {
        char error[128];
        snprintf(error, sizeof(error), "The update could not finish (error %d).", ret);
        dashModalMessage(DI_WARNING, "PSBBN DP update incomplete", in->error[0] ? in->error : error,
                         in->update_done ? "Some components were already installed. Run the update again to finish." : NULL);
    }
done:
    hddInstallRelease(in);
    free(in);
    dashSoundMaintain();
    dashBgmStart();
}
#endif

static int backupDestination(const char *path)
{
	if ((!strncmp(path, "host", 4) || !strncmp(path, "udpfs", 5)) && !setting->HOSTwrite)
		return 0;
	return hddBackupDevice(path);
}

#ifdef UDPFS
static int partitionUdpfsReady(void)
{
	int ready = dashDevicesEnsureUdpfs();
	if (ready < 0) return 0;
	/* A network reset also unloaded APA/PFS. Restore the HDD even if the
	 * server is still offline, before any post-restore partition scan. */
	dashDevicesStartForPath("hdd0:");
	return ready && dashDevicePathReady("udpfs:") && dashDevicePathReady("hdd0:");
}
#endif

/* Keep the user-facing path, including the selected filename, separate
 * from the driver path. The popup owns progress, so omit the activity pill. */
static int runPartitionJob(HddJob *j, int action, const char *path)
{
	char title[64];
#ifdef UDPFS
	/* The server may have disappeared during the confirmation dialog. */
	if ((action == HDD_BACKUP_SAVE || action == HDD_BACKUP_RESTORE) &&
	    !strncmp(path, "udpfs:", 6) && !partitionUdpfsReady()) {
		hddJobFree(j);
		dashModalMessage(DI_WARNING, "Transfer unavailable", "Check the UDPFS server and internal HDD, then try again.", path);
		return 0;
	}
#endif
	j->size = action;
	if (action == HDD_BACKUP_ESTIMATE)
		dashStrCopy(title, "Estimating backup size", sizeof(title));
	else if (action == HDD_BACKUP_VERIFY)
		dashStrCopy(title, "Verifying backup", sizeof(title));
	else
		snprintf(title, sizeof(title), "%s: %s", action == HDD_BACKUP_SAVE ? "Backing up" : "Restoring",
		         j->backup.name);
	int id = dashWorkerSubmit("Preparing...", 0, hddJobRun, hddJobDone, j);
	if (id < 0) {
		dashToast(DASH_TOAST_WARN, "Busy, try again in a moment");
		hddJobFree(j);
		return 0;
	}
	/* A fast estimate can finish before the default delayed overlay opens. */
	if (action != HDD_BACKUP_ESTIMATE)
		dashLoadingPartitionBegin(title, path, action == HDD_BACKUP_SAVE);
	int complete = dashWorkerAwait(id, title, 0);
	if (action != HDD_BACKUP_ESTIMATE) dashLoadingEnd();
	if (!complete) j->abandoned = 1;
	return complete;
}

static void actBackup(HddPart *part)
{
	const int save = part != NULL;
	const char *title = save ? "Backup partition" : "Restore partition";
	char path[MAX_PATH], folder[MAX_PATH], size[64], detail[96];
#ifdef ETH
	if (isFtpServerRunning()) {
		dashModalMessage(DI_WARNING, "HDD busy", "Stop the FTP server before transferring a partition.", NULL);
		return;
	}
#endif
	if (hm.status || hm.scan_error || hm.overflow || (part && (!part->main_sector ||
	    part->main_sector == UINT32_MAX || !pfsBackupNameValid(part->name)))) {
		dashModalMessage(DI_WARNING, title, "Check the APA layout and refresh the partition list.", NULL);
		return;
	}
	if (!dashWorkerAwaitAll("Preparing HDD")) return;
	if (save) {
		char file[96];
		if (!dashPickFolderFiltered("Choose backup folder", backupDestination, folder, sizeof(folder))) return;
		snprintf(file, sizeof(file), "%s", part->name);
		for (char *p = file; *p; p++) if (strchr("*?\"<>|", *p)) *p = '_';
		if (!dashModalFilename("Backup name (.BIN)", file, sizeof(file) - 1, folder)) return;
		if (!*file || !strcmp(file, ".") || !strcmp(file, "..") || strpbrk(file, "\\/:*?\"<>|") ||
		    snprintf(path, sizeof(path), "%s%s%s", folder, file, genCmpFileExt(file, "BIN") ? "" : ".BIN") >= 496) {
			dashModalMessage(DI_WARNING, title, "Choose a shorter, valid file name.", NULL);
			return;
		}
	} else if (!dashPickFileFiltered("Choose a PFS partition backup", "BIN", hddBackupDevice, path, sizeof(path))) return;

	if (!dashWorkerAwaitAll("Preparing storage")) return;
	if (!(save ? backupDestination(path) : hddBackupDevice(path)) ||
#ifdef UDPFS
	    (!strncmp(path, "udpfs:", 6) && !partitionUdpfsReady()) ||
#endif
	    prepareTransferDeviceStacks(path, "hdd0:/") < 0 || !isPathDeviceStackLoaded(path) ||
	    !isPathDeviceStackLoaded("hdd0:")) {
		dashModalMessage(DI_WARNING, title, "The selected device and internal HDD must both be available.", NULL);
		return;
	}
	HddJob *j = jobNew(HOP_BACKUP);
	if (!j) { dashToast(DASH_TOAST_WARN, "Not enough memory"); return; }
	if (genFixPath(path, j->source_dir) < 0 || !hddBackupDevice(j->source_dir) ||
	    !isPathDeviceStackLoaded("hdd0:")) {
		hddJobFree(j);
		dashModalMessage(DI_WARNING, title, "Could not open the selected device.", NULL);
		return;
	}
	if (save) {
		dashStrCopy(j->backup.name, part->name, sizeof(j->backup.name));
		j->backup.source_lba = part->main_sector;
		if (part->raw_mb >= 4096 && strncmp(path, "host", 4) && strncmp(path, "udpfs", 5) &&
		    strncmp(path, "mmce", 4))
			j->backup.large = hddBackupExfat(j->source_dir);
		if (!runPartitionJob(j, HDD_BACKUP_ESTIMATE, path)) return;
		if (j->ret >= 0) {
			char used[32], estimate[32];
			hddBackupFormatSize(size, sizeof(size), (uint64_t)j->backup.mib << 20);
			hddBackupFormatSize(used, sizeof(used), j->backup.used);
			hddBackupFormatSize(estimate, sizeof(estimate), j->backup.bytes);
			DashTableRow rows[] = {{"Partition", j->backup.name}, {"Capacity", size},
			                       {"Used space", used}, {"Est. backup size", estimate}, {"Save to", path}};
			if (!dashModalConfirmTable(title, rows, 5, "Back up", 0)) {
				hddJobFree(j);
				return;
			}
			if (!runPartitionJob(j, HDD_BACKUP_SAVE, path)) return;
		}
	} else {
		if (!runPartitionJob(j, HDD_BACKUP_VERIFY, path)) return;
		if (j->ret >= 0) {
			snprintf(size, sizeof(size), "%u MiB in %u extent%s", j->backup.mib, j->backup.slices,
			         j->backup.slices == 1 ? "" : "s");
			DashTableRow rows[] = {{"Backup", path}, {"New partition", j->backup.name}, {"HDD space", size}};
			if (!dashModalConfirmTable("Restore to the internal HDD?", rows, 3, "Restore", 1)) {
				hddJobFree(j);
				return;
			}
			if (!runPartitionJob(j, HDD_BACKUP_RESTORE, path)) return;
		}
	}
	int ret = j->ret;
	if (ret < 0) {
		const char *connection = NULL;
#ifdef UDPFS
		/* The worker has closed the archive and APA handles and attempted
		 * cleanup. Recover the drivers, never replay a partially written job. */
		if (!strncmp(path, "udpfs:", 6) && ret != -EINPROGRESS) {
			unsigned int generation = getIopResetGeneration();
			if (!partitionUdpfsReady())
				connection = "Check the UDPFS server and internal HDD, then try again.";
			else if (generation != getIopResetGeneration())
				connection = "UDPFS reconnected. Start the transfer again.";
		}
#endif
		snprintf(detail, sizeof(detail), "Error %d", ret);
		if (j->backup.cleanup < 0 && !save)
			snprintf(detail, sizeof(detail), "Incomplete partition: %s", j->backup.pending);
		else if (j->backup.cleanup < 0)
			dashStrCopy(detail, "An incomplete backup file may remain.", sizeof(detail));
		dashModalMessage(DI_WARNING, save ? "Backup failed" : "Restore failed",
		    connection ? connection :
		    ret == -EINPROGRESS ? "Restart the console for APA journal recovery before using the HDD." :
		    ret == -EEXIST ? (save ? "A file with that name already exists. Choose another name." :
		                     "The partition already exists. Restore never replaces an existing partition.") :
		    ret == -EFBIG ? (save ? "The backup exceeds the FAT32 limit. Use a verified exFAT volume or network share." :
		                    "An extent is too large for this HDD.") :
		    ret == -ENOSPC ? "There is not enough space for this transfer." :
		    ret == -EBUSY ? "Close open files or VMCs on the partition and try again." :
		    ret == -EINVAL ? (save ? "Check the PFS filesystem and its journal before backing up." :
		                      "The backup is invalid, incomplete or has changed.") :
		    j->backup.cleanup < 0 ? "Transfer failed. Check for incomplete data." :
		    "Check the storage devices and try again.", detail);
	} else {
		hddBackupFormatSize(size, sizeof(size), j->backup.bytes);
		snprintf(detail, sizeof(detail), "Backup size: %s", size);
		dashModalMessage(DI_CHECK, save ? "Partition backup complete" : "Partition restored",
		                 save ? path : j->backup.name, detail);
	}
	if (j->backup.changed && ret != -EINPROGRESS) {
		if (isPathDeviceStackLoaded("hdd0:")) afterChange();
		else {
			hm.changed = 1;
			hm.scan_error = -ENODEV;
			invalidatePartitionCaches();
		}
	}
	hddJobFree(j);
}

static void partitionMenu(void)
{
	HddPart *p = (hm.n > 0 && sel < hm.n) ? &hm.parts[sel] : NULL;
	DashMenuItem items[20];
	int ids[20], n = 0, r, has_cnf = 0;
	int system = (p == NULL || p->type == HP_SYSTEM);
	int reserved = (p != NULL && !strncmp(p->name, "__", 2));
	int installed = hm.formatted ? installedSystemApps() : 0;
	enum {
		A_CREATE,
		A_REMOVE,
		A_RENAME,
		A_RENAME_GAME,
		A_INJECT,
		A_SYSCNF,
		A_STATUS,
		A_REFRESH,
		A_FORMAT,
		A_RESUME,
		A_INSTALL_APP,
		A_CREATE_GAME_MINI,
		A_VISIBILITY,
		A_ENABLE_BOOT_FLAG,
		A_PARTITION_DATES,
		A_SYSTEM_PASSWORDS,
		A_BACKUP,
		A_RESTORE,
		A_UPDATE_PSBBN
	};

	if (p != NULL && !system && dashWorkerAwaitAll("Finishing up"))
		has_cnf = (HddPartitionHeaderSystemCnfExists(p->name) > 0);
#define ADD(ic, lab, det, dis, id) \
	(items[n].icon = (ic), items[n].label = (lab), items[n].detail = (det), items[n].disabled = (dis), ids[n++] = (id))
	if (hm.formatted)
		ADD(DI_PLUS, "Create partition...", NULL, 0, A_CREATE);
	if (p != NULL) {
		ADD(DI_CLOSE, "Remove partition...", reserved ? "system" : NULL, system || reserved, A_REMOVE);
		ADD(DI_EDIT, "Rename partition...", NULL, system || reserved, A_RENAME);
		if (p->type == HP_PFS && !reserved && (installed & HDD_MENU_HOSDMENU))
			ADD(partitionHidden(p->name) ? DI_SHOW : DI_HIDE, partitionHidden(p->name) ? "Show in HOSDMenu HDD Browser" : "Hide in HOSDMenu HDD Browser", NULL, 0, A_VISIBILITY);
	}
#if defined(ETH) && defined(WLE_NATIVE_HTTPS) && defined(EXFAT)
	if (!console_is_PSX && (hm.filesystem & (HDD_FS_EXFAT | HDD_FS_FAT32)) &&
	    (installed & HDD_MENU_PSBBN_DP))
		ADD(DI_ARCHIVE_EXTRACT, "Install apps from PSU...", "8 MiB launcher; Internet required", 0, A_INSTALL_APP);
#endif
	if (installed & (HDD_MENU_HOSDMENU | HDD_MENU_PSBBN_DP))
		ADD(DI_CDVD_RIPPER, "Create game mini partitions...", "8 MiB launcher per game", 0, A_CREATE_GAME_MINI);
	if (hm.formatted)
		ADD(DI_CLOCK, "Partition dates...", NULL, 0, A_PARTITION_DATES);
#if defined(ETH) && defined(WLE_NATIVE_HTTPS) && defined(EXFAT)
	if (!console_is_PSX && (hm.filesystem & (HDD_FS_APA | HDD_FS_EXFAT)) == (HDD_FS_APA | HDD_FS_EXFAT) &&
	    (installed & (HDD_MENU_PSBBN_DP | HDD_MENU_PSBBN_REBUILD)))
		ADD(DI_UPDATE, "Update PSBBN DP...", NULL, 0, A_UPDATE_PSBBN);
#endif
	if (p != NULL) {
		if (p->type == HP_HDL)
			ADD(DI_DISC, "Rename game...", NULL, 0, A_RENAME_GAME);
		ADD(DI_INJECT_APA_HEADER, "Inject APA header...", NULL, p->type != HP_PFS, A_INJECT);
	}
	if (hm.formatted)
		ADD(DI_REPAIR_APA_PASSWORDS, "Repair APA passwords...", NULL, 0, A_SYSTEM_PASSWORDS);
	if (hm.formatted) {
		ADD(DI_BACKUP_PARTITION, "Backup partition...", NULL, !p || p->type != HP_PFS, A_BACKUP);
		ADD(DI_RESTORE_PARTITION, "Restore partition...", NULL, 0, A_RESTORE);
	}
	if (has_cnf)
		ADD(DI_SETTINGS, "Edit SYSTEM.CNF...", NULL, 0, A_SYSCNF);
	ADD(DI_INFO, "HDD status", hm.filesystem ? hddFilesystemName(hm.filesystem) : hddStatusShortText(hm.status), 0, A_STATUS);
	ADD(DI_REFRESH, "Refresh", NULL, 0, A_REFRESH);
	if (!console_is_PSX && hm.present)
		ADD(DI_WARNING, "Format HDD...", NULL, 0, A_FORMAT);
#if defined(DVRP) && !defined(NO_IOP_RESET)
	if (console_is_PSX && hm.present)
		ADD(DI_WARNING, "Format HDD...", "PSX / DVR", 0, A_FORMAT);
#endif
	if (!console_is_PSX && p && p->type == HP_SYSTEM && !strcmp(p->name, "__mbr")) {
		int ret;
		int enabled = runBootFlagJob(HOP_READ_BOOT_FLAG, &ret) && ret > 0;
		ADD(enabled ? DI_BOOT_FLAG_ENABLED : DI_BOOT_FLAG,
		    enabled ? "HDD boot flag enabled..." : "Enable HDD boot flag...", NULL, enabled, A_ENABLE_BOOT_FLAG);
	}
	if (resumeAvailable())
		ADD(DI_REFRESH, "Resume installation...", NULL, 0, A_RESUME);
#undef ADD
	r = dashModalMenu("HDD Manager", p ? p->name : "hdd0:", items, n, 0);
	if (r < 0)
		return;
	switch (ids[r]) {
		case A_INSTALL_APP:
			dashHddInstallApp(NULL);
			afterChange();
			break;
		case A_CREATE_GAME_MINI: {
			int changed = dashGameMiniPicker();
			/* Browsing other devices can reset the HDD stack. */
			dashDevicesStartForPath("hdd0:");
			if (changed)
				afterChange();
			break;
		}
		case A_CREATE:
			actCreate();
			break;
		case A_REMOVE:
			actRemove(p);
			break;
		case A_VISIBILITY:
			actVisibility(p);
			break;
		case A_RENAME:
			actRename(p);
			break;
		case A_RENAME_GAME:
			actRenameGame(p);
			break;
#if defined(ETH) && defined(WLE_NATIVE_HTTPS) && defined(EXFAT)
		case A_UPDATE_PSBBN:
			actUpdatePsbbn();
			break;
#endif
		case A_BACKUP:
		case A_RESTORE:
			actBackup(ids[r] == A_BACKUP ? p : NULL);
			dashDevicesStartForPath("hdd0:");
			break;
		case A_SYSTEM_PASSWORDS:
			actSystemPasswords();
			break;
		case A_PARTITION_DATES:
			actPartitionDates();
			break;
		case A_INJECT:
			actInject(p);
			break;
		case A_SYSCNF:
			actSystemCnf(p);
			break;
		case A_STATUS:
			actStatus();
			break;
		case A_REFRESH:
			scan();
			break;
		case A_ENABLE_BOOT_FLAG:
			actEnableBootFlag();
			break;
		case A_RESUME:
			actResume();
			break;
		case A_FORMAT:
			actFormat();
			break;
	}
}

//--------------------------------------------------------------
// Drawing
//--------------------------------------------------------------
#define LIST_X 40.0f
#define LIST_Y 108.0f
#define LIST_W 300.0f
#define ROW_H 26.0f
#define ROWS ((int)((DASH_PANE_B - LIST_Y + 3.0f) / ROW_H))
#define DET_X 356.0f
#define DET_W 244.0f

static const char *typeName(const HddPart *p)
{
	switch (p->type) {
		case HP_PFS:
			return "PFS partition";
		case HP_HDL:
			return "HDL game";
		case HP_SYSTEM:
			return "System";
	}
	return "Not accessible";
}

static int typeIcon(const HddPart *p)
{
	switch (p->type) {
		case HP_PFS:
			return DI_PARTITION;
		case HP_HDL:
			return DI_DISC;
		case HP_SYSTEM:
			return DI_CHIP;
	}
	return DI_WARNING;
}

/* HDL partitions are named "PP.<startup ID>..<TITLE>" (older hdl_dump:
 * "PP.HDL.<TITLE>"). Returns the offset of the title part, or 0. */
static int hdlTitleOffset(const char *name)
{
	const char *t;

	if (strncmp(name, "PP.", 3))
		return 0;
	t = strstr(name + 3, "..");
	if (t != NULL && t[2])
		return (int)(t + 2 - name);
	if (!strncmp(name + 3, "HDL.", 4) && name[7])
		return 7;
	return 0;
}

/* Match the Applications list: scroll the selected row and details together,
 * hold each end for three seconds, then restart at the beginning. */
static float partNameScrollProgress(const HddPart *p, float age)
{
	const float dwell = 3.0f, speed = 34.0f;
	float travel, extra, move_time, phase, progress;

	if (p == NULL)
		return 0.0f;
	travel = dashTextWidth(p->name, DASH_FS_SMALL) - (LIST_W - 110);
	extra = dashTextWidth(p->name, DASH_FS_LABEL) - (DET_W - 32);
	if (extra > travel)
		travel = extra;
	if (travel <= 0.0f)
		return 0.0f;
	move_time = travel / speed;
	if (move_time < 0.35f)
		move_time = 0.35f;
	phase = fmodf(age < 0.0f ? 0.0f : age, dwell * 2.0f + move_time);
	progress = dashClampf((phase - dwell) / move_time, 0.0f, 1.0f);
	return progress * progress * (3.0f - 2.0f * progress);
}

/* The raw APA name (classic browsing, no HDL lookups) with its game-title
 * part highlighted: the ID prefix is dimmed and gives way to the title.
 * Selected names scroll in full; idle rows keep the title visible. */
static void drawPartName(float x, float y, float maxw, const char *name, DashColor col, int selected, float scroll)
{
	char prefix[40];
	int off = hdlTitleOffset(name);
	float tw, pw;

	if (selected) {
		tw = dashTextWidth(name, DASH_FS_SMALL);
		pw = tw > maxw ? (tw - maxw) * dashClampf(scroll, 0.0f, 1.0f) : 0.0f;
		dashGfxScissorPush(x, y - 2.0f, maxw, dashTextLineH(DASH_FS_SMALL) + 4.0f);
		x -= pw;
		if (off > 0 && off < (int)sizeof(prefix)) {
			memcpy(prefix, name, off);
			prefix[off] = '\0';
			x = dashTextS(x, y, prefix, DASH_FS_SMALL, dashColorA(col, 0.5f));
			name += off;
		}
		dashTextS(x, y, name, DASH_FS_SMALL, col);
		dashGfxScissorPop();
		return;
	}
	if (off <= 0 || off >= (int)sizeof(prefix)) {
		dashTextFit(x, y, maxw, name, DASH_FS_SMALL, col);
		return;
	}
	memcpy(prefix, name, off);
	prefix[off] = '\0';
	tw = dashTextWidth(name + off, DASH_FS_SMALL);
	if (tw > maxw * 0.65f)
		tw = maxw * 0.65f;
	pw = maxw - tw;
	if (pw > dashTextWidth(prefix, DASH_FS_SMALL))
		pw = dashTextWidth(prefix, DASH_FS_SMALL);
	x = dashTextFit(x, y, pw, prefix, DASH_FS_SMALL, dashColorA(col, 0.5f));
	dashTextFit(x, y, maxw - pw, name + off, DASH_FS_SMALL, col);
}

static void fmtMB(char *out, int size, u32 mb)
{
	if (mb >= 1024)
		snprintf(out, size, "%.1f GB", mb / 1024.0f);
	else
		snprintf(out, size, "%u MB", mb);
}

static void usageBar(float x, float y, float w, u32 used, u32 total, DashColor c)
{
	float k = (total > 0) ? (float)used / (float)total : 0.0f;

	if (k > 1.0f)
		k = 1.0f;
	dashPanel(x, y, w, 10, 5, dashColorA(DASH_C_TEXT3, 0.3f));
	if (k > 0.0f)
		dashPanel(x, y, w * k < 10 ? 10 : w * k, 10, 5, c);
}

static void drawDetails(float scroll)
{
	float x = DET_X, y = LIST_Y - 6, w = DET_W, h = DASH_PANE_B - y;
	char a[48], b[48], line[128];
	HddPart *p;

	dashDrawCard(x, y, w, h, 16);
	if (hm.n == 0 || sel >= hm.n) {
		if (hm.filesystem && !hm.formatted)
			snprintf(line, sizeof(line), "%s volumes are accessed in File Browser. HDD Manager manages APA partitions.", hddFilesystemName(hm.filesystem));
		else
			snprintf(line, sizeof(line), "%s", hm.formatted ? "No APA partitions." : "No APA partition list is available.");
		dashTextWrap(x + 16, y + 20, w - 32, 4, line, DASH_FS_SMALL, DASH_C_TEXT2, 19);
		return;
	}
	p = &hm.parts[sel];
	dashIcon(typeIcon(p), x + w * 0.5f - 24, y + 16, 48, DASH_C_TEXT);
	/* APA names can be 32 characters (e.g. PP.SLUS-...); unrestricted
	 * centered text overflowed the 244px details card on 4:3 TVs. */
	dashTextScrollProgress(x + 16, y + 72, w - 32, p->name, DASH_FS_LABEL, DASH_C_TEXT, scroll);
	dashTextFit(x + 16, y + 98, w - 32, typeName(p), DASH_FS_SMALL, DASH_C_ACCENT);
	fmtMB(a, sizeof(a), p->raw_mb);
	snprintf(line, sizeof(line), "Size on disk: %s", a);
	dashTextFit(x + 16, y + 122, w - 32, line, DASH_FS_SMALL, DASH_C_TEXT2);
	y += 150;
	if (p->type == HP_PFS) {
		if (p->pfs_state == 1) {
			u32 used = p->pfs_total > p->pfs_free ? p->pfs_total - p->pfs_free : 0;
			fmtMB(a, sizeof(a), used);
			fmtMB(b, sizeof(b), p->pfs_free);
			usageBar(x + 20, y, w - 40, used, p->pfs_total, DASH_C_ACCENT);
			snprintf(line, sizeof(line), "%s used, %s free", a, b);
			dashTextFit(x + 16, y + 18, w - 32, line, DASH_FS_CAPTION, DASH_C_TEXT2);
		} else if (p->pfs_state == -1) {
			snprintf(line, sizeof(line), "Usage unavailable (error %d)", p->pfs_error);
			dashTextFit(x + 16, y, w - 32, line, DASH_FS_CAPTION, DASH_C_WARM);
		} else {
			dashGfxBlend(DASH_BLEND_ADD);
			dashDrawSpinner(x + w * 0.5f - 60, y + 8, 6, DASH_C_ACCENT);
			dashGfxBlend(DASH_BLEND_NORMAL);
			dashText(x + w * 0.5f - 46, y, "Reading usage...", DASH_FS_CAPTION, DASH_C_TEXT3);
		}
	} else if (p->type == HP_HDL) {
		if (p->hdl_state == 1) {
			dashTextWrap(x + 16, y, w - 32, 2, p->game.Name, DASH_FS_SMALL, DASH_C_TEXT, 18);
			snprintf(line, sizeof(line), "%s  |  %s", p->game.Startup, p->game.Is_Dvd ? "DVD" : "CD");
			dashTextFit(x + 16, y + 44, w - 32, line, DASH_FS_CAPTION, DASH_C_TEXT2);
		} else if (p->hdl_state == -1)
			dashTextFit(x + 16, y, w - 32, "Game information unavailable", DASH_FS_CAPTION, DASH_C_TEXT3);
	} else if (p->type == HP_SYSTEM)
		dashTextWrap(x + 16, y, w - 32, 3, "Reserved for the system. It cannot be changed.", DASH_FS_CAPTION, DASH_C_TEXT3, 17);
	else
		dashTextWrap(x + 16, y, w - 32, 3, "Not a PFS or HDL partition; Launchstation cannot open it.", DASH_FS_CAPTION, DASH_C_TEXT3, 17);
}

static void hddScene(void)
{
	char a[32], b[32], c[32], line[160];
	int i;
	const HddPart *selected = (hm.n > 0 && sel < hm.n) ? &hm.parts[sel] : NULL;
	float scroll = partNameScrollProgress(selected, dashUiFocusAge());
	float title_right;

	dashGfxBeginFrame();
	dashBgDraw();
	dashIcon(DI_HDD_MANAGER, 40, 20, 24, DASH_C_ACCENT);
	title_right = dashTextS(72, 20, "HDD Manager", DASH_FS_TITLE, DASH_C_TEXT);
	if (hm.filesystem)
		snprintf(line, sizeof(line), "Format: %s%s", hddFilesystemName(hm.filesystem), hm.filesystem_error < 0 ? " + ?" : "");
	else
		snprintf(line, sizeof(line), "Status: %s", hddStatusShortText(hm.status));
	{
		float width = dashTextWidth(line, DASH_FS_SMALL);
		float available = DASH_SAFE_R - title_right - 16;

		if (width > available)
			width = available;
		if (width > 0)
			dashTextFit(DASH_SAFE_R - width, 26, width, line, DASH_FS_SMALL,
			            hm.filesystem && hm.filesystem_error == 0 ? DASH_C_OK : DASH_C_WARM);
	}

	if (hm.formatted && hm.size_mb > 0) {
		fmtMB(a, sizeof(a), hm.used_mb);
		fmtMB(b, sizeof(b), hm.free_mb);
		fmtMB(c, sizeof(c), hm.size_mb);
		usageBar(40, 62, 560, hm.used_mb, hm.size_mb, DASH_C_ACCENT);
		snprintf(line, sizeof(line), "%s used  |  %s %s  |  %s  |  %d partition%s%s", a, b, hm.apa_mb < hm.size_mb ? "APA free" : "free", c, hm.n, hm.n == 1 ? "" : "s",
		         hm.overflow ? " (list full)" : "");
		dashTextFit(40, 78, 560, line, DASH_FS_CAPTION, DASH_C_TEXT2);
	} else if (hm.scanned) {
		if (hm.filesystem)
			snprintf(line, sizeof(line), "%s volumes detected. Browse files in File Browser.", hddFilesystemName(hm.filesystem));
		else if (hm.status == 1)
			snprintf(line, sizeof(line), "%s", hm.filesystem_error < 0 ? "Filesystem check failed. Refresh to try again." : "Filesystem not recognized; no APA format found.");
		else
			snprintf(line, sizeof(line), "%s", hm.present ? "The HDD is not ready for filesystem detection." : "No HDD was found.");
		dashTextFit(40, 64, 560, line, DASH_FS_SMALL, hm.filesystem ? DASH_C_TEXT2 : DASH_C_WARM);
	}

	top_anim = listSlideTop(top_anim, top, sel, hm.n, ROWS,
	                        dashApproach(0.0f, 1.0f, 14.0f * dashAnimSpeed(), dashFrameDelta()));
	dashDrawPanelBox(LIST_X - 6, LIST_Y - 6, LIST_W + 12, DASH_PANE_B - (LIST_Y - 6), 14);
	if (hm.n > 0) {
		dashGfxScissor(LIST_X - 4, LIST_Y - 4, LIST_W + 8, DASH_PANE_B - (LIST_Y - 4));
		dashDrawSelection(LIST_X, LIST_Y + (sel_anim - top_anim) * ROW_H, LIST_W, ROW_H - 3, 8, 1.0f);
		for (i = (int)top_anim; i < hm.n && i < top_anim + ROWS; i++) {
			HddPart *p = &hm.parts[i];
			float y = LIST_Y + (i - top_anim) * ROW_H;
			DashColor col = dashItemColor(i == sel);
			/* Classic wLaunchELF-style APA browsing: never replace partition
			 * identifiers with asynchronously fetched game titles. */
			const char *label = p->name;

			dashIcon(typeIcon(p), LIST_X + 8, y + 4, 15, p->type == HP_OTHER ? DASH_C_TEXT3 : col);
			drawPartName(LIST_X + 30, y + 1.5f, LIST_W - 110, label, col, i == sel, scroll);
			fmtMB(a, sizeof(a), p->raw_mb);
			dashTextRight(LIST_X + LIST_W - 10, y + 2, a, DASH_FS_CAPTION, DASH_C_TEXT3);
		}
		dashGfxScissorReset();
		dashDrawScrollbar(LIST_X + LIST_W + 8, LIST_Y, DASH_PANE_B - LIST_Y, top_anim, ROWS, hm.n);
	}
	drawDetails(scroll);
	{
		DashHint h[] = {{DI_BTN_TRIANGLE, NULL, "Options"}, {dashBackIcon(), NULL, "Exit"}};
		dashDrawHints(h, (int)(sizeof(h) / sizeof(h[0])));
	}
	dashDrawNotifications();
}

//--------------------------------------------------------------
// Entry
//--------------------------------------------------------------
static void actInstallExisting(void)
{
#if defined(ETH) && defined(WLE_NATIVE_HTTPS) && !defined(NO_IOP_RESET)
	if (isFtpServerRunning()) {
		dashModalMessage(DI_WARNING, "HDD busy", "Stop the FTP server before installing HDD software.", NULL);
		return;
	}
	if (!hm.present) {
		dashModalMessage(DI_WARNING, "No HDD", "Connect the internal HDD and reopen HDD exploit installer.", NULL);
		return;
	}
	if (hm.filesystem_error < 0 || (hm.formatted && hm.scan_error < 0)) {
		dashModalMessage(DI_WARNING, "Could not read the HDD", "Check the drive and try again.", NULL);
		return;
	}
	if (!hm.formatted) {
		actFormat();
		return;
	}
	if (resumeAvailable()) {
		actResume();
		return;
	}

	static const char *const system_partitions[] = {"__system", "__sysconf", "__common"};
	for (unsigned i = 0; i < sizeof(system_partitions) / sizeof(system_partitions[0]); i++) {
		int part = findPart(system_partitions[i]);
		if (part >= 0 && hm.parts[part].type == HP_PFS) continue;
		dashModalMessage(DI_WARNING, "Missing APA system partition",
		                 "This drive needs the standard PFS system partitions before software can be installed.", system_partitions[i]);
		return;
	}

	HddInstall install = {.flags = HDD_INSTALL_EXISTING | HDD_INSTALL_HOSD | HDD_INSTALL_APPS};
	HddJob *j = jobNew(HOP_INSPECT_INSTALL);
	if (!j) return;
	j->installer = &install;
	if (!runJob(j, "Checking HDD layout", 0)) return;
	int profiles = j->ret;
	unsigned preserve = j->size;
	HddFormatPlan plan = j->format_plan;
	hddJobFree(j);
	if (profiles < 0 || install.jail != !!(hm.filesystem & HDD_FS_EXFAT) || (hm.filesystem & HDD_FS_FAT32)) {
		dashModalMessage(DI_WARNING, "HDD layout unsupported", "The installer could not verify a pure APA or APA-Jail A2 layout.", NULL);
		return;
	}
#ifndef EXFAT
	if (install.jail) {
		dashModalMessage(DI_WARNING, "APA-Jail unavailable", "This build needs exFAT support to install software on APA-Jail.", NULL);
		return;
	}
#endif
	if (install.jail) {
		install.flags |= HDD_INSTALL_JAIL_HOSD;
		int installed = installedSystemApps();
		DashMenuItem choices[2] = {
			{-1, "HOSDMenu", NULL, 0},
			{-1, "PSBBN DP, HOSDMenu", "EXPERIMENTAL", 0}
		};
		int has_psbbn = !!(installed & (HDD_MENU_PSBBN_DP | HDD_MENU_PSBBN_REBUILD));
		if (has_psbbn) choices[1] = (DashMenuItem){DI_UPDATE, "Update PSBBN DP...", NULL, 0};
		int selected = dashModalMenu("HDD system software",
			has_psbbn || (profiles & HDD_INSTALL_PSBBN) ? NULL : "PSBBN DP requires compatible Navigator and Contents partitions.",
			choices, has_psbbn || (profiles & HDD_INSTALL_PSBBN) ? 2 : 1, 0);
		if (selected < 0) return;
		if (selected) {
#ifdef EXFAT
			if (has_psbbn) { actUpdatePsbbn(); return; }
#endif
			dashModalMessage(DI_INFO, "PSBBN DP installation", "PSBBN DP requires a compatible Sony Network Adapter.", NULL);
			install.flags = (install.flags & ~HDD_INSTALL_JAIL_HOSD) | HDD_INSTALL_PSBBN |
			                (preserve & HDD_INSTALL_KEEP_MUSIC);
		}
		if (!dashHddInstallGameCore(&install, "Default PS2 game core")) return;
	}
	if (profiles & HDD_INSTALL_PS2LINUX) {
		static const char *const linux[] = {"Skip PS2 Linux setup", "Install PS2 Linux"};
		int selected = dashModalSelect("Standalone PS2 Linux", linux, 2, 0);
		if (selected < 0) return;
		if (selected) install.flags |= HDD_INSTALL_PS2LINUX | (preserve & HDD_INSTALL_KEEP_HOME);
	}

	char review[448];
	snprintf(review, sizeof(review),
	         "Install OSDMenu MBR, HOSDMenu and supporting apps on this %s drive? This replaces the HDD system update and OSDMenu settings.%s%s",
	         install.jail ? "APA-Jail" : "APA",
	         install.flags & HDD_INSTALL_PSBBN ? " Navigator system partitions will be initialized." : "",
	         install.flags & HDD_INSTALL_PS2LINUX ? " The Linux root and swap will be reinitialized. An existing ext2 home will be kept." : "");
	if (!dashModalConfirm("Install HDD system update", review, "Install", 1)) return;

	dashSoundShutdown();
	releaseMounts();
	dashHddInstallDebugBegin(&install, &plan);
	int ret = dashHddInstallPrepare(&install);
	if (ret > 0) {
		hddInstallResumeBegin(&install, &plan, 0);
		ret = dashHddInstallPrepareStorage(&install);
		if (ret >= 0) ret = runInstallerJob(&install, &plan, HOP_DOWNLOAD_INSTALLER, "Downloading system software");
		if (ret >= 0) ret = runInstallerJob(&install, &plan, HOP_INSTALL_SOFTWARE, "Installing HDD system update");
		hddInstallResumeEnd();
		if (ret == 0) dashToast(DASH_TOAST_OK, "HDD system update installed");
		else if (ret == -ECANCELED)
			dashModalMessage(DI_INFO, "Installation cancelled", "Resume from HDD Manager to use the cached files.", NULL);
		else
			dashModalMessage(DI_WARNING, "Installation incomplete",
				install.error[0] ? install.error : "The installer could not finish. Check the installer log.", install.stage);
		if (install.applied) hm.changed = 1;
	} else if (ret == 0) ret = -EIO;
	dashHddInstallDebugEnd(&install, ret);
	hddInstallRelease(&install);
	dashSoundMaintain(); dashBgmStart();
#endif
}

static void hddManagerOpen(int install)
{
	DashInput in;
	u64 last_move = Timer();

	memset(&hm, 0, sizeof(hm));
	sel = top = 0;
	top_anim = -1.0f;
	sel_anim = 0.0f;
	/* the HDD stack loads on the UI thread */
	dashDevicesStartForPath("hdd0:");
	if (!isPathDeviceStackLoaded("hdd0:")) {
		dashModalMessage(DI_WARNING, "No HDD", "The internal HDD drivers could not be started. Is an HDD connected?", NULL);
		return;
	}
	dashPushSceneOverride(hddScene);
	if (!scan()) {
		dashPopSceneOverride();
		return;
	}
	dashInputFlush();
	dashUiFocusPoke();
	if (install) actInstallExisting();
	while (!install) {
		int prev = sel;
		int wrapped = 0;

		dashSoundMaintain(); /* Recover audio after cancelled IOP/network setup. */
		dashInputPoll(&in);
		if (hm.n > 0) {
			if (in.pressed & DASH_IN_UP) {
				wrapped |= sel == 0;
				sel = sel > 0 ? sel - 1 : hm.n - 1;
			}
			if (in.pressed & DASH_IN_DOWN) {
				wrapped |= sel == hm.n - 1;
				sel = (sel + 1) % hm.n;
			}
			/* Match File Browser paging: stop at each endpoint before wrapping. */
			if (in.pressed & DASH_IN_LEFT) {
				wrapped |= sel == 0;
				sel = listPageIndex(sel, hm.n, ROWS, -1);
			}
			if (in.pressed & DASH_IN_RIGHT) {
				wrapped |= sel == hm.n - 1;
				sel = listPageIndex(sel, hm.n, ROWS, 1);
			}
		}
		if (wrapped) {
			sel_anim = (float)sel;
			top_anim = -1.0f;
		}
		if (sel != prev) {
			dashSoundPlay(DASH_SND_CURSOR);
			dashUiFocusPoke();
			last_move = Timer();
		}
		if (in.pressed & DASH_IN_MENU) {
			partitionMenu();
			dashUiFocusPoke();
		}
		if (in.pressed & DASH_IN_BACK)
			break;

		if (sel >= hm.n)
			sel = hm.n > 0 ? hm.n - 1 : 0;
		top = listCenteredTop(sel, hm.n, ROWS);
		if (sel_anim < 0 || sel_anim >= hm.n)
			sel_anim = (float)sel;
		/* Keep PFS usage polling as before; HDL title RPCs are explicit
		 * (Rename game) and never run on cursor movement. */
		if (hm.n > 0 && Timer() - last_move > 180)
			loadPfsInfo(sel);
		sel_anim = dashApproach(sel_anim, (float)sel, 14.0f * dashAnimSpeed(), dashVisualUpdate());
		dashRenderScene();
		dashGfxPresent();
	}
	/* leave the mount points and caches the way the File Browser expects */
	{
		HddJob *j = jobNew(HOP_UNMOUNT);
		if (j != NULL && runJob(j, "Closing the HDD Manager", 0))
			hddJobFree(j);
	}
	if (hm.changed)
		invalidatePartitionCaches();
	dashPopSceneOverride();
	free(hm.parts);
	memset(&hm, 0, sizeof(hm));
	dashSoundPlay(DASH_SND_CANCEL);
	dashInputFlush();
}
void dashHddManager(void) { hddManagerOpen(0); }
void dashHddExploitInstaller(void) { hddManagerOpen(1); }

//--------------------------------------------------------------
//End of file: dash_hdd.c
//--------------------------------------------------------------
