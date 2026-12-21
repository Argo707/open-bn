/*
 * Sector layout and ioctl2 commands shared by the HDD driver and its clients.
 */

#ifndef HDDIO_H
#define HDDIO_H

#include <sys/types.h>

#define APA_SECTOR_SIZE     512
#define APA_MAXSUB          64          /* sub-partitions of a main partition */

/* Space reserved at the start of each partition, in sectors. */
#define APA_MAIN_RESERVED   0x2000      /* 4 MB */
#define APA_SUB_RESERVED    8           /* 4 KB */

/* ioctl2() */
#define HIOCADDSUB          0x6801  /* adds a sub-partition of the size given */
#define HIOCDELSUB          0x6802  /* removes the last sub-partition */
#define HIOCNSUB            0x6803  /* the number of sub-partitions */
#define HIOCFLUSH           0x6804  /* flushes the write cache of the drive */
#define HIOCXFER            0x6832  /* moves sectors of the partition, struct hdd_xfer */
#define HIOCGETSIZE         0x6833  /* the size of the main partition (0) or of a sub-partition */
#define HIOCSETPARTERROR    0x6834  /* marks the partition as damaged */
#define HIOCGETPARTERROR    0x6835  /* clears the mark if it is on the partition */

/* the argument of HIOCXFER */
struct hdd_xfer {
	u_int sub;              /* 0: the main partition */
	u_int sector;
	u_int size;             /* in sectors */
	int mode;               /* ATA_DIR_* */
	void *buf;
};

#endif /* HDDIO_H */
