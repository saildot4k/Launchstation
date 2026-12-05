#include "hdd_install_recovery.h"
#include <errno.h>
#ifdef _EE
#include <delaythread.h>
#include <kernel.h>
#else
#include <sched.h>
#define DIntr() 0
#define EIntr() ((void)0)
#define DelayThread(usec) sched_yield()
#endif

static volatile int active, fault, reset_requested, reset_complete;
static volatile int cancel_state;
void hddInstallRecoveryBegin(void)
{
    fault = reset_requested = reset_complete = 0;
    cancel_state = HDD_INSTALL_CANCEL_DISABLED;
    active = 1;
}
void hddInstallRecoveryEnd(void)
{
    cancel_state = HDD_INSTALL_CANCEL_DISABLED;
    active = 0;
}
int hddInstallRecoveryActive(void) { return active; }
int hddInstallRecoveryFault(void)
{
    if (!active) return 0;
    return reset_requested ? HDD_INSTALL_ATA_TIMEOUT : fault;
}
void hddInstallRecoveryObserve(int result)
{
    if (active && result == HDD_INSTALL_ATA_TIMEOUT) fault = result;
}
void hddInstallRecoveryRequestReset(void)
{
    if (active) reset_requested = 1;
}
int hddInstallRecoveryResetRequested(void) { return active && reset_requested && !reset_complete; }
void hddInstallRecoveryResetComplete(void) { reset_complete = 1; }
int hddInstallRecoveryWasReset(void) { return reset_complete; }

void hddInstallCancelStart(void) { cancel_state = HDD_INSTALL_CANCEL_READY; }
int hddInstallCancelState(void) { return cancel_state; }

void hddInstallCancelRequest(void)
{
    int intr = DIntr();
    if (cancel_state == HDD_INSTALL_CANCEL_READY)
        cancel_state = HDD_INSTALL_PAUSE_REQUESTED;
    if (intr) EIntr();
}

void hddInstallCancelRespond(int stop)
{
    if (cancel_state == HDD_INSTALL_PAUSED)
        cancel_state = stop ? HDD_INSTALL_CANCEL_CONFIRMED : HDD_INSTALL_CANCEL_READY;
}

int hddInstallCancelPoint(void)
{
    if (cancel_state == HDD_INSTALL_PAUSE_REQUESTED) {
        cancel_state = HDD_INSTALL_PAUSED;
        while (cancel_state == HDD_INSTALL_PAUSED) DelayThread(1000);
    }
    return cancel_state == HDD_INSTALL_CANCEL_CONFIRMED ? -ECANCELED : 0;
}

int hddInstallCancelFinish(void)
{
    for (;;) {
        int ret = hddInstallCancelPoint();
        int intr = DIntr();
        /* The UI might have requested a pause after the last check. */
        if (cancel_state != HDD_INSTALL_PAUSE_REQUESTED) {
            cancel_state = HDD_INSTALL_CANCEL_DISABLED;
            if (intr) EIntr();
            return ret;
        }
        if (intr) EIntr();
    }
}
