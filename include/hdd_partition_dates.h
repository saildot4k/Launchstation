#ifndef HDD_PARTITION_DATES_H
#define HDD_PARTITION_DATES_H

#include <stdint.h>

#define HDD_DEVCTL_SET_PARTITION_DATES 0x4c530101
#define HDD_PARTITION_DATE_BATCH 8

/* Wire format shared by the EE and IOP. Match the eight bytes of APA ctime. */
typedef struct
{
    uint8_t reserved, second, minute, hour, day, month;
    uint16_t year;
} HddPartitionDate;

typedef struct
{
    uint32_t sector;
    char id[32];
    HddPartitionDate before, after;
} HddPartitionDateUpdate;

static inline int hddPartitionDateDays(unsigned year, unsigned month)
{
    static const uint8_t days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12)
        return 0;
    return days[month - 1] + (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
}

static inline int hddPartitionDateValid(const HddPartitionDate *date)
{
    return date->year && date->day >= 1 && date->day <= hddPartitionDateDays(date->year, date->month) &&
           date->hour < 24 && date->minute < 60 && date->second < 60;
}

#endif
