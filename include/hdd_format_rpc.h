#ifndef HDD_FORMAT_RPC_H
#define HDD_FORMAT_RPC_H

#include <stddef.h>
#include <stdint.h>

/* Private formatter service; no changes to the APA/ATA driver ABI. */
#define HDD_FORMAT_RPC 0x4c53464d
#define HDD_FORMAT_CHUNK 128u /* 64 KiB of 512-byte sectors. */
enum { HF_BEGIN = 1, HF_READ, HF_WRITE, HF_ZERO, HF_FLUSH, HF_FINISH, HF_INSTALL_BEGIN, HF_EXFAT_PROBE };
/* Optional driver diagnostic carried in the existing RPC header. */
#define HDD_ATA_DIAG_LIBRARY "lsatdbg"
enum {
    HDD_ATA_WAIT_BUS = 1, HDD_ATA_WAIT_DEVICE, HDD_ATA_WAIT_DMA_DATA,
    HDD_ATA_WAIT_DMA_COMPLETE, HDD_ATA_WAIT_NON_DATA
};
typedef struct {
    unsigned int stage, command, status, error, irq_status, irq_mask, dma_status;
} HddAtaTimeout;

/* One atomic IOP RAM word per request. Its upper bits identify the RPC, so
 * the EE can reject a stage left behind by a previous transfer. */
#define HDD_RAW_TRACE_LIBRARY "lsattrc"
#define HDD_RAW_TRACE_SIGNATURE 0x4c535452u
#define HDD_RAW_TRACE_STAGE_MASK 0xffu
#define HDD_RAW_TRACE_REQUEST_STEP 0x100u
enum {
    HDD_RAW_RPC_RECEIVED = 1, HDD_RAW_HDD_DEVCTL, HDD_RAW_HDD_LOCK_WAIT,
    HDD_RAW_HDD_LOCKED, HDD_RAW_ATA_COMMAND, HDD_RAW_ATA_DATA_WAIT,
    HDD_RAW_DEV9_DMA_ENTER, HDD_RAW_DEV9_DMA_RETURN, HDD_RAW_ATA_COMPLETION_WAIT,
    HDD_RAW_DEVCTL_RETURN, HDD_RAW_REPLY_READY
};
typedef void (*HddRawTraceBind)(volatile unsigned int *);
typedef volatile unsigned int *(*HddRawTraceGet)(void);

static inline void hddRawTraceMark(volatile unsigned int *word, unsigned int stage)
{
    if (word) *word = (*word & ~HDD_RAW_TRACE_STAGE_MASK) | stage;
}

typedef struct {
    int result;
    unsigned int lba, count, sectors;
    unsigned int write_limit; /* INSTALL_BEGIN: first exFAT sector, exclusive */
    HddAtaTimeout timeout;
    unsigned int trace_request;
    unsigned int trace_address; /* INSTALL_BEGIN reply: IOP RAM offset */
    unsigned int reserved[2]; /* transfer borrows these words */
    unsigned char data[512 * HDD_FORMAT_CHUNK];
} HddFormatPacket;
typedef char HddFormatPacketHeaderSize[(offsetof(HddFormatPacket, data) == 64) ? 1 : -1];

#endif
