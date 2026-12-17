//--------------------------------------------------------------
//File name:   filer_browser.c
//--------------------------------------------------------------
#include "launchelf.h"
#include "dash.h"
#include "filer_actions.h"
#include "filer_saves.h"
#include "filer_copy.h"
#include "filer_shared.h"
#include "filer_size_cache.h"
#include "gui_hdd0_format.h"
#include "init.h"

#define SOURCE_DEVICE_WAIT_INTERVAL_MS 1000
#define SOURCE_DEVICE_WAIT_TIMEOUT_MS 6000

static int isHddBrowserPath(const char *path)
{
	return (!strncmp(path, "hdd", 3) && path[3] >= '0' && path[3] <= '9' && path[4] == ':' && path[5] == '/');
}

static int isHddRootPath(const char *path)
{
	return (isHddBrowserPath(path) && path[6] == '\0');
}

/* Shared browser descriptions; matching never probes or starts a device. */
const char *filerRootDeviceDescription(const char *name)
{
	static const struct { const char *mount, *description; } devices[] = {
		{"mc0:", "Memory Card Slot 1"},
		{"mc1:", "Memory Card Slot 2"},
		{"mmce0:", "SD2PSX SD Card Slot 1"},
		{"mmce1:", "SD2PSX SD Card Slot 2"},
		{"mx4sio:", "MX4SIO SD Card Slot 2"},
		{"hdd0:", "APA HDD"},
		{"hdd1:", "APA HDD 2"},
		{"ata:", "exFAT HDD"},
		{"ata0:", "exFAT HDD"},
		{"ata1:", "exFAT HDD 2"},
		{"cf:", "PC CARD CF"},
		{"cf0:", "PC CARD CF"},
		{"dvr_hdd0:", "PSX DVR"},
		{"xfrom:", "PSX Internal Flash"},
		{"xfrom0:", "PSX Internal Flash"},
		{"cdfs:", "CDVD Drive"},
		{"udpfs:", "UDPFS Network Server"},
		{"host:", "PC Host Server"},
		{"vmc0:", "Virtual Memory Card 1"},
		{"vmc1:", "Virtual Memory Card 2"},
	};
	char mount[24];
	size_t len;
	unsigned int i;

	if (name == NULL)
		return NULL;
	len = strlen(name);
	if (len && name[len - 1] == '/')
		len--;
	if (len >= sizeof(mount))
		return NULL;
	memcpy(mount, name, len);
	mount[len] = '\0';
	for (i = 0; i < sizeof(devices) / sizeof(devices[0]); i++)
		if (!strcmp(mount, devices[i].mount))
			return devices[i].description;
	if (!strcmp(mount, "usb:") || !strcmp(mount, "mass:") ||
	    (!strncmp(mount, "usb", 3) && mount[3] >= '0' && mount[3] <= '9' && mount[4] == ':' && mount[5] == '\0') ||
	    (!strncmp(mount, "mass", 4) && mount[4] >= '0' && mount[4] <= '9' && mount[5] == ':' && mount[6] == '\0'))
		return "USB Storage";
	if (!strcmp(mount, DASH_TOOLS_NAME))
		return "Built-in commands";
	return NULL;
}

static void waitUntilTimer(u64 end_time)
{
	while (Timer() < end_time) {
	}
}

static int probeDirectory(const char *path)
{
	char probe_path[MAX_PATH];
	int fd;

	if (path == NULL || path[0] == '\0')
		return FALSE;

	snprintf(probe_path, sizeof(probe_path), "%s", path);
	fd = genDopen(probe_path);
	if (fd < 0)
		return FALSE;
	genDclose(fd);
	return TRUE;
}

static void markMx4sioDestinationAfterWrite(const char *path)
{
	if (path == NULL || strncmp(path, "mx4sio", 6))
		return;

	discardNextMx4sioRootListing(path);
}

static void makeDeviceRootPath(const char *path, char *root, int root_size)
{
	const char *separator;
	int len;

	if (root_size <= 0)
		return;
	root[0] = '\0';
	if (path == NULL)
		return;

	separator = strchr(path, ':');
	if (separator == NULL)
		return;

	len = (int)(separator - path) + 1;
	if (len >= root_size)
		len = root_size - 1;
	memcpy(root, path, len);
	root[len] = '\0';

#if defined(ETH) || defined(UDPFS)
	if (!strncmp(root, "host:", 5))
		return;
#endif

	if (len + 1 < root_size) {
		root[len++] = '/';
		root[len] = '\0';
	}
}

static int clipboardHddSourceReady(void)
{
	char party[MAX_NAME], dir[MAX_PATH];
	int pfs_ix;

	if (getHddParty(clipPath, NULL, party, dir) < 0)
		return FALSE;
	if (!ensurePathDeviceStackReady(clipPath))
		return FALSE;
	pfs_ix = mountParty(party);
	return (pfs_ix >= 0);
}

#ifdef DVRP
static int clipboardDvrHddSourceReady(void)
{
	char party[MAX_NAME], dir[MAX_PATH];
	int pfs_ix;

	if (getHddDVRPParty(clipPath, NULL, party, dir) < 0)
		return FALSE;
	if (!ensurePathDeviceStackReady(clipPath))
		return FALSE;
	pfs_ix = mountDVRPParty(party);
	return (pfs_ix >= 0);
}
#endif

static int clipboardSourceDeviceReady(void)
{
	char fixed_path[MAX_PATH], root_path[MAX_PATH];

	if (clipPath[0] == '\0')
		return FALSE;
	if (!strncmp(clipPath, "mc", 2))
		return TRUE;
	if (!strncmp(clipPath, "vmc", 3)) {
		int vmc_index = clipPath[3] - '0';

		return (vmc_index >= 0 && vmc_index < 2 && vmcMounted[vmc_index]);
	}
	if (isHddBrowserPath(clipPath))
		return clipboardHddSourceReady();
#ifdef DVRP
	if (!strncmp(clipPath, "dvr_hdd", 7))
		return clipboardDvrHddSourceReady();
#endif

	if (!ensurePathDeviceStackReady(clipPath))
		return FALSE;
	if (genFixPath(clipPath, fixed_path) < 0)
		return FALSE;
	makeDeviceRootPath(fixed_path, root_path, sizeof(root_path));
	if (probeDirectory(root_path))
		return TRUE;
	return probeDirectory(fixed_path);
}

static int waitForClipboardSourceDevice(void)
{
	u64 deadline, next_check;

	if (clipIopResetGeneration == getIopResetGeneration())
		return 0;

	deadline = Timer() + SOURCE_DEVICE_WAIT_TIMEOUT_MS;
	while (1) {
		if (clipboardSourceDeviceReady()) {
			clipIopResetGeneration = getIopResetGeneration();
			return 0;
		}
		if (Timer() >= deadline)
			break;

		drawMsg(LNG(Pasting));
		next_check = Timer() + SOURCE_DEVICE_WAIT_INTERVAL_MS;
		if (next_check > deadline)
			next_check = deadline;
		waitUntilTimer(next_check);
	}

	return -1;
}

int filerPrepareClipboardTransfer(const char *destination, char *message, int size)
{
	int result = prepareTransferDeviceStacks(clipPath, destination);
	if (result == TRANSFER_STACK_INCOMPATIBLE) {
		snprintf(message, size, "Incompatible drivers to perform action");
		return result;
	}
	if (result < 0) {
		snprintf(message, size, "Could not start the source and destination devices.");
		return result;
	}
	if (waitForClipboardSourceDevice() < 0) {
		snprintf(message, size, "The clipboard source device is unavailable. Reconnect it or mount its VMC again.");
		return -1;
	}
	return TRANSFER_STACK_READY;
}

/* Display USB aliases consistently without modifying a path used for I/O.
 * Returns 1 for USB/MASS aliases, 0 for other device paths. No probing. */
int filerFormatUsbPathForDisplay(const char *path, char *out, int size)
{
	const char *suffix;
	char unit = '0';

	if (path == NULL || out == NULL || size <= 0)
		return 0;
	if (!strncmp(path, "mass", 4))
		suffix = path + 4;
	else if (!strncmp(path, "usb", 3))
		suffix = path + 3;
	else
		return 0;
	if (suffix[0] >= '0' && suffix[0] <= '9' && suffix[1] == ':')
		unit = *suffix++;
	if (*suffix != ':')
		return 0;
	suffix++;
	if (*suffix == '/')
		suffix++;
	snprintf(out, size, "usb%c:/%s", unit, suffix);
	return 1;
}

void filerFormatBrowserPathForDisplay(const char *path, char *display_path, int size)
{
	const char *partition;
	const char *subpath;
	const char *sep;
	int part_len;

	if (display_path == NULL || size <= 0) return;
	if (path == NULL) path = "";

	if (filerFormatUsbPathForDisplay(path, display_path, size))
		return;

	if (isHddBrowserPath(path)) {
		char hdd_device[6];

		memcpy(hdd_device, path, 5);
		hdd_device[5] = '\0';
		partition = path + 6; // after "hdd0:/"
		if (partition[0] == '\0') {
			snprintf(display_path, size, "%s", path);
			return;
		}

		sep = strchr(partition, '/');
		if (sep == NULL) {
			part_len = (int)strlen(partition);
			subpath = "/";
		} else {
			part_len = (int)(sep - partition);
			subpath = sep;
		}

		if (part_len > 0) {
			snprintf(display_path, size, "%s%.*s:pfs:%s", hdd_device, part_len, partition, subpath);
			return;
		}
	}

#ifdef DVRP
	if (!strncmp(path, "dvr_hdd0:/", 10)) {
		partition = path + 10; // after "dvr_hdd0:/"
		if (partition[0] == '\0') {
			snprintf(display_path, size, "%s", path);
			return;
		}

		sep = strchr(partition, '/');
		if (sep == NULL) {
			part_len = (int)strlen(partition);
			subpath = "/";
		} else {
			part_len = (int)(sep - partition);
			subpath = sep;
		}

		if (part_len > 0) {
			snprintf(display_path, size, "dvr_hdd0:%.*s:pfs:%s", part_len, partition, subpath);
			return;
		}
	}
#endif

	snprintf(display_path, size, "%s", path);
}

enum {
	PSU_ACTION_NONE = 0,
	PSU_ACTION_CREATE,
	PSU_ACTION_EXTRACT
};

static int isMcLikePath(const char *path)
{
	return (!strncmp(path, "mc", 2) || !strncmp(path, "vmc", 3));
}

static int classifyPsuAction(const char *destPath)
{
	int i;
	int all_psu = 1;
	int all_dirs = 1;
	int src_is_mc_like;

	if (nclipFiles <= 0)
		return PSU_ACTION_NONE;

	src_is_mc_like = isMcLikePath(clipPath);
	for (i = 0; i < nclipFiles; i++) {
		if (clipFiles[i].stats.AttrFile & sceMcFileAttrSubdir) {
			all_psu = 0;
			continue;
		}

		all_dirs = 0;
		if (!genCmpFileExt(clipFiles[i].name, "PSU"))
			all_psu = 0;
	}

	if (all_psu)
		return PSU_ACTION_EXTRACT;

	if (all_dirs && src_is_mc_like && destPath && destPath[0] != '\0' && !isMcLikePath(destPath))
		return PSU_ACTION_CREATE;

	return PSU_ACTION_NONE;
}

static void pasteClipboard(char *mess, char *path)
{
	char tmp[MAX_PATH], tmp1[MAX_PATH];
	int i, ret = -1, trace_vmc_paste;

	filerCopyDiagBegin(clipPath, path);
	written_size = 0;
	PasteTime = Timer();  //Note initial pasting time
	/* Pasting back into the source directory is a successful no-op.
	 * Do not reach the move-source deletion loop or claim a device failure. */
	if (!strcmp(path, clipPath)) {
		if (browser_cut) {
			nclipFiles = 0;
			filerClearArchiveClipboard();
		}
		return;
	}
	trace_vmc_paste = (!strncmp(clipPath, "vmc", 3) || !strncmp(path, "vmc", 3));
	ret = prepareTransferDeviceStacks(clipPath, path);
	if (ret == TRANSFER_STACK_INCOMPATIBLE) {
		printf("[PASTE] incompatible stacks ret=%d src='%s' dst='%s'\n", ret, clipPath, path);
		ynDialog("Incompatible drivers to perform action");
		return;
	}
	if (ret < 0) {
		printf("[PASTE] prepare stacks failed ret=%d src='%s' dst='%s'\n", ret, clipPath, path);
		goto finished;
	}
	drawMsg(LNG(Pasting));
	filerCopyDiagStage("Checking source");
	if (waitForClipboardSourceDevice() < 0) {
		printf("[PASTE] source device unavailable after IOP reset src='%s' dst='%s'\n", clipPath, path);
		ret = -1;
		goto finished;
	}
	ret = filerCopyProgressBegin(clipPath, clipFiles, nclipFiles);
	if (ret < 0) goto finished;
	if (trace_vmc_paste)
		printf("[PASTE] start src='%s' dst='%s' items=%d mode=%d cut=%d\n",
		       clipPath, path, nclipFiles, PasteMode, browser_cut);

	for (i = 0; i < nclipFiles; i++) {
		strcpy(tmp, clipFiles[i].name);
		if (clipFiles[i].stats.AttrFile & sceMcFileAttrSubdir)
			strcat(tmp, "/");
		sprintf(tmp1, " %s", LNG(pasting));
		strcat(tmp, tmp1);
		drawMsg(tmp);
		PM_flag[0] = PM_NORMAL;  //Always use normal mode at top level
		PM_file[0] = -1;         //Thus no attribute file is used here
		if (trace_vmc_paste)
			printf("[PASTE] item src='%s' dst='%s' name='%s' index=%d/%d attr=0x%x size=%u:%u\n",
			       clipPath, path, clipFiles[i].name, i + 1, nclipFiles,
			       clipFiles[i].stats.AttrFile, clipFiles[i].stats.Reserve2, clipFiles[i].stats.FileSizeByte);
		ret = copy(path, clipPath, clipFiles[i], 0);
		if (ret < 0) {
			printf("[PASTE] copy failed ret=%d src='%s' dst='%s' item='%s' index=%d/%d mode=%d cut=%d\n",
			       ret, clipPath, path, clipFiles[i].name, i + 1, nclipFiles, PasteMode, browser_cut);
			break;
		}
	}
	if ((ret >= 0) && browser_cut) {
		filerCopyDiagBegin(clipPath, path);
		for (i = 0; i < nclipFiles; i++) {
			if (filerConfirmExploitDelete(clipPath, &clipFiles[i]) < 0) {
				ret = -1;
				break;
			}
			filerCopyDiagStage("Deleting move source");
			ret = delete (clipPath, &clipFiles[i]);
			if (ret < 0)
				break;
		}
	}

finished:
	if (ret < 0) {
		printf("[PASTE] failed ret=%d src='%s' dst='%s' mode=%d cut=%d\n",
		       ret, clipPath, path, PasteMode, browser_cut);
		filerCopyDiagFormat(mess, MAX_PATH, ret);
	} else {
		if (browser_cut) {
			nclipFiles = 0;
			filerClearArchiveClipboard();
		}
		markMx4sioDestinationAfterWrite(path);
	}
}

/* In rename mode, ask for a name for each item. */
void filerPasteModeInto(char *mess, char *path, int rename)
{
	PasteMode = rename ? PM_RENAME : PM_NORMAL;
	pasteClipboard(mess, path);
}

void filerPsuPasteInto(char *mess, char *path)
{
	int action = classifyPsuAction(path);

	if (action == PSU_ACTION_EXTRACT)
		PasteMode = PM_PSU_RESTORE;
	else if (action == PSU_ACTION_CREATE)
		PasteMode = PM_PSU_BACKUP;
	else {
		strcpy(mess, LNG(Paste_Failed));
		return;
	}
	pasteClipboard(mess, path);
}

/* Preserve the previous mount if its pending writes cannot be flushed. */
int filerMountVmc(const char *path, const FILEINFO *file, int slot, char *msg, int msg_size)
{
	char dev[8], dir[MAX_PATH], image[MAX_PATH];
	int j, x;

	if (slot < 0 || slot > 1 || path == NULL || file == NULL)
		return -1;
	sprintf(dev, "vmc%d:", slot);
	if (vmcMounted[slot] && (x = filerUnmountVmc(slot)) < 0) {
		snprintf(msg, msg_size, "The current VMC could not be flushed and unmounted (%d).", x);
		return x;
	}
	/* genFixPath may reset the IOP while lazy-loading storage stacks */
	j = genFixPath(path, dir);
	if (j < 0) {
		snprintf(msg, msg_size, "The folder could not be prepared (%d).", j);
		return j;
	}
	strcpy(image, dir);
#if defined(ETH) || defined(UDPFS)
	if (!strncmp(path, "host:", 5) || !strncmp(path, "udpfs:", 6))
		makeHostPath(image, dir);
#endif
	if (strlen(image) + strlen(file->name) >= sizeof(image)) {
		snprintf(msg, msg_size, "The path is too long.");
		return -1;
	}
	strcat(image, file->name);
	if (!load_vmcman()) {
		snprintf(msg, msg_size, "The VMC driver could not be loaded (%d).", get_vmcman_last_error());
		return -1;
	}
	x = fileXioMount(dev, image, FIO_MT_RDWR);
	if (x < 0) {
		snprintf(msg, msg_size, "This file could not be mounted as a memory card image (%d).", x);
		return x;
	}
	if ((j >= 0) && (j < MOUNT_LIMIT)) {
		vmc_PartyIndex[slot] = j;
		Party_vmcIndex[j] = slot;
	}
	filerSizeCacheInvalidate(dev);
	vmcMounted[slot] = 1;
	return 0;
}

int filerUnmountVmc(int slot)
{
	char dev[8];
	int j, result;

	if (slot < 0 || slot > 1)
		return -1;
	if (!vmcMounted[slot])
		return 0;

	snprintf(dev, sizeof(dev), "vmc%d:", slot);
	result = fileXioUmount(dev);
	if (result < 0)
		return result;
	if ((j = vmc_PartyIndex[slot]) >= 0) {
		vmc_PartyIndex[slot] = -1;
		if (j != vmc_PartyIndex[1 ^ slot])
			Party_vmcIndex[j] = -1;
	}
	filerSizeCacheInvalidate(dev);
	vmcMounted[slot] = 0;
	return 0;
}

/* Writes icon.sys (with `title`) and icon.icn (showing `text`) in `path`,
 * asking before replacing existing ones. 1 = created, 0 = cancelled, <0 error */
int filerCreateFolderIcon(const char *path, const char *title, const char *text, char *msg, int msg_size)
{
	char name[40], file[MAX_PATH], q[MAX_PATH];
	int fd;

	if (genFixPath(path, file) < 0) {
		snprintf(msg, msg_size, "Path conversion failed: %s", path);
		return -1;
	}
	strcat(file, "icon.sys");
	if ((fd = genOpen(file, FIO_O_RDONLY)) >= 0) {
		genClose(fd);
		snprintf(q, sizeof(q), "\"icon.sys\" %s.\n%s?", LNG(file_alredy_exists), LNG(Do_you_wish_to_overwrite_it));
		if (ynDialog(q) < 0)
			return 0;
		genRemove(file);
	}
	snprintf(name, sizeof(name), "%s", title);
	if (make_iconsys(name, "icon.icn", file) < 0) {
		snprintf(msg, msg_size, "icon.sys could not be written.");
		return -1;
	}
	if (genFixPath(path, file) < 0) {
		snprintf(msg, msg_size, "Path conversion failed: %s", path);
		return -1;
	}
	strcat(file, "icon.icn");
	if ((fd = genOpen(file, FIO_O_RDONLY)) >= 0) {
		genClose(fd);
		snprintf(q, sizeof(q), "\"icon.icn\" %s.\n%s?", LNG(file_alredy_exists), LNG(Do_you_wish_to_overwrite_it));
		if (ynDialog(q) < 0)
			return 0;
		genRemove(file);
	}
	snprintf(name, sizeof(name), "%s", text);
	if (make_icon(name, file) < 0) {
		snprintf(msg, msg_size, "icon.icn could not be written.");
		return -1;
	}
	return 1;
}

/* Free space of the device holding `path`. Call right after reading the
 * folder so the HDD query uses the partition just mounted.
 * 1 = *out is valid. */
int filerFreeSpace(const char *path, u64 *out)
{
	int type = 0, free_units = 0, ret;

    if (!strncmp(path, "mc", 2) || !strncmp(path, "vmc", 3)) {
        VmcInfo card;
        if (!filerCardInfo(path, &card)) return 0;
        *out = (u64)card.free_units * card.unit_bytes;
        return 1;
    }
#ifdef XFROM
	if (!strncmp(path, "xfrom", 5)) {
		if (xfromGetInfo(0, 0, &type, &free_units, NULL) != 0 ||
		    xfromSync(0, NULL, &ret) <= 0 || ret != sceMcResSucceed || free_units < 0)
			return 0;
		*out = (u64)free_units * ((type == 1) ? 8192 : 1024);
		return 1;
	}
#endif
	if (!strncmp(path, "hdd", 3) && !isHddRootPath(path)) {
		char pfs[6] = "pfs0:";
		s64 zone_free, zone_size;

		pfs[3] += latestMount;
		zone_free = fileXioDevctl(pfs, PFSCTL_GET_ZONE_FREE, NULL, 0, NULL, 0);
		zone_size = fileXioDevctl(pfs, PFSCTL_GET_ZONE_SIZE, NULL, 0, NULL, 0);
		if (zone_free < 0 || zone_size <= 0)
			return 0;
		*out = (u64)zone_free * (u64)zone_size;
		return 1;
	}
#ifdef DVRP
	if (!strncmp(path, "dvr_hdd", 7) && strcmp(path, "dvr_hdd0:/")) {
		char pfs[10] = "dvr_pfs0:";
		s64 zone_free, zone_size;

		pfs[7] += latestDVRPMount;
		zone_free = fileXioDevctl(pfs, PFSCTL_GET_ZONE_FREE, NULL, 0, NULL, 0);
		zone_size = fileXioDevctl(pfs, PFSCTL_GET_ZONE_SIZE, NULL, 0, NULL, 0);
		if (zone_free < 0 || zone_size <= 0)
			return 0;
		*out = (u64)zone_free * (u64)zone_size;
		return 1;
	}
#endif
	return 0;
}

/* wLaunchELF's own folder as a browsable path ("mass:x/" -> "mass:/x/") */
void filerLaunchElfFolder(char *out, int size)
{
	char *p;

	snprintf(out, size, "%s", LaunchElfDir);
	if ((p = strchr(out, ':')) != NULL && p[1] != '/' && (int)strlen(out) + 1 < size) {
		memmove(p + 2, p + 1, strlen(p + 1) + 1);
		p[1] = '/';
	}
	if (out[0] && out[strlen(out) - 1] != '/' && (int)strlen(out) + 1 < size)
		strcat(out, "/");
}
