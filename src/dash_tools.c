//--------------------------------------------------------------
//File name:   dash_tools.c
//TOOLS: every wLaunchELF function with a friendly name and a short
//description. The TOOLS folder uses this same list.
//--------------------------------------------------------------
#include "dash_internal.h"
#include "dash_sound.h"
#include "cdvd_rip.h"
#include "self_update.h"
#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
#include "https_client.h"
#endif
#include "init.h"
#include "main_console_info.h"
#include "filer_shared.h"
#include <stddef.h>
#include <stdlib.h>

enum ToolAction {
	TA_HEADER = 0,
	TA_MISC,
	TA_BROWSER,
	TA_EDITOR,
	TA_USB_DIAG,
	TA_CDVD_RIPPER,
	TA_CHECK_UPDATES,
	TA_HDD_EXPLOIT
};

typedef struct
{
	int action;
	int icon;
	const char *name;
	const char *desc;
	const char *note; /* safety note shown in the detail panel */
	int confirm;      /* 1: ask before running, 2: dangerous or leaves Launchstation (red confirm) */
	size_t misc_offset;
} Tool;

#define MISC(field) offsetof(SETTING, field)

static const Tool all_tools[] = {
    {TA_HEADER, -1, "ESSENTIALS", NULL, NULL, 0, 0},
    {TA_BROWSER, DI_FOLDER, "File Browser", "Browse every device, copy, move, rename, delete, create folders, build and extract PSU saves, mount VMC images and launch anything.", "Press Triangle inside the browser for file operations; Square selects.", 0, 0},
    {TA_EDITOR, DI_TEXT, "Text Editor", "Edit text files or launch an ELF with custom arguments.", NULL, 0, 0},
    {TA_MISC, DI_DISC, "Start disc", "Boot the disc in the drive: PS2 and PS1 games, DVD Video (with the console's player) and ESR discs.", NULL, 0, MISC(Misc_PS2Disc)},
    {TA_HEADER, -1, "STORAGE", NULL, NULL, 0, 0},
    {TA_CDVD_RIPPER, DI_CDVD_RIPPER, "CDVD Ripper", "Rip PS2 discs to ISO or HDLoader and PS1 discs to BIN/CUE or VCD.", NULL, 0, 0},
    {TA_USB_DIAG, DI_USB, "USB unit diagnostics", "Load USB drivers if needed, then inspect cached units or manually probe logical USB unit 0 or 1 one at a time.", "Each manual probe is a synchronous IOP request and could freeze a failing console. Logical units may not match physical USB ports.", 0, 0},
    {TA_MISC, DI_HDD_MANAGER, "HDD Manager", "Create, remove, rename and expand APA partitions, view HDL game information and format the internal HDD.", "Partition changes and formatting are permanent.", 0, MISC(Misc_HddManager)},
    {TA_MISC, DI_MC, "Memory card exploit installer", "Install a memory card system-update exploit for this console, another model or region, or PSX/DESR.", "Writes system folders to the memory card. Follow the on-screen checks carefully.", 0, MISC(Misc_Exploit_Installer)},
    {TA_HDD_EXPLOIT, DI_HDD, "HDD exploit installer",
     "Install HDD system update to APA or APA-JAIL formatted drive. Requires internet access.",
     "Installs or replaces the drive's system update with OSDMenu MBR and HOSDMenu by pcm720.", 0, 0},
    {TA_HEADER, -1, "SYSTEM", NULL, NULL, 0, 0},
    {TA_MISC, DI_APP, "PS2 system browser", "Leave Launchstation and open the console's own Browser.", NULL, 2, MISC(Misc_PS2Browser)},
    {TA_MISC, DI_APP, "OSDSYS", "Start the console's OSD (or the OSDSYS path configured in Launchstation).", NULL, 2, MISC(Misc_OSDSYS)},
    {TA_MISC, DI_NETWORK_FOLDER, "FTP Server", "Transfer files using memory cards 0/1, USB units 0/1, HDD0 PFS partitions and ATA0. Required drivers load when FTP starts.", "Launchstation remains on the FTP screen until you stop the server.", 0, MISC(Misc_PS2Net)},
    {TA_MISC, DI_INFO, "System information", "Console model, ROM version, boot path, loaded configuration and debug details.", NULL, 0, MISC(Misc_Debug_Info)},
    {TA_MISC, DI_CHIP, "Build information", "Features and drivers included in this build of Launchstation.", NULL, 0, MISC(Misc_Show_Build_Info)},
    {TA_MISC, DI_TEXT, "Font viewer", "Show every glyph of the active font.", NULL, 0, MISC(Misc_ShowFont)},
    {TA_MISC, DI_INFO, "About Launchstation", "Credits and version.", NULL, 0, MISC(Misc_About_uLE)},
    {TA_CHECK_UPDATES, DI_UPDATE, "Check for updates", "Compare with the rolling latest release; a newer build can be downloaded, SHA-256 verified and installed in place.", NULL, 0, 0},
    {TA_HEADER, -1, "POWER", NULL, NULL, 0, 0},
    {TA_MISC, DI_REFRESH, "Reboot IOP", "Restart the I/O processor and all device drivers. Devices are detected again when used.", NULL, 2, MISC(Misc_Reboot_IOP)},
    {TA_MISC, DI_POWER, "Power off", "Turn the console off.", NULL, 2, MISC(Misc_PS2PowerOff)},
};

static Tool tools[sizeof(all_tools) / sizeof(all_tools[0])];
static int tool_count;
#define NTOOLS tool_count

static int hddExploitAvailable(void)
{
#if defined(ETH) && defined(WLE_NATIVE_HTTPS) && !defined(NO_IOP_RESET)
    if (console_is_PSX || !strncmp(ROMVER_data, "0180J", 5)) return 0;
    for (unsigned i = 0; i < 4; i++)
        if (ROMVER_data[i] < '0' || ROMVER_data[i] > '9') return 0;
    return memcmp(ROMVER_data, "0200", 4) < 0;
#else
    return 0;
#endif
}

static int toolAvailable(const Tool *tool)
{
	if (tool->action == TA_HDD_EXPLOIT)
		return hddExploitAvailable();
#ifndef ETH
	if (tool->action == TA_MISC && tool->misc_offset == MISC(Misc_PS2Net))
		return 0;
#endif
#if !defined(ETH) || !defined(WLE_NATIVE_HTTPS)
	if (tool->action == TA_CHECK_UPDATES)
		return 0;
#endif
	return 1;
}

static void formatHddExploitNote(char *out, size_t size, const char *base, const char *model)
{
	if (!strncmp(model, "SCPH-700", 8) || !strncmp(model, "DTL-H700", 8)) {
		snprintf(out, size, "%s HDD autoboot requires an IDE mod and an HDD-capable replacement boot ROM based on a late 1.90 boot ROM.", base);
		return;
	}

	/* Early model lookup can report a retail label for a TEST ROM.
	 * The 0101JD ROMVER is shared by more than one TEST model. */
	int unknown_model = !model[0] || !strcmp(model, "Unknown");
	int early_test_rom = (!strncmp(ROMVER_data, "0100", 4) || !strncmp(ROMVER_data, "0101", 4)) &&
	                     IsDtlConsoleIdentity(ROMVER_data, model);
	int unresolved_test = early_test_rom && (unknown_model || !strncmp(model, "SCPH-", 5));
	if (unresolved_test)
		model = !strncmp(ROMVER_data, "0101JD", 6) ? "" : "DTL-H10000";

	if (!strncmp(model, "SCPH-10000", 10) || !strncmp(model, "SCPH-15000", 10) ||
	    !strncmp(model, "SCPH-18000", 10) || !strncmp(model, "DTL-H10000", 10) ||
	    unresolved_test || (unknown_model && isPcCardCfEligible())) {
		const char *name = unknown_model && !unresolved_test ? "" : model;
		snprintf(out, size, "%s For HDD boot, this model%s%s%s needs hddload.irx, dev9.irx and atad.irx in mc?:/BIEXEC-SYSTEM.",
		         base, name[0] ? " (" : "", name, name[0] ? ")" : "");
		return;
	}

	snprintf(out, size, "%s", base);
}

static void filterTools(void)
{
	static char hdd_exploit_note[384];

	tool_count = 0;
	for (unsigned i = 0; i < sizeof(all_tools) / sizeof(all_tools[0]); i++) {
		if (!toolAvailable(&all_tools[i]))
			continue;

		Tool *tool = &tools[tool_count++];
		*tool = all_tools[i];
		if (tool->action == TA_HDD_EXPLOIT) {
			formatHddExploitNote(hdd_exploit_note, sizeof(hdd_exploit_note),
			                     tool->note, dashConsoleModelName());
			tool->note = hdd_exploit_note;
		}
	}
}

const char *DashToolName(unsigned index)
{
	for (unsigned i = 0; i < sizeof(all_tools) / sizeof(all_tools[0]); i++) {
		const Tool *tool = &all_tools[i];
		if (tool->action != TA_HEADER && toolAvailable(tool) && index-- == 0)
			return tool->name;
	}
	return NULL;
}

static int tsel = 1, ttop;
static float tsel_anim = 1.0f;
static float ttop_anim = -1.0f;

/* Report wrapping so combined directional inputs keep focus at the endpoint. */
static int tMove(int d)
{
	int start, s, wrapped = 0;

	if (NTOOLS <= 0 || d == 0)
		return 0;
	start = s = tsel;
	do {
		s += d;
		wrapped |= s < 0 || s >= NTOOLS;
		if (s < 0)
			s = NTOOLS - 1;
		else if (s >= NTOOLS)
			s = 0;
		if (tools[s].action != TA_HEADER) {
			if (s != tsel)
				dashUiFocusPoke();
			tsel = s;
			if (wrapped) {
				tsel_anim = (float)tsel;
				ttop_anim = -1.0f;
			}
			return wrapped;
		}
	} while (s != start);
	return 0;
}

static void toolsEnter(void)
{
	filterTools();
	if (tsel >= NTOOLS) tsel = NTOOLS - 1;
	ttop_anim = -1.0f;
	if (tools[tsel].action == TA_HEADER)
		tMove(1);
}

#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
static int releaseJsonString(const char *json, const char *key, char *out, int out_size)
{
	char needle[64];
	const char *p, *end;
	int n;

	if (json == NULL || key == NULL || out == NULL || out_size <= 0)
		return 0;
	snprintf(needle, sizeof(needle), "\"%s\"", key);
	p = strstr(json, needle);
	if (p == NULL)
		return 0;
	p = strchr(p + strlen(needle), ':');
	if (p == NULL)
		return 0;
	p++;
	while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
		p++;
	if (*p != '\"')
		return 0;
	p++;
	end = strchr(p, '\"');
	if (end == NULL)
		return 0;
	n = (int)(end - p);
	if (n <= 0 || n >= out_size)
		return 0;
	memcpy(out, p, n);
	out[n] = '\0';
	return 1;
}

/* Find an asset's closing brace while ignoring strings and nested objects. */
static const char *releaseObjectEnd(const char *object)
{
    const char *p;
    int depth = 0, quoted = 0, escaped = 0;

    if (object == NULL || *object != '{')
        return NULL;
    for (p = object; *p; p++) {
        if (quoted) {
            if (escaped)
                escaped = 0;
            else if (*p == '\\')
                escaped = 1;
            else if (*p == '"')
                quoted = 0;
        } else if (*p == '"')
            quoted = 1;
        else if (*p == '{')
            depth++;
        else if (*p == '}' && --depth == 0)
            return p + 1;
    }
    return NULL;
}

static int releaseObjectString(const char *object, const char *end, const char *key,
                               char *out, int out_size)
{
    const char *p, *start, *next;
    size_t key_len = strlen(key);
    int depth = 0;

    for (p = object; p < end; p++) {
        if (*p == '{')
            depth++;
        else if (*p == '}')
            depth--;
        else if (*p == '"') {
            start = p++;
            while (p < end && *p != '"') {
                if (*p == '\\' && p + 1 < end)
                    p++;
                p++;
            }
            if (p >= end)
                return 0;
            next = p + 1;
            while (next < end && (*next == ' ' || *next == '\t' || *next == '\r' || *next == '\n')) next++;
            if (depth == 1 && next < end && *next == ':' &&
                (size_t)(p - start - 1) == key_len && !strncmp(start + 1, key, key_len))
                return releaseJsonString(start, key, out, out_size);
        }
    }
    return 0;
}

/* Bound both digest and date lookups to the matching package object. The
 * release, uploader and other controller variant have their own timestamps. */
static int releaseAssetString(const char *json, const char *asset_name,
                              const char *key, char *out, int out_size)
{
    const char *p, *end;
    char name[96];

    if (json == NULL || asset_name == NULL || out == NULL || out_size <= 0)
        return 0;
    p = strstr(json, "\"assets\"");
    if (p == NULL || (p = strchr(p + 8, ':')) == NULL)
        return 0;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p++ != '[')
        return 0;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') p++;
        if (*p == ']' || (end = releaseObjectEnd(p)) == NULL)
            return 0;
        if (releaseObjectString(p, end, "name", name, sizeof(name)) && !strcmp(name, asset_name))
            return releaseObjectString(p, end, key, out, out_size);
        p = end;
    }
    return 0;
}

static int releaseAssetDigest(const char *json, const char *asset_name, char *out, int out_size)
{
    return out_size >= 72 && releaseAssetString(json, asset_name, "digest", out, out_size) &&
           !strncmp(out, "sha256:", 7) && strlen(out) == 71;
}

static void releaseUpdateTime(const char *json, char *out, int out_size)
{
    static const int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    char stamp[32];
    int i, year, month, day, limit;

    snprintf(out, out_size, "Unavailable");
    /* The rolling release keeps its original published_at. Use this variant's
     * package timestamp, with UTC explicit rather than guessing a timezone. */
    if (!releaseAssetString(json, SELF_UPDATE_ASSET, "updated_at", stamp, sizeof(stamp)) ||
        strlen(stamp) != 20 || stamp[4] != '-' || stamp[7] != '-' ||
        stamp[10] != 'T' || stamp[13] != ':' || stamp[16] != ':' || stamp[19] != 'Z')
        return;
    for (i = 0; i < 19; i++)
        if (i != 4 && i != 7 && i != 10 && i != 13 && i != 16 &&
            (stamp[i] < '0' || stamp[i] > '9'))
            return;
    year = (stamp[0]-'0')*1000 + (stamp[1]-'0')*100 + (stamp[2]-'0')*10 + stamp[3]-'0';
    month = (stamp[5]-'0')*10 + stamp[6]-'0';
    day = (stamp[8]-'0')*10 + stamp[9]-'0';
    if (month < 1 || month > 12 || day < 1 ||
        (stamp[11]-'0')*10 + stamp[12]-'0' > 23 ||
        (stamp[14]-'0')*10 + stamp[15]-'0' > 59 ||
        (stamp[17]-'0')*10 + stamp[18]-'0' > 59)
        return;
    limit = days[month-1] + (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
    if (day > limit)
        return;
    snprintf(out, out_size, "%.10s %.8s UTC", stamp, stamp + 11);
}

void dashHttpsCaPath(char *path, int path_size)
{
    const char *dir = LaunchElfBootDir;
    if (path_size <= 0) return;
    if (dir[0]) {
        size_t len = strlen(dir);
        int n = snprintf(path, path_size, "%s%sWLE-UPDATE-CA.PEM", dir,
                         dir[len - 1] == '/' ? "" : "/");
        if (n > 0 && n < path_size && ensurePathDeviceStackReady(path)) {
            iox_stat_t stat;
            /* A present but unreadable override should surface a CA error. */
            if (wleExists(path) || genGetStat(path, &stat) >= 0) return;
        }
    }
    path[0] = '\0';
}

/* Compare the installed commit to the published release before offering to
 * replace the running ELF. A different hash alone cannot prove an upgrade.
 * Page 2 suppresses the large first-page changed-files array in GitHub's
 * compare response, keeping the metadata within the PS2 HTTP body limit. */
enum { UPDATE_RELATION_UNKNOWN = -1, UPDATE_RELATION_SAME = 0,
       UPDATE_RELATION_NEWER = 1, UPDATE_RELATION_OLDER = 2,
       UPDATE_RELATION_DIVERGED = 3 };

static int updateIsCommitId(const char *value)
{
    int i, n;
    if (value == NULL)
        return 0;
    n = (int)strlen(value);
    if (n < 7 || n > 40)
        return 0;
    for (i = 0; i < n; i++) {
        char c = value[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F')))
            return 0;
    }
    return 1;
}

typedef struct
{
    const char *path, *headers, *ca_path;
    HttpsResponse *response;
    char *error;
    int error_size, result;
} UpdateRequestJob;

static void updateHttpsStatus(const char *status, void *unused)
{
    (void)unused;
    dashWorkerStatus(status, 0, 0);
}

static void updateRequestRun(void *arg)
{
    UpdateRequestJob *job = arg;

    httpsSetStatusCallback(updateHttpsStatus, NULL);
    job->result = httpsRequest("GET", "api.github.com", job->path, job->headers, NULL, 0,
                               job->ca_path, job->response, job->error, job->error_size);
    httpsSetStatusCallback(NULL, NULL);
}

/* All request buffers stay owned by the caller until this non-cancellable
 * wait completes. Only the UI draws; the serialized IO worker owns HTTPS. */
static int updateRequest(const char *title, const char *path, const char *headers,
                          const char *ca_path, HttpsResponse *response,
                          char *error, int error_size)
{
    UpdateRequestJob job = {path, headers, ca_path, response, error, error_size, -1};
    int id = dashWorkerSubmit(title, 0, updateRequestRun, NULL, &job);

    if (id <= 0) {
        snprintf(error, error_size, "The update-check worker is unavailable. Try again after restarting.");
        return -1;
    }
    dashWorkerAwait(id, title, 0);
    return job.result;
}

static int updateCommitRelation(const char *current, const char *latest,
                                const char *ca_path, const char *headers,
                                char *error, int error_size)
{
    HttpsResponse response;
    char path[256], status[24];
    int result = UPDATE_RELATION_UNKNOWN, n;

    if (!updateIsCommitId(current) || !updateIsCommitId(latest)) {
        snprintf(error, error_size,
                 "Cannot establish update order for an unrecognized or local build.");
        return result;
    }

    /* compare/base...head: ahead means the release is newer; behind
     * means the installed build is newer. Diverged is NOT an upgrade. */
    n = snprintf(path, sizeof(path),
                 SELF_UPDATE_API_PATH "/compare/%s...%s?per_page=1&page=2",
                 current, latest);
    if (n <= 0 || n >= (int)sizeof(path)) {
        snprintf(error, error_size, "Commit comparison URL was too long.");
        return result;
    }

    memset(&response, 0, sizeof(response));
    if (updateRequest("Comparing installed and latest builds", path, headers,
                       ca_path, &response, error, error_size) < 0)
        return result;
    if (response.status != 200 ||
        !releaseJsonString(response.body, "status", status, sizeof(status))) {
        snprintf(error, error_size,
                 "GitHub did not provide a valid commit ancestry comparison (HTTP %d).",
                 response.status);
    } else if (!strcmp(status, "ahead")) {
        result = UPDATE_RELATION_NEWER;
    } else if (!strcmp(status, "behind")) {
        result = UPDATE_RELATION_OLDER;
    } else if (!strcmp(status, "identical")) {
        result = UPDATE_RELATION_SAME;
    } else if (!strcmp(status, "diverged")) {
        result = UPDATE_RELATION_DIVERGED;
    } else {
        snprintf(error, error_size, "GitHub returned an unknown commit relationship.");
    }
    httpsResponseFree(&response);
    return result;
}

/* End the shared check overlay before opening any result dialog. */
static void updateCheckMessage(int icon, const char *title, const char *body, const char *detail)
{
	dashLoadingEnd();
	dashModalMessage(icon, title, body, detail);
}

static void checkUpdates(const char *ca_path)
{
	HttpsResponse response;
	char error[192], latest[80], asset_digest[80], updated[32], body[320];
	const char headers[] =
	    "User-Agent: Launchstation-PS2\r\n"
	    "Accept: application/vnd.github+json\r\n";
	int same = 0;

	memset(&response, 0, sizeof(response));
	error[0] = latest[0] = asset_digest[0] = '\0';
	if (updateRequest("Checking for Launchstation updates",
	                  SELF_UPDATE_API_PATH "/releases/tags/latest",
	                  headers, ca_path, &response, error, sizeof(error)) < 0) {
		updateCheckMessage(DI_WARNING, "Update check failed",
		                 error[0] ? error : "GitHub could not be reached.", NULL);
		return;
	}

	if (response.status != 200 ||
	    !releaseJsonString(response.body, "target_commitish", latest, sizeof(latest)) ||
	    !releaseAssetDigest(response.body, SELF_UPDATE_ASSET,
	                        asset_digest, sizeof(asset_digest))) {
		snprintf(body, sizeof(body), "GitHub returned HTTP %d or an unexpected release response.", response.status);
		httpsResponseFree(&response);
		updateCheckMessage(DI_WARNING, "Update check failed", body, NULL);
		return;
	}
	releaseUpdateTime(response.body, updated, sizeof(updated));
	httpsResponseFree(&response);

	if (strcmp(GIT_HASH, "local") != 0 && strlen(GIT_HASH) <= strlen(latest) &&
	    !strncmp(latest, GIT_HASH, strlen(GIT_HASH)))
		same = 1;

	if (same) {
		snprintf(body, sizeof(body), "This build (%.7s) matches the latest release.\nUpdated: %s", GIT_HASH, updated);
		updateCheckMessage(DI_CHECK, "Launchstation is up to date", body, NULL);
	} else {
		char install_result[384];
		int installed, relation;

		error[0] = '\0';
		relation = updateCommitRelation(GIT_HASH, latest, ca_path, headers,
		                                error, sizeof(error));
		if (relation == UPDATE_RELATION_SAME || relation == UPDATE_RELATION_OLDER) {
			snprintf(body, sizeof(body),
			         "Installed: %.7s\nLatest: %.7s\nUpdated: %s\n\nNo newer release is available.",
			         GIT_HASH, latest, updated);
			updateCheckMessage(DI_CHECK, "No newer release available", body, NULL);
			return;
		}
		if (relation == UPDATE_RELATION_DIVERGED) {
			updateCheckMessage(DI_WARNING, "Release is on another commit history",
			                 "The published release is not a verified descendant of this build. Automatic replacement was blocked.",
			                 "Use a complete ZIP/PSU package to change builds manually.");
			return;
		}
		if (relation != UPDATE_RELATION_NEWER) {
			updateCheckMessage(DI_WARNING, "Could not verify update order",
			                 error[0] ? error : "Unable to compare installed and published commits.",
			                 "No files were changed. Update manually only after checking the release.");
			return;
		}

		snprintf(body, sizeof(body),
		         "Current: %.7s\nLatest: %.7s\nUpdated: %s\n\nInstall this newer build and refresh its bundled assets?",
		         GIT_HASH, latest, updated);
		dashLoadingEnd();
		if (!dashModalConfirm("A newer Launchstation build is available",
		                      body, "Install update", 0))
			return;

		install_result[0] = '\0';
		dashLoadingBegin("Downloading and verifying Launchstation update");
		installed = selfUpdateInstall(ca_path, asset_digest, install_result, sizeof(install_result));
		dashLoadingEnd();
		if (installed == 0) {
			if (dashModalConfirm("Update installed",
			                     install_result[0] ? install_result : "The update was installed.", "Launch", 0)) {
				DashApp app;
				memset(&app, 0, sizeof(app));
				dashStrCopy(app.path, wleBootElfPath(), sizeof(app.path));
				dashStrCopy(app.title, "Launchstation", sizeof(app.title));
				dashLaunchApp(&app, 0);
			}
		} else {
			dashModalMessage(DI_WARNING, "Update was not installed",
			                 install_result[0] ? install_result : "The update failed.",
			                 "The updater stages and verifies the complete download before changing the running ELF.");
		}
	}
}

void dashToolsCheckUpdates(void)
{
	char ca_path[MAX_PATH], body[160];
	unsigned ca_size;
	unsigned char *ca_data;

	if (!updateIsCommitId(GIT_HASH)) {
		snprintf(body, sizeof(body),
		         "This ELF identifies its commit as '%.7s'. Update checks need a usable Git commit ID.",
		         GIT_HASH);
		dashModalMessage(DI_WARNING, "Update check needs build information", body,
		                 "Install a complete release package built with commit information, then restart Launchstation.");
		return;
	}

	/* CA/device access and network stack changes use synchronous IOP RPCs.
	 * Finish queued IO and any root-card status request before starting. */
	dashLoadingBegin("Checking for Launchstation updates");
	if (!dashWorkerAwaitAll("Checking for Launchstation updates")) {
		dashLoadingEnd();
		return;
	}
	dashLoadingSetCancel(0);
	filerRootMcPollIdle();

	/* Snapshot the chosen CA before network startup can switch IOP stacks. */
	dashHttpsCaPath(ca_path, sizeof(ca_path));
	ca_data = httpsLoadCaBundle(ca_path, &ca_size);
	if (!ca_data) {
		updateCheckMessage(DI_WARNING, "Update check needs the CA bundle",
		                   "Could not read the HTTPS CA bundle.",
		                   ca_path[0] ? ca_path : "Embedded CA bundle");
		return;
	}
	if (!ensureDashboardIpNetworkReady()) {
		free(ca_data);
		updateCheckMessage(DI_WARNING, "Update check unavailable",
		                   dashboardIpNetworkError(), NULL);
		return;
	}

	httpsSetCaBundle(ca_data, ca_size);
	checkUpdates(ca_path);
	httpsSetCaBundle(NULL, 0);
	free(ca_data);
}
#else
void dashToolsCheckUpdates(void)
{
	dashModalMessage(DI_INFO, "Update checking unavailable",
	                 "This build does not include native HTTPS support.", NULL);
}
#endif


/* Explicit hardware diagnostic for two connected USB drives. Never called by
 * normal device discovery and never modifies global USB mount discovery.
 * A wedged IOP fileXio RPC cannot be cancelled; warn before every probe. */
static void dashToolsUsbUnitDiagnostics(void)
{
	static const char *const choices[] = {
		"Show cached units",
		"Probe logical unit 0 once",
		"Probe logical unit 1 once"
	};
	char path[12], status[96], body[240];
	iox_stat_t stat;
	int choice = dashModalChoice("USB unit diagnostics", choices, 3, 0);
	int mask, result;

	if (choice < 0 || choice > 2)
		return;
	if (choice != 0 && !dashModalConfirm("Probe one USB unit?",
	                      "A single synchronous USB filesystem request may freeze a failing console. No automatic IOP reset or timeout can interrupt it. Continue?",
	                      "Probe once", 0))
		return;
	if (!dashWorkerAwaitAll("Finishing background storage work"))
		return;
	/* Worker/file operations must finish before accessing synchronous IOP
	 * fileXio, and libmc may still have a pending EE-side status RPC. */
	filerRootMcPollIdle();
	dashLoadingBegin("Preparing USB diagnostic");
	if (!isUsbMassStackLoaded())
		loadUsbModules();
	if (!isUsbMassStackLoaded()) {
		dashLoadingEnd();
		dashModalMessage(DI_WARNING, "USB driver unavailable",
		                 "USB modules could not be started. No filesystem probe was issued.", NULL);
		return;
	}
	if (choice == 0) {
		mask = filerUsbDriveMask();
		dashLoadingEnd();
		snprintf(body, sizeof(body),
		         "Last recorded units: %s%s%s. This is cached state only; no USB root probe was issued.",
		         (mask & 1) ? "unit 0" : "",
		         ((mask & 3) == 3) ? ", " : "",
		         (mask & 2) ? "unit 1" : ((mask & 1) ? "" : "none confirmed"));
		dashModalMessage(DI_INFO, "USB cached units", body, NULL);
		return;
	}
#ifdef EXFAT
	snprintf(path, sizeof(path), "usb%c:/", (char)('0' + choice - 1));
#else
	snprintf(path, sizeof(path), "mass%c:/", (char)('0' + choice - 1));
#endif
	snprintf(status, sizeof(status), "Checking USB root %s", path);
	/* Present this exact unit before the blocking RPC, so the last frame
	 * identifies the stuck request even if the pad/IOP becomes unresponsive. */
	dashLoadingFrame(status, 0, 0);
	DPRINTF("[USB diagnostic] begin %s\n", path);
	memset(&stat, 0, sizeof(stat));
	result = fileXioGetStat(path, &stat);
	DPRINTF("[USB diagnostic] end %s result=%d\n", path, result);
	dashLoadingEnd();
	snprintf(body, sizeof(body),
	         "%s returned %d (%s). One logical unit was probed, not the other. A successful root stat does not prove file reads or power stability.",
	         path, result, result >= 0 ? "root responded" : "root unavailable / error");
	dashModalMessage(result >= 0 ? DI_CHECK : DI_WARNING,
	                 "Single-unit USB probe result", body,
	                 "Logical USB units are not guaranteed to match physical ports.");
}

static void runTool(const Tool *t)
{
	if (!toolAvailable(t)) {
		dashToast(DASH_TOAST_WARN, "This tool is unavailable on this console or build");
		return;
	}
	if (t->confirm) {
		char body[200];
		const char *action_label = t->confirm == 2 ? t->name : "Continue";
		if (t->action == TA_MISC &&
		    (t->misc_offset == MISC(Misc_PS2Browser) || t->misc_offset == MISC(Misc_OSDSYS)))
			action_label = "Leave";
		snprintf(body, sizeof(body), "%s", t->desc);
		if (!dashModalConfirm(t->name, body, action_label, t->confirm == 2))
			return;
	}
	switch (t->action) {
		case TA_MISC:
			dashRunConfiguredCommand((const char *)setting + t->misc_offset);
			break;
		case TA_BROWSER:
			dashNavigateFilesTab(NULL);
			break;
		case TA_EDITOR:
			dashOpenTextEditor(NULL);
			break;
		case TA_CDVD_RIPPER:
			dashCdvdRipper();
			break;
		case TA_USB_DIAG:
			dashToolsUsbUnitDiagnostics();
			break;
		case TA_CHECK_UPDATES:
			dashToolsCheckUpdates();
			break;
		case TA_HDD_EXPLOIT:
			dashHddExploitInstaller();
			break;
	}
}

static const Tool *findToolPath(const char *path)
{
	const size_t prefix = sizeof(DASH_TOOLS_DIR) - 1;
	if (strncasecmp(path, DASH_TOOLS_DIR, prefix))
		return NULL;

	for (unsigned i = 0; i < sizeof(all_tools) / sizeof(all_tools[0]); i++) {
		const Tool *tool = &all_tools[i];
		if (tool->action != TA_HEADER && !stricmp(path + prefix, tool->name))
			return tool;
	}
	return NULL;
}

int DashIsToolPath(const char *path)
{
	return findToolPath(path) != NULL;
}

int DashRunToolPath(const char *path)
{
	const Tool *tool = findToolPath(path);
	if (tool == NULL)
		return 0;
	runTool(tool);
	return 1;
}

static void tPage(int direction)
{
	int first = 0, last = NTOOLS - 1, next;
	int rows = (int)((DASH_PANE_B - 102.0f + 3.0f) / DASH_LIST_ROW_H);
	while (first < NTOOLS && tools[first].action == TA_HEADER) first++;
	while (last >= first && tools[last].action == TA_HEADER) last--;
	if (first > last) return;
	if (direction < 0 && tsel == first) next = last;
	else if (direction > 0 && tsel == last) next = first;
	else {
		next = listPageIndex(tsel, NTOOLS, rows, direction);
		if (next < first) next = first;
		if (next > last) next = last;
		while (tools[next].action == TA_HEADER) next += direction;
	}
	if (next != tsel) dashUiFocusPoke();
	if ((direction < 0 && next > tsel) || (direction > 0 && next < tsel)) {
		tsel_anim = (float)next;
		ttop_anim = -1.0f;
	}
	tsel = next;
}

static void toolsInput(const DashInput *in)
{
	int wrapped = 0;

	if (in->pressed & DASH_IN_UP)
		wrapped |= tMove(-1);
	if (in->pressed & DASH_IN_DOWN)
		wrapped |= tMove(1);
	if (in->pressed & (DASH_IN_L2 | DASH_IN_LEFT))
		tPage(-1);
	if (in->pressed & (DASH_IN_R2 | DASH_IN_RIGHT))
		tPage(1);
	if (wrapped)
		tsel_anim = (float)tsel;
	if (in->pressed & DASH_IN_OK)
		runTool(&tools[tsel]);
}

static void toolsUpdate(float dt)
{
	tsel_anim = dashApproach(tsel_anim, (float)tsel, 14.0f * dashAnimSpeed(), dt);
}

static void drawEditorExtensions(float x, float y, float width)
{
	char list[128] = "";
	size_t used = 0;
	for (const char *const *ext = textEditorFileExtensions(); *ext; ext++) {
		int n = snprintf(list + used, sizeof(list) - used, "%s.%s", used ? ", " : "", *ext);
		if (n < 0 || (size_t)n >= sizeof(list) - used)
			break;
		used += n;
	}
	dashText(x, y, "Supported extensions", DASH_FS_CAPTION, DASH_C_ACCENT);
	dashTextWrap(x, y + 20, width, 5, list, DASH_FS_CAPTION, DASH_C_TEXT2, 19);
}

static void toolsDraw(void)
{
	const float lx = DASH_SAFE_L, ly = 102, row_h = DASH_LIST_ROW_H, lw = 300;
	const float pane_y = 98.0f, pane_h = DASH_PANE_B - pane_y;
	const int rows = (int)((DASH_PANE_B - ly + 3.0f) / row_h);
	const Tool *t = &tools[tsel];
	int i;

	dashDrawSectionTitle(lx, 68, "Tools", "everything Launchstation can do");
	ttop = listCenteredTop(tsel, NTOOLS, rows);
	ttop_anim = listSlideTop(ttop_anim, ttop, tsel, NTOOLS, rows,
	                         dashApproach(0.0f, 1.0f, 14.0f * dashAnimSpeed(), dashFrameDelta()));
	if (tsel_anim < 0 || tsel_anim >= NTOOLS)
		tsel_anim = (float)tsel;

	dashDrawPanelBox(lx - 6, pane_y, lw + 12, pane_h, 14);
	dashGfxScissor(lx - 6, pane_y, lw + 12, pane_h);
	{
		float fy = ly + (tsel_anim - ttop_anim) * row_h;
		dashDrawSelection(lx, fy, lw, row_h - 3, 9, 1.0f);
	}
	for (i = (int)ttop_anim; i < NTOOLS && i < ttop_anim + rows; i++) {
		float y = ly + (i - ttop_anim) * row_h;

		if (tools[i].action == TA_HEADER) {
			dashText(lx + 8, y + 7, tools[i].name, DASH_FS_CAPTION, DASH_C_ACCENT);
			continue;
		}
		dashIcon(tools[i].icon, lx + 10, y + 2, 16, dashItemColor(i == tsel));
		dashTextFit(lx + 34, y + 0.0f, lw - 44, tools[i].name, DASH_FS_SMALL, dashItemColor(i == tsel));
		if (tools[i].confirm == 2 || tools[i].note)
			dashGlow(lx + lw - 14, y + 10.5f, 4, 4, tools[i].confirm == 2 ? DASH_C_DANGER : DASH_C_WARM);
	}
	dashGfxScissorReset();
	dashDrawScrollbar(lx + lw + 10, ly, DASH_PANE_B - ly, ttop_anim, rows, NTOOLS);

	{
		float dx = lx + lw + 24, dy = pane_y, dw = DASH_PANE_R - dx, dh = pane_h;

		dashDrawCard(dx, dy, dw, dh, 16);
		dashAccentGlow(dx + dw * 0.5f, dy + 66, 80, 60, 1.0f);
		dashIcon(t->icon, dx + dw * 0.5f - 30, dy + 34, 60, DASH_C_TEXT);
		dashTextCenter(dx + dw * 0.5f, dy + 108, t->name, DASH_FS_BODY, DASH_C_TEXT);
		dashTextWrap(dx + 16, dy + 142, dw - 32, 4, t->desc, DASH_FS_CAPTION, DASH_C_TEXT2, 19);
		if (t->action == TA_EDITOR)
			drawEditorExtensions(dx + 16, dy + 204, dw - 32);
		if (t->note) {
			DashColor wb = dashColorScale(DASH_C_WARM, 0.24f);
			wb.a = 130;
			dashPanel(dx + 12, dy + dh - 64, dw - 24, 52, 10, wb);
			dashRect(dx + 12, dy + dh - 64, 3, 52, dashColorA(DASH_C_WARM, 0.8f));
			dashIcon(DI_WARNING, dx + 20, dy + dh - 54, 16, DASH_C_WARM);
			dashTextWrapScrollTimed(dx + 42, dy + dh - 58, dw - 62, 36, t->note,
			                        DASH_FS_CAPTION * 0.95f, DASH_C_WARM, 18, dashUiFocusAge());
		}
	}
}

static void toolsHints(void)
{
	DashHint h[1];

	h[0].button = dashOkIcon(), h[0].key = NULL, h[0].label = "Open";
	dashDrawHints(h, 1);
}

const DashScreen dashToolsScreen = {toolsEnter, toolsInput, toolsUpdate, toolsDraw, toolsHints};
//--------------------------------------------------------------
//End of file: dash_tools.c
//--------------------------------------------------------------
