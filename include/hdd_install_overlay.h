#ifndef HDD_INSTALL_OVERLAY_H
#define HDD_INSTALL_OVERLAY_H
#include "hdd_install.h"

typedef struct HddInstallOverlay HddInstallOverlay;
/* Writes go to a staged block file until the archive and filesystem checks
 * finish. An interrupted commit can replay the same verified block list. */
int hddInstallOverlayOpen(HddInstallOverlay **, HddInstall *, const HddFormatIo *, HddFormatIo *);
int hddInstallOverlaySeal(HddInstallOverlay *);
void hddInstallOverlayFree(HddInstallOverlay *);
int hddInstallOverlayReplay(HddInstall *, const HddFormatIo *);
#endif
