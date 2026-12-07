//--------------------------------------------------------------
//File name:    hdd.c
//--------------------------------------------------------------
#include "launchelf.h"

typedef struct
{
	int Code;
	const char *ShortText;
	const char *InfoText;
} HDDSTATUSINFO;

static const HDDSTATUSINFO HddStatusInfo[] = {
	{3, "NO HDD", "No suitable HDD was detected by the HDD driver.\nCheck the drive, adapter, power, DEV9, or ATA stack."},
	{2, "LOCKED", "The HDD was detected, but the driver could not\ncomplete the unlock/usability check."},
	{1, "NO APA", "The HDD is usable, but no APA format was found.\nThe drive may use another filesystem."},
	{0, "READY", "The HDD is detected, usable, and APA formatted."},
	{-1, "EPERM", "Operation not permitted.\nThe HDD driver refused the status operation."},
	{-2, "ENOENT", "The HDD device/path was not found.\nhdd0: may not be registered by the driver."},
	{-3, "ESRCH", "A required service or RPC target was not found.\nHDD modules may not be running correctly."},
	{-5, "EIO", "I/O error while querying the HDD.\nCheck the drive, adapter, cabling, and power."},
	{-6, "ENXIO", "No such device or address.\nThe HDD hardware may be missing or unreachable."},
	{-11, "EAGAIN", "The HDD resource is temporarily unavailable.\nRetry after the HDD stack settles."},
	{-12, "ENOMEM", "Out of memory while querying HDD status.\nSystem or module memory may be exhausted."},
	{-13, "EACCES", "Access denied while querying HDD status.\nThe device or driver state refused access."},
	{-16, "EBUSY", "The HDD/device resource is busy.\nAnother operation or mount may be holding it."},
	{-19, "ENODEV", "No such device.\nHDD driver/device registration may be missing."},
};

static const HDDSTATUSINFO *GetHddStatusInfo(int status)
{
	int i;

	for (i = 0; i < (int)(sizeof(HddStatusInfo) / sizeof(HddStatusInfo[0])); i++) {
		if (HddStatusInfo[i].Code == status)
			return &HddStatusInfo[i];
	}

	return NULL;
}

static const char *GetHddStatusShortText(int status)
{
	const HDDSTATUSINFO *info = GetHddStatusInfo(status);

	return (info != NULL) ? info->ShortText : "UNKNOWN";
}

/* HDIOC_STATUS descriptions for the dashboard's HDD Manager. */
const char *hddStatusShortText(int status)
{
	return GetHddStatusShortText(status);
}

const char *hddStatusInfoText(int status)
{
	const HDDSTATUSINFO *info = GetHddStatusInfo(status);

	return (info != NULL) ? info->InfoText : "No specific HDD status description is available for this code.";
}
