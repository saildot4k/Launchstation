#ifndef HDD_INSTALL_RECOVERY_H
#define HDD_INSTALL_RECOVERY_H

/* One serialized installer worker. Keep its RPC buffers alive until the UI
 * acknowledges that the old IOP has stopped; never kill a thread mid-RPC. */
#define HDD_INSTALL_ATA_TIMEOUT (-502)
#define HDD_INSTALL_RPC_TIMEOUT_MS 60000u
#define HDD_INSTALL_RECOVERY_LIMIT 2u
void hddInstallRecoveryBegin(void);
void hddInstallRecoveryEnd(void);
int hddInstallRecoveryActive(void);
int hddInstallRecoveryFault(void);
void hddInstallRecoveryObserve(int result);
void hddInstallRecoveryRequestReset(void);
int hddInstallRecoveryResetRequested(void);
void hddInstallRecoveryResetComplete(void);
int hddInstallRecoveryWasReset(void);

enum {
    HDD_INSTALL_CANCEL_DISABLED, HDD_INSTALL_CANCEL_READY, HDD_INSTALL_PAUSE_REQUESTED,
    HDD_INSTALL_PAUSED, HDD_INSTALL_CANCEL_CONFIRMED
};
/* UI requests and resolves a pause. Only the worker acknowledges it at a
 * safe point and returns -ECANCELED so the normal cleanup can run. */
void hddInstallCancelStart(void);
int hddInstallCancelState(void);
void hddInstallCancelRequest(void);
void hddInstallCancelRespond(int stop);
int hddInstallCancelPoint(void);
int hddInstallCancelFinish(void); /* Honor pending requests before committing. */

#endif
