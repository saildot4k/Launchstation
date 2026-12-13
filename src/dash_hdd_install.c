#include "dash_internal.h"
#include "hdd_install.h"
#include "init.h"
#include "filer_shared.h"
#include "hdd_install_recovery.h"
#include "dash_sound.h"

static const char *debug_fault_stage;

const char *dashHddInstallChoiceTitle(const HddInstall *in, unsigned choice, const char *title, char *out, size_t size)
{
    if (!(in->flags & HDD_INSTALL_JAIL_SOFTWARE)) return title;
    unsigned count = in->flags & HDD_INSTALL_PSBBN ? HDD_CHOICE_COUNT : HDD_CHOICE_RESERVE;
    snprintf(out, size, "Choice %u of %u: %s", choice, count, title);
    return out;
}

int dashHddInstallGameCore(HddInstall *in, const char *title)
{
    static const char *const cores[] = {"Neutrino (RiptOPL)", "OPL (RiptOPL)"};
    int selected = dashModalSelect(title, cores, 2, 0);
    if (selected < 0) return 0;
    in->game_launcher = selected ? HDD_GAME_RIPTOPL : HDD_GAME_RIPTOPL_NEUTRINO;
    return 1;
}

int dashHddInstallChoose(HddInstall *in, int jail)
{
    memset(in, 0, sizeof(*in)); in->jail = jail;
#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
#ifndef EXFAT
    if (jail) return 1; /* no ATA filesystem driver in this build */
#endif
    {
        static const char *const profiles[] = {
            "No software, format only",
            "Install HOSDMenu and supporting apps"
        };
        static const DashMenuItem jail_profiles[] = {
            {-1, "No software, format only", NULL, 0},
            {-1, "PSBBN DP, HOSDMenu", "EXPERIMENTAL", 0},
            {-1, "HOSDMenu", NULL, 0}
        };
        int selected = jail ? dashModalMenu("Software after formatting", NULL, jail_profiles, sizeof(jail_profiles) / sizeof(jail_profiles[0]), 0) :
                              dashModalSelect("Software after formatting", profiles, 2, 0);
        if (selected < 0) return 0;
        if (selected) in->flags = HDD_INSTALL_HOSD | HDD_INSTALL_APPS;
        if (jail && selected) in->flags |= selected == 1 ? HDD_INSTALL_PSBBN : HDD_INSTALL_JAIL_HOSD;
        if (in->flags & HDD_INSTALL_PSBBN) {
            dashModalMessage(DI_INFO, "PSBBN DP installation",
                "PSBBN DP requires a Sony Network Adapter. Third party clones are not compatible (Example: GameStar). HOSDMenu, is installed as well which does not have this limitation.", NULL);
        }
        if (in->flags & HDD_INSTALL_JAIL_SOFTWARE) {
            char title[128];
            if (!dashHddInstallGameCore(in, dashHddInstallChoiceTitle(in, HDD_CHOICE_LAUNCHER, "Default PS2 game core", title, sizeof(title))))
                return 0;
        }
    }
#endif
    return 1;
}

#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
static int installSize(HddInstall *in, unsigned choice, const char *label, unsigned maximum, int optional)
{
    char labels[7][24], title[128];
    DashMenuItem items[7];
    int count = optional, selected;
    if (optional) items[0] = (DashMenuItem){-1, "Do not install PS2 Linux", NULL, 0};
    for (unsigned mb = 1024; mb <= maximum && count < 6 + optional; mb *= 2) {
        snprintf(labels[count], sizeof(labels[count]), "%u GiB", mb / 1024);
        items[count] = (DashMenuItem){-1, labels[count], NULL, 0}; count++;
    }
    if (!count) return -1;
    selected = dashModalMenu(dashHddInstallChoiceTitle(in, choice, label, title, sizeof(title)),
                            optional ? "Requires a USB keyboard; adds a 2 GiB system partition." : NULL, items, count, 0);
    return selected < 0 ? -1 : optional && !selected ? 0 : 1024 << (selected - optional);
}
#endif
int dashHddInstallConfigure(HddInstall *in, unsigned max_extent)
{
#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
    int value;
    value = installSize(in, HDD_CHOICE_MUSIC, "Music partition size", max_extent, 0);
    if (value < 0) return 0;
    in->music_mb = value;
    value = installSize(in, HDD_CHOICE_CONTENTS, "Contents partition size", max_extent, 0);
    if (value < 0) return 0;
    in->contents_mb = value;
    unsigned maximum = max_extent < 8192u ? max_extent : 8192u;
    value = installSize(in, HDD_CHOICE_LINUX, "Standalone PS2 Linux", maximum, 1);
    if (value < 0) return 0;
    in->flags &= ~HDD_INSTALL_PS2LINUX;
    in->linux_home_mb = 0;
    if (value) {
        in->linux_home_mb = value;
        in->flags |= HDD_INSTALL_PS2LINUX;
    }
    return 1;
#else
    (void)in; (void)max_extent; return 0;
#endif
}

/* Preserve the CA file before formatting, including when Launchstation and
 * its settings were loaded from the drive that is about to be erased. */
#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
typedef struct {
    HddInstall *install;
    HddInstallLanguage languages[HDD_INSTALL_LANGUAGES];
    int count;
} InstallSources;
static void checkInstallSources(void *context)
{
    InstallSources *sources = context;
    sources->count = sources->install->flags & HDD_INSTALL_PSBBN ?
        hddInstallLanguageChoices(sources->install, sources->languages, HDD_INSTALL_LANGUAGES) :
        hddInstallCheckHosdSources(sources->install);
}
#endif
int dashHddInstallPrepare(HddInstall *in)
{
#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
    if (!in->flags) return 1;
    if (!dashWorkerAwaitAll("Preparing installer")) return 0;
    dashHttpsCaPath(in->ca_path, sizeof(in->ca_path));
    if (hddInstallLoadCa(in) < 0) {
        dashModalMessage(DI_WARNING, "Installer needs the CA bundle",
            "Could not read the HTTPS CA bundle.", in->ca_path[0] ? in->ca_path : "Embedded CA bundle");
        return 0;
    }
    hddInstallLog("Preparing network stack");
    if (!dashPrepareHttpsNetwork()) {
        snprintf(in->error, sizeof(in->error), "%s", dashboardIpNetworkError());
        if (!hddInstallLogEnabled()) dashModalMessage(DI_WARNING, "Internet unavailable", in->error, NULL);
        hddInstallRelease(in); return 0;
    }
    int psbbn = !!(in->flags & HDD_INSTALL_PSBBN);
    InstallSources choices = {.install = in, .count = -EIO};
    if (psbbn || !(in->flags & HDD_INSTALL_EXISTING)) {
        const char *activity = psbbn ? "Reading PSBBN languages" : "Checking HOSDMenu download sources";
        /* Network setup can reset audsrv. Restart it before submitting the job. */
        dashSoundMaintain();
        int id = dashWorkerSubmit(activity, DASH_JOB_VISIBLE, checkInstallSources, NULL, &choices);
        if (id < 0 || !dashHddInstallAwait(id, activity, 0) || choices.count < 0 || (psbbn && !choices.count)) {
            if (!in->error[0]) snprintf(in->error, sizeof(in->error), "Could not check download sources. The HDD has not been changed.");
            if (!hddInstallLogEnabled()) dashModalMessage(DI_WARNING, "Download sources unavailable", in->error, NULL);
            hddInstallRelease(in); return 0;
        }
    }
    if (psbbn) {
        const char *labels[HDD_INSTALL_LANGUAGES];
        int initial = 0, selected;
        char title[128];
        for (int i = 0; i < choices.count; i++) {
            labels[i] = choices.languages[i].name;
            if (!strcmp(choices.languages[i].code, "eng")) initial = i;
        }
        hddInstallLogPauseElapsed(1);
        const char *language_title = in->flags & HDD_INSTALL_EXISTING ? "PSBBN language" :
            dashHddInstallChoiceTitle(in, HDD_CHOICE_LANGUAGE, "PSBBN language", title, sizeof(title));
        selected = dashModalSelect(language_title, labels, choices.count, initial);
        hddInstallLogPauseElapsed(0);
        if (selected < 0) { hddInstallRelease(in); return -ECANCELED; }
        in->language = choices.languages[selected];
        hddInstallLog("PSBBN language: %s (%s); repository %.7s", in->language.name, in->language.code, in->commit);
    }
    hddInstallOverall(1, 1);
    return 1;
#else
    (void)in;
    return 0;
#endif
}

int dashHddInstallPrepareStorage(HddInstall *in)
{
#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
    /* Formatting resets the IOP. Restore networking and the HDD stack
     * (including ATA_BD in exFAT builds) before opening the staging folder. */
    hddInstallLog("Preparing network stack");
    /* A fresh software install already checked the clock before formatting.
     * Resumes and standalone app installs enter here directly. */
    int first_connection = in->resumed || !in->flags;
    if (!(first_connection ? dashPrepareHttpsNetwork() : ensureDashboardIpNetworkReady())) {
        snprintf(in->error, sizeof(in->error), "%s", dashboardIpNetworkError());
        return -EIO;
    }
    hddInstallLog("Loading HDD/PFS modules");
    if (!loadHddModules()) return -ENODEV;
    if (!in->resumed) in->stage_on_ata = in->jail;
    if (in->flags & HDD_INSTALL_EXISTING) {
        snprintf(in->stage, sizeof(in->stage), "%s", in->stage_on_ata ? HDD_INSTALL_EXISTING_ATA : "pfs2:/" HDD_INSTALL_EXISTING_DIR);
        hddInstallLog("Installer cache: %s", in->stage);
    } else if (in->stage_on_ata) {
        snprintf(in->stage, sizeof(in->stage), "%s", HDD_INSTALL_ATA_TEMP);
        hddInstallLog("Installer cache: %s", HDD_INSTALL_ATA_TEMP);
    } else {
        const char *dir = in->jail ? HDD_INSTALL_PFS_TEMP_DIR : HDD_INSTALL_APA_TEMP_DIR;
        snprintf(in->stage, sizeof(in->stage), "pfs2:/%s", dir);
        hddInstallLog("Installer cache: hdd0:__common:pfs:/%s", dir);
    }
    return 0;
#else
    (void)in;
    return -ENOSYS;
#endif
}

/* A healthy, planned reboot before local installation discards the download
 * network stack. The download worker has saved its checkpoint, closed files,
 * unmounted staging and flushed the disk before this UI-thread handoff. */
int dashHddInstallPrepareExtraction(HddInstall *in)
{
#ifdef NO_IOP_RESET
    snprintf(in->error, sizeof(in->error), "Archive extraction requires IOP reset support. Cached downloads are retained.");
    return -ENOSYS;
#else
    int ret;
    if (!dashWorkerAwaitAll("Preparing archive extraction")) {
        snprintf(in->error, sizeof(in->error), "Could not finish pending I/O before the planned IOP reboot. Cached downloads are retained.");
        return -EBUSY;
    }
    unsigned before = getIopResetGeneration();
    hddInstallLog("PLANNED IOP reset: downloads closed; preparing local archive extraction");
    hddInstallProgress("Restarting IOP before archive extraction", 0, 0);
    rebootInstallerIopForExtraction();
    if (getIopResetGeneration() == before) ret = -EIO;
    else if (!loadHddModules()) ret = -ENODEV;
    else ret = hddFormatLoad();
    hddInstallLog("Local installation stack rc=%d; IOP generation=%u; networking left unloaded", ret, getIopResetGeneration());
    if (ret < 0) snprintf(in->error, sizeof(in->error), "Could not prepare local storage after the planned IOP reboot (error %d). Cached downloads are retained.", ret);
    return ret;
#endif
}

/* Installation log. The loading-view callback only draws; controller
 * polling belongs to the normal wait/review loops, never RPC wait frames. */
static DashLoadingView debug_previous_view;
static int debug_open, debug_review, debug_result, debug_update, debug_rows = 8;
static int debug_top = -1, debug_fault;

static void debugInput(const DashInput *in)
{
    HddInstallLogSnapshot snapshot;
    int top, tail;
    hddInstallLogSnapshot(&snapshot);
    tail = (int)snapshot.next - debug_rows;
    if (tail < (int)snapshot.first) tail = snapshot.first;
    top = debug_top < 0 ? tail : debug_top;
    if (in->pressed & DASH_IN_UP) top--;
    if (in->pressed & DASH_IN_DOWN) top++;
    if (in->pressed & DASH_IN_LEFT) top -= debug_rows;
    if (in->pressed & DASH_IN_RIGHT) top += debug_rows;
    if (top < (int)snapshot.first) top = snapshot.first;
    debug_top = top >= tail || (in->pressed & DASH_IN_FAV) ? -1 : top;
}
/* Use the dashboard coordinate space for text and clipping. PAL/576p
 * scale the vertical axis only. Keep the scrollbar outside the text. */
static float debugPanelWidth(void)
{
    return (SCREEN_WIDTH < DASH_VW ? SCREEN_WIDTH : DASH_VW) - 40;
}
static float debugLogWidth(void)
{
    return debugPanelWidth() - 54;
}

static void debugDraw(const char *title)
{
    HddInstallLogSnapshot snapshot;
    const float x = 20, y = 20, w = debugPanelWidth(), h = DASH_VH - 40;
    const float log_width = debugLogWidth();
    const float hints_y = y + h - 50;
    char line[HDD_INSTALL_LOG_COLS], counters[160];
    unsigned first, tail;
    float hx;
    int failed = debug_fault || (debug_review && debug_result < 0);
    hddInstallLogSnapshot(&snapshot);
    const char *stage = debug_fault ? debug_fault_stage :
                        !debug_review && snapshot.idle >= 1000 ? hddFormatRawStage() : NULL;
    const float log_offset = stage ? 20 : 0;
    const float log_y = y + 178 + log_offset;
    debug_rows = (int)((hints_y - 10 - log_y) / 24);
    if (debug_rows < 1) debug_rows = 1;
    tail = snapshot.next > (unsigned)debug_rows ? snapshot.next - debug_rows : 0;
    if (tail < snapshot.first) tail = snapshot.first;
    if (debug_top >= 0 && debug_top < (int)snapshot.first) debug_top = snapshot.first;
    if (debug_top >= 0 && debug_top > (int)tail) debug_top = tail;
    first = debug_top < 0 ? tail : (unsigned)debug_top;
    if (debug_fault) {
        dashGfxBeginFrame();
        dashRect(0, 0, DASH_VW, DASH_VH, DC(0, 0, 0, 255));
    } else {
        dashRenderScene();
        dashModalBackdrop(1);
    }
    dashModalPanel(x, y, w, h, 1);
    dashIcon(failed ? DI_WARNING : debug_review ? DI_CHECK : DI_HDD,
             x + 20, y + 18, 22, failed ? DASH_C_DANGER : DASH_C_ACCENT);
    dashTextFit(x + 52, y + 18, w - 90, title, DASH_FS_LABEL, DASH_C_TEXT);
    if (!debug_review && !debug_fault) dashDrawSpinner(x + w - 24, y + 29, 7, DASH_C_ACCENT);
    snprintf(counters, sizeof(counters), "Overall (estimated): %u%% | %s", snapshot.overall / 10, snapshot.phase);
    dashTextFit(x + 20, y + 48, w - 40, counters, DASH_FS_SMALL, DASH_C_TEXT2);
    dashRect(x + 20, y + 68, w - 40, 5, dashColorA(DASH_C_TEXT3, 0.3f));
    dashRect(x + 20, y + 68, (w - 40) * dashClampf(snapshot.overall / 1000.0f, 0, 1), 5, DASH_C_ACCENT);
    int cancel = debug_review || debug_fault ? HDD_INSTALL_CANCEL_DISABLED : hddInstallCancelState();
    const char *status = snapshot.status;
    if (cancel == HDD_INSTALL_PAUSE_REQUESTED) status = "Pausing after the current operation...";
    if (cancel == HDD_INSTALL_CANCEL_CONFIRMED) status = "Stopping installation...";
    dashTextFit(x + 20, y + 82, w - 40, status, DASH_FS_SMALL, DASH_C_TEXT2);
    dashRect(x + 20, y + 104, w - 40, 5, dashColorA(DASH_C_TEXT3, 0.3f));
    if (snapshot.total > 0)
        dashRect(x + 20, y + 104, (w - 40) * dashClampf(snapshot.done / (float)snapshot.total, 0, 1), 5, DASH_C_ACCENT);
    else if (!debug_review && !debug_fault) {
        float part = (snapshot.elapsed % 1600) / 1600.0f;
        dashRect(x + 20 + (w - 40) * 0.8f * part, y + 104, (w - 40) * 0.2f, 5, DASH_C_ACCENT);
    }
    if (snapshot.total > 0)
        snprintf(counters, sizeof(counters), "Elapsed %u:%02u | Last update %u s ago | %d / %d",
                 (unsigned)(snapshot.elapsed / 60000), (unsigned)(snapshot.elapsed / 1000 % 60),
                 (unsigned)(snapshot.idle / 1000), snapshot.done, snapshot.total);
    else
        snprintf(counters, sizeof(counters), "Elapsed %u:%02u | Last update %u s ago | %s",
                 (unsigned)(snapshot.elapsed / 60000), (unsigned)(snapshot.elapsed / 1000 % 60),
                 (unsigned)(snapshot.idle / 1000), debug_review || debug_fault ? "Stopped" : "Working...");
    dashTextFit(x + 20, y + 116, w - 40, counters, DASH_FS_SMALL, DASH_C_TEXT2);
    if (snapshot.io[0]) dashTextFit(x + 20, y + 138, w - 40, snapshot.io, DASH_FS_SMALL, debug_fault ? DASH_C_DANGER : DASH_C_TEXT3);
    if (stage) {
        snprintf(counters, sizeof(counters), "Last IOP stage: %s", stage);
        dashTextFit(x + 20, y + 159, w - 40, counters, DASH_FS_SMALL, debug_fault ? DASH_C_DANGER : DASH_C_TEXT3);
    }
    snprintf(counters, sizeof(counters), "%s log: lines %u-%u of %u%s",
             debug_update ? "Update" : "Installation", first + 1,
             first + debug_rows < snapshot.next ? first + debug_rows : snapshot.next,
             snapshot.next, debug_top < 0 ? " (live)" : " (scrolling)");
    dashText(x + 20, y + 160 + log_offset, counters, DASH_FS_CAPTION, DASH_C_TEXT3);
    dashGfxScissorPush(x + 20, log_y, log_width, debug_rows * 24);
    for (int row = 0; row < debug_rows && first + row < snapshot.next; row++) {
        int danger;
        if (!hddInstallLogRead(first + row, line, &danger)) continue;
        dashTextFit(x + 20, log_y + row * 24, log_width, line, DASH_FS_SMALL,
                    danger ? DASH_C_DANGER : DASH_C_TEXT);
    }
    dashGfxScissorPop();
    dashDrawScrollbar(x + w - 16, log_y, debug_rows * 24,
                      (float)(first - snapshot.first), debug_rows, snapshot.next - snapshot.first);
    hx = x + 20;
    hx += dashDrawButton(hx, hints_y, DI_BTN_UP, NULL);
    hx += dashDrawButton(hx, hints_y, DI_BTN_DOWN, NULL) + 4;
    hx = dashTextS(hx, dashButtonTextY(hints_y, DASH_FS_SMALL), "Log", DASH_FS_SMALL, DASH_C_TEXT2) + 16;
    hx += dashDrawButton(hx, hints_y, -1, "LEFT/RIGHT") + 4;
    hx = dashTextS(hx, dashButtonTextY(hints_y, DASH_FS_SMALL), "Page", DASH_FS_SMALL, DASH_C_TEXT2) + 16;
    hx += dashDrawButton(hx, hints_y, DI_BTN_SQUARE, NULL) + 4;
    hx = dashTextS(hx, dashButtonTextY(hints_y, DASH_FS_SMALL), "Latest", DASH_FS_SMALL, DASH_C_TEXT2) + 16;
    if (debug_review) dashModalHintRow(hx, hints_y, dashOkIcon(), "Close", -1, NULL);
    else if (cancel == HDD_INSTALL_CANCEL_READY)
        dashModalHintRow(hx, hints_y, -1, NULL, dashBackIcon(), "Cancel install");
    if (debug_fault)
        snprintf(counters, sizeof(counters), "Log in memory. Restart the console to resume installation.");
    else if (snapshot.disk_error)
        snprintf(counters, sizeof(counters), "Log write error %d; messages remain in RAM", snapshot.disk_error);
    else if (snapshot.path[0]) snprintf(counters, sizeof(counters), "Log: %.150s", snapshot.path);
    else if (debug_review) snprintf(counters, sizeof(counters), "Log in memory");
    else snprintf(counters, sizeof(counters), "RAM log; file will be saved when the HDD temporary folder is ready");
    dashTextFit(x + 20, y + h - 22, w - 40, counters, DASH_FS_CAPTION, DASH_C_TEXT3);
    dashGfxPresent();
}
void dashHddInstallDebugBegin(HddInstall *in, const HddFormatPlan *plan)
{
    if (!(in->flags & (HDD_INSTALL_JAIL_SOFTWARE | HDD_INSTALL_EXISTING))) return;
    hddInstallLogStart(debugLogWidth());
    if (!hddInstallLogEnabled()) return;
    debug_top = -1; debug_open = 1; debug_review = debug_fault = debug_result = 0;
    debug_update = plan == NULL;
    debug_previous_view = dashLoadingSetView(debugDraw);
    hddInstallLog("%s %s started", in->flags & HDD_INSTALL_PSBBN ? "PSBBN DP" : "HOSDMenu",
                  debug_update ? "update" : "installation");
    hddInstallLog("Launchstation build %s", GIT_HASH);
    if (debug_update) {
        hddInstallStatus("Checking the installed PSBBN system software", 0, 0);
        dashLoadingBegin("PSBBN DP update log");
        return;
    }
    hddInstallLog("Layout kind=%u sectors=%u APA=%u reserve=%u MiB", (unsigned)plan->kind, (unsigned)plan->sectors, (unsigned)plan->apa_sectors, (unsigned)plan->reserve_mb);
    hddInstallLog("exFAT first=%u sectors=%u recovery=%u", (unsigned)plan->exfat_start, (unsigned)plan->exfat_sectors, (unsigned)plan->recovery_start);
    hddInstallLog("Choices: Music=%u MiB Contents=%u MiB PS2 Linux=%s Home=%u MiB Free APA reserve=%u MiB",
                  in->music_mb, in->contents_mb, in->flags & HDD_INSTALL_PS2LINUX ? "On" : "Off", in->linux_home_mb, in->reserved_mb);
    hddInstallLog("Game launcher: %s", hddInstallGameName(in->game_launcher));
    if (in->game_launcher >= HDD_GAME_RIPTOPL)
        hddInstallLog("Ember by Gageformer: https://github.com/Gageformer/Ember/releases");
    hddInstallStatus("Preparing installer; the HDD has not been erased yet", 0, 0);
    dashLoadingBegin(in->flags & HDD_INSTALL_EXISTING ? "HDD exploit installer log" :
                     in->flags & HDD_INSTALL_JAIL_HOSD ? "HOSDMenu installer log" :
                     "PSBBN DP installer log (Experimental)");
}
void dashHddInstallRecoveryFailed(void)
{
    const char *reason = installerIopRecoveryError();
    /* Keep outstanding DMA buffers pinned and draw without issuing more RPCs. */
    hddInstallLog("ERROR IOP recovery failed: %s", reason);
    hddInstallProgress(reason, 0, 0);
    for (;;) dashLoadingFrame(reason, 0, 0);
}
/* libpad reads the wired controller's existing EE DMA buffer here. USB and
 * Bluetooth polling can wait on IOP RPC, so use only the wired ports. */
static u32 debugFaultButtons(void)
{
    u32 held = 0;
    for (int port = 0; port < 2; port++) {
        struct padButtonStatus pad = {.btns = 0xffff};
        int state = padGetState(port, 0);
        if ((state == PAD_STATE_STABLE || state == PAD_STATE_FINDCTP1) && padRead(port, 0, &pad))
            held |= (u16)~pad.btns;
    }
    return held;
}

static void debugShowFault(void) __attribute__((noreturn));
static void debugShowFault(void)
{
    int watchdog = hddInstallRecoveryResetRequested();
    const char *title = watchdog ? "PSBBN installer stopped (RPC timeout)" : "PSBBN installer stopped (ATA timeout)";
    u32 previous = debugFaultButtons();

    /* Keep an outstanding RPC's buffers pinned. The worker may finish
     * unwinding a returned error and add details to the RAM log. */
    debug_fault_stage = watchdog ? hddFormatRawStage() : NULL;
    if (debug_fault_stage) hddInstallLog("ERROR: Installer RPC timed out.\nLast IOP stage: %s", debug_fault_stage);
    else hddInstallLog(watchdog ? "ERROR: Installer RPC timed out." : "ERROR: ATA timeout (-502).");
    debug_fault = 1;
    debug_review = 0;
    debug_top = -1;
    for (;;) {
        debugDraw(title);
        u32 held = debugFaultButtons();
        u32 pressed = held & ~previous;
        previous = held;
        if (pressed) {
            DashInput in = {0};
            if (pressed & PAD_UP) in.pressed |= DASH_IN_UP;
            if (pressed & PAD_DOWN) in.pressed |= DASH_IN_DOWN;
            if (pressed & PAD_LEFT) in.pressed |= DASH_IN_LEFT;
            if (pressed & PAD_RIGHT) in.pressed |= DASH_IN_RIGHT;
            if (pressed & PAD_SQUARE) in.pressed |= DASH_IN_FAV;
            debugInput(&in);
        }
    }
}

int dashHddInstallAwait(int id, const char *title, int show_fault_log)
{
    int owns_loading = !dashLoadingActive();
    if (!debug_open && !hddInstallRecoveryActive()) return dashWorkerAwait(id, title, 0);
    if (owns_loading) dashLoadingBegin(title);
    while (!dashWorkerDone(id)) {
        DashInput in;
        int reset_requested = hddInstallRecoveryResetRequested();
        if (show_fault_log && (reset_requested || hddInstallRecoveryFault())) debugShowFault();
        if (reset_requested) {
            hddInstallLog("RPC watchdog expired; resetting IOP before releasing old DMA buffers");
            hddInstallProgress("Recovering storage: resetting IOP", 0, 0);
            if (!resetInstallerIopTransport()) dashHddInstallRecoveryFailed();
            hddInstallRecoveryResetComplete();
        }
        dashWorkerPump();
        if (dashWorkerDone(id)) break;
        if (!hddInstallRecoveryFault()) {
            dashInputPoll(&in);
            if (debug_open) debugInput(&in);
            if (in.pressed & DASH_IN_BACK) hddInstallCancelRequest();
            if (hddInstallCancelState() == HDD_INSTALL_PAUSED) {
                static const DashMenuItem choices[] = {
                    {DI_PLAY, "Continue installation", NULL, 0},
                    {DI_WARNING, "Cancel installation", NULL, 0}
                };
                int stop = dashModalMenu("Cancel PSBBN installation?",
                                        "Installation paused. Completed downloads and the last checkpoint are kept.",
                                        choices, sizeof(choices) / sizeof(choices[0]), 0) == 1;
                hddInstallLog(stop ? "Installation cancellation confirmed" : "Continuing paused installation");
                hddInstallCancelRespond(stop);
            }
        }
        if (!debug_open && !hddInstallRecoveryFault()) {
            char status[96]; int done, total;
            dashWorkerGetStatus(status, sizeof(status), &done, &total);
            dashLoadingFrame(status, done, total);
        } else dashLoadingFrame(NULL, 0, 0);
    }
    if (show_fault_log && hddInstallRecoveryFault()) debugShowFault();
    if (owns_loading) dashLoadingEnd();
    return 1;
}
static void debugSave(void *context)
{
    HddInstall *in = context;
    hddInstallProgress(debug_update ? "Saving update log" : "Saving installation log", 0, 0);
    int ret = hddInstallMountStage(in);
    if (ret >= 0) { hddInstallLogFlush(in); ret = hddInstallUnmountStage(in); }
    if (ret < 0) hddInstallLog("ERROR reopening log volume: %d", ret);
}
void dashHddInstallDebugEnd(HddInstall *in, int result)
{
    if (!debug_open) return;
    int save_log = in->owned && in->stage_ready && result != HDD_INSTALL_ATA_TIMEOUT;
    /* MBR installation can reset the IOP just before this final save. Reload
     * storage on the UI thread so the installation log is reachable again. */
    if (save_log && !loadHddModules()) save_log = 0;
    if (!save_log && in->owned && in->stage_ready)
        hddInstallLog("Final log could not be saved; review the result in RAM");
    hddInstallLog("SESSION %s: result=%d", result == -ECANCELED ? "CANCELLED" : result < 0 ? "FAILED" : "COMPLETE", result);
    if (result < 0 && result != -ECANCELED && in->error[0]) hddInstallLog("ERROR detail: %s", in->error);
    if (debug_update)
        hddInstallLog("%s", result == -ECANCELED ? "Update cancelled." : result < 0 ? "Update incomplete." :
                      in->update_done ? "Update finished successfully." : "PS2 system software is up to date.");
    else hddInstallLogResult(result);
    if (save_log) {
        const char *title = debug_update ? "Saving update log" : "Saving installer log";
        int id = dashWorkerSubmit(title, 0, debugSave, NULL, in);
        if (id > 0) dashHddInstallAwait(id, title, 0);
        else hddInstallLog("ERROR log-save job could not be queued");
    }
    if (result == 0) hddInstallPhase(HDD_INSTALL_PHASE_COMPLETE);
    hddInstallLogStop();
    dashLoadingEnd();
    debug_review = 1; debug_result = result; debug_top = -1;
    if (result != -ECANCELED) {
        const char *title = debug_update ?
            (result < 0 ? "PSBBN DP update failed" : "PSBBN DP update complete") :
            in->flags & HDD_INSTALL_EXISTING ?
            (result < 0 ? "HDD software installation failed" : "HDD software installation complete") :
            in->flags & HDD_INSTALL_JAIL_HOSD ?
            (result < 0 ? "HOSDMenu installation failed" : "HOSDMenu installation complete") :
            (result < 0 ? "PSBBN DP installer failed (Experimental)" : "PSBBN DP installer complete (Experimental)");
        dashInputFlush();
        for (;;) {
            DashInput input;
            dashInputPoll(&input);
            if (input.pressed & (DASH_IN_OK | DASH_IN_BACK)) break;
            debugInput(&input);
            dashVisualUpdate();
            debugDraw(title);
        }
    }
    dashLoadingSetView(debug_previous_view); debug_open = 0;
    dashGfxSetPopup(0); dashInputFlush();
}
