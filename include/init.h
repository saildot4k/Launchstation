#ifndef INIT_H
#define INIT_H

void setInitPhaseComplete(void);
/* Presentation only: independent of IOP/PAD initialization lifetime. */
int isStartupDriverStatusQuiet(void);
void setStartupDriverStatusQuiet(int quiet);
void closeKeyboardIfOpened(void);

void Reset(void);
#ifdef DVRP
int loadPsxRemoteModules(void);
#endif
/* Installer fault recovery: stop the old IOP first, rebuild clients only after
 * the worker has unwound its old RPC stack. Both run on the UI thread. */
int resetInstallerIopTransport(void);
const char *installerIopRecoveryError(void);
int reloadInstallerCoreAfterReset(void);
unsigned int getIopResetGeneration(void);
/* Called with 0 right before an IOP reboot and 1 once the core stack, pads
 * and keyboard are back (nested calls are possible). The dashboard uses it
 * to park its UI thread while a background job reboots the IOP. */
extern void (*iopResetNotify)(int phase);
/* When set and returning non-zero, implicit IOP reboots (driver stack
 * switches) are skipped; the dashboard refuses them on its IO worker. */
extern int (*iopResetBlocked)(void);
void loadUsbModules(void);
int ensureUsbKeyboardReady(void);
#ifdef DS34
void loadDs34InputModules(void);
#endif
#ifdef MMCE
int loadMmceModulesForGameID(void);
#endif
void setupPowerOff(void);
int isPowerOffReady(void);
void closeAllAndPoweroff(void);
void startKbd(void);
void ensureCoreIoStackReady(void);
/* Serialized card access: 0 = initialized, negative = mcInit error. A failed
 * attempt leaves readiness false; the next explicit access may try again. */
int ensureMemoryCardRpcReady(void);
/* Cached state only: background polls must not initialize the client. */
int isMemoryCardRpcReady(void);
void ensureMemoryCardPortAccessible(int port);
void rebootIopAndReloadCoreStack(void);
void rebootIopAndReloadCoreStackSilent(void);
#if defined(DVRP) && !defined(NO_IOP_RESET)
int resetPsxFormatIop(int reload);
#endif
/* Healthy UI-thread reset, suppressing optional UDP debug networking. */
void rebootInstallerIopForExtraction(void);
int loadSecrSifModule(void);
int prepareExploitSignerIop(void);
int isPathDeviceStackLoaded(const char *path);
int isUsbMassStackLoaded(void);
#ifdef XFROM
const char *flashStartupError(void);
#endif

/* PC CARD CompactFlash (cf: / cf0:) ownership and status queries. */
int isPcCardCfEligible(void);
int pcCardCfOwnsBus(void);
int isPcCardCfLoaded(void);
int isPcCardCfBusBusy(void);
int isPcCardCfOnline(void);
int getPcCardCfCapacitySectors(u32 *sectors_out);
int isPcCardCfPath(const char *path);
int loadPcCardCfModules(void);
int shutdownPcCardCf(void);

/* Rebuild the USB storage IOP for Ember using the launcHER module order.
 * PADMAN is deliberately omitted; Ember owns pad initialization. */
int prepareEmberUsbHandoffIop(const char *ember_path, const char *game_image,
                             char *resolved, size_t resolved_size);


#ifdef ETH
void loadNetModules(void);
/* Resident FTP can access MCMAN independently of the dashboard RPC client. */
int isFtpServerRunning(void);
int isFtpNetworkReady(void);
int ensureDashboardIpNetworkReady(void);
const char *dashboardIpNetworkError(void);
#endif
#ifdef UDPFS
int reloadUdpfsModules(void);
#endif

#endif
