#include "launchelf.h"
#include "init.h"
#include <librm.h>
#include <sifrpc.h>

/* RMMANX updates two 128-byte samples by DMA. Only the UI reads them. */
static u8 remoteBuffer[256] __attribute__((aligned(64)));
static unsigned int remoteGeneration;
static int remoteOpen;
static u32 previous;
static u64 repeatTime;
static int repeatCount;

void psxRemoteClear(void)
{
	previous = 0;
	repeatTime = 0;
	repeatCount = 0;
}

static int remoteReady(void)
{
	/* RMMan_Init itself waits indefinitely for any remote driver. */
	SifRpcClientData_t probe __attribute__((aligned(64))) = {0};
	for (int i = 0; i < 30; ++i) {
		if (sceSifBindRpc(&probe, RMMANX_RPC_ID, 0) < 0) break;
		if (probe.server) return 1;
		DelayThread(1000);
	}
	return 0;
}

void psxRemoteStart(void)
{
	if (!console_is_PSX) return;
	unsigned int generation = getIopResetGeneration();
	if (remoteOpen && remoteGeneration == generation) return;

	/* Fault recovery can discard the IOP without closing the old client. */
	remoteOpen = 0;
	psxRemoteClear();
	if (!loadPsxRemoteModules() || !remoteReady() || RMMan_Init() <= 0)
		return;

	memset(remoteBuffer, 0, sizeof(remoteBuffer));
	SyncDCache(remoteBuffer, remoteBuffer + sizeof(remoteBuffer));
	if (RMMan_Open(0, 0, remoteBuffer) <= 0) {
		RMMan_End();
		return;
	}
	remoteGeneration = generation;
	remoteOpen = 1;
}

void psxRemoteStop(void)
{
	if (remoteOpen && remoteGeneration == getIopResetGeneration()) {
		RMMan_Close(0, 0);
		RMMan_End();
	}
	remoteOpen = 0;
	psxRemoteClear();
}

static u32 remoteButton(u32 button)
{
	/* The DESR mode switch changes the device byte of the IR command. */
	if ((button & 0xff) == RM_DESR_MODE_2 || (button & 0xff) == RM_DESR_MODE_3)
		button = (button & ~0xffu) | RM_DESR_MODE_1;

	/* The sixteen controller commands encode the PAD bit index in bits
	 * 20..23, in order from Select through Square on both remotes. */
	if ((button & ~0x00f00000u) == RM_DESR_SELECT ||
	    (button & ~0x00f00000u) == RM_PS2_SELECT)
		return 1u << (button >> 20);

	switch (button) {
		case RM_DESR_ENTER:
		case RM_DVD_ENTER:  return swapKeys ? PAD_CROSS : PAD_CIRCLE;
		case RM_DESR_RETURN:
		case RM_DVD_RETURN: return swapKeys ? PAD_CIRCLE : PAD_CROSS;
		case RM_DVD_UP:     return PAD_UP;
		case RM_DVD_DOWN:   return PAD_DOWN;
		case RM_DVD_LEFT:   return PAD_LEFT;
		case RM_DVD_RIGHT:  return PAD_RIGHT;
		default:            return 0;
	}
}

int psxRemoteMerge(u32 *held, u32 *pressed, int repeat)
{
	if (!remoteOpen || remoteGeneration != getIopResetGeneration()) return 0;

	struct remote_data data = {0};
	RMMan_Read(0, 0, &data);
	u32 key = data.status == RM_KEYPRESSED ? remoteButton(data.button) : 0;
	*held |= key;
	if (key != previous) {
		*pressed |= key;
		previous = key;
		repeatCount = 0;
		repeatTime = Timer() + 400;
	} else if (key && repeat && Timer() > repeatTime) {
		*pressed |= key;
		repeatTime = Timer() + (repeatCount++ < 20 ? 83 : 40);
	}
	return key != 0;
}
