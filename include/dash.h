//--------------------------------------------------------------
//File name:   dash.h
//Public entry points of the wLaunchELF dashboard shell.
//--------------------------------------------------------------
#ifndef DASH_H
#define DASH_H

#include <tamtypes.h>
#include "main_actions.h"

/* Runs the dashboard shell. Returns only when the user asks for the classic
 * launch-key menu; everything else (launching, tools, the FileBrowser) is
 * dispatched through ExecuteMainAction() exactly as the classic menu does. */
void DashRun(const MainExecuteContext *ctx, int from_boot);

/* Non-zero when the dashboard should replace the classic menu at boot.
 * Reads the dashboard settings file on first use; defaults to enabled. */
int DashIsEnabled(void);

/* Non-zero while DashRun() is on the call stack (guards re-entry). */
int DashIsActive(void);
/* Hardware probes defer while IO is owned or a GS frame is being drawn. */
int DashIoBusy(void);
int DashFtpServer(void);
/* Route Configure to Settings when the dashboard owns the screen. */
int DashOpenSettings(void);

/* Publish the next blocking storage operation before entering its RPC.
 * Worker callers only update status; UI callers draw an existing overlay. */
void DashStorageProbeStatus(const char *status);
/* Counted storage stages, such as publishing a staged application update. */
void DashStorageProgress(const char *status, int done, int total);
/* Speeds are bytes/second; negative speed/time means no estimate yet.
 * Remaining time covers this file. Copy uses the R3Z paste-batch average;
 * archive actions measure the current read/write and count processed bytes. */
typedef struct
{
	u64 written_total;
	int current_speed;
	int average_speed;
	int remaining_seconds;
	u64 file_index; /* One-based file or save within this operation. */
	u64 file_count;
} DashTransferStats;

/* Main-thread file-operation progress. Returns zero in classic mode. */
int DashFileProgress(const char *action, const char *name, u64 remaining, u64 total);
/* NULL stats shows byte-counted progress without transfer speed/ETA. */
int DashFileTransferProgress(const char *action, const char *name, u64 remaining, u64 total,
                             const DashTransferStats *stats);
/* Named stage before byte counts are known; index/count refer to batch items. */
int DashFileOperationStatus(const char *action, const char *name, u64 index, u64 count);
void DashFileOperationEnd(void);
/* Drawing-only yield for bounded EE work; never polls or dispatches device I/O. */
void DashIoYield(void);
void DashFileDeleteProgress(const char *name);
/* Batch save conflict: 1 continues, 0 skips, -1 cancels. UI thread only. */
int DashSaveConflictChoice(const char *name);

/* Finish dashboard-owned IO/audio before a child ELF that deliberately
 * inherits the live IOP. NULL title waits without a progress popup.
 * Returns 0 if the user cancels the bounded wait. */
int DashPrepareKeepIopHandoff(const char *title);
/* Committed cleanup only, after IO/audio drain: stop callbacks before freeing UI state. */
void DashStopUiForExec(void);
/* Release Confirm for the saved mode, or hold one second to reverse it.
 * Does not edit configuration; callers retain the returned mode per launch. */
int DashChooseElfIopMode(int configured);

#define DASH_TOOLS_NAME "TOOLS"
#define DASH_TOOLS_DIR DASH_TOOLS_NAME "/"

/* Visible commands in Tools menu order, without section headings. */
const char *DashToolName(unsigned index);
/* Recognize saved tool paths even when the command is unavailable. */
int DashIsToolPath(const char *path);
int DashRunToolPath(const char *path);
/* Dispatch built-in screen commands from the common launch path. */
int DashRunScreenCommand(const char *path);

/* Legacy-screen theming (dash_theme.c). */
int DashThemeLegacyEnabled(void);
void DashThemeSetLegacyEnabled(int enabled);
void DashThemeBackgroundRect(int x1, int y1, int x2, int y2);
void DashThemePopupRect(int x1, int y1, int x2, int y2);
void DashThemeFrame(int x1, int y1, int x2, int y2, u64 color);
void DashThemeChar(unsigned int c, int x, int y, u64 color);
void DashThemeSelectionBar(int x1, int y1, int x2, int y2);

#endif
