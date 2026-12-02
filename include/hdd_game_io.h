#ifndef HDD_GAME_IO_H
#define HDD_GAME_IO_H

/* Select an HDL extent on an open APA handle for sequential fileXioWrite.
 * The driver starts at 4 MiB in the main extent and 1 MiB in subpartitions. */
#define HDD_IOC_HDL_DATA 0x6837

#endif
