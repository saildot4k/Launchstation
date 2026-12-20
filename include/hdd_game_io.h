#ifndef HDD_GAME_IO_H
#define HDD_GAME_IO_H

/* Select an HDL extent on an open APA handle for sequential fileXioWrite.
 * The driver starts at 4 MiB in the main extent and 1 MiB in subpartitions. */
#define HDD_IOC_HDL_DATA 0x6837

/* PFS backup cursor is relative to the open partition. Only a newly
 * created staging handle may write data or commit APA metadata. */
#define HDD_IOC_PFS_CURSOR 0x6840
#define HDD_IOC_PFS_COMMIT 0x6841
typedef struct { unsigned int slice, sector; } HddPfsCursor;
typedef struct { unsigned int slice, header[256]; } HddPfsCommit;

#endif
