#ifndef HDD_FORMAT_RPC_H
#define HDD_FORMAT_RPC_H

#include <stddef.h>

/* Private formatter service; no changes to the APA/ATA driver ABI. */
#define HDD_FORMAT_RPC 0x4c53464d
#define HDD_FORMAT_CHUNK 64
enum { HF_BEGIN = 1, HF_READ, HF_WRITE, HF_ZERO, HF_FLUSH, HF_FINISH, HF_INSTALL_BEGIN };
/* Optional driver diagnostic carried in the existing RPC header. */
#define HDD_ATA_DIAG_LIBRARY "lsatdbg"
enum {
    HDD_ATA_WAIT_BUS = 1, HDD_ATA_WAIT_DEVICE, HDD_ATA_WAIT_DMA_DATA,
    HDD_ATA_WAIT_DMA_COMPLETE, HDD_ATA_WAIT_NON_DATA
};
typedef struct {
    unsigned int stage, command, status, error, irq_status, irq_mask, dma_status;
} HddAtaTimeout;

typedef struct {
    int result;
    unsigned int lba, count, sectors;
    unsigned int write_limit; /* INSTALL_BEGIN: first exFAT sector, exclusive */
    HddAtaTimeout timeout;
    unsigned int reserved[4];
    unsigned char data[512 * HDD_FORMAT_CHUNK];
} HddFormatPacket;
typedef char HddFormatPacketHeaderSize[(offsetof(HddFormatPacket, data) == 64) ? 1 : -1];

#endif
