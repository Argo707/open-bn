/*
 * APA disk layout, partition header cache and open partition state.
 */

#ifndef HDD_H
#define HDD_H

#include "ioman.h"
#include "ioperrno.h"
#include "hddio.h"

typedef unsigned long long u_long64;

#define HDD_VERSION         0x0202

#define HDD_MAX_DEVICES     2

/*
 * Each APA partition starts with a two-sector header. The headers form a doubly linked
 * list in disk order, starting at sector zero with the "__mbr" partition.
 */
#define APA_MAGIC           0x00415041  /* "APA" */
#define APA_MBR_VERSION     2
#define APA_MBR_MAGIC       "Sony Computer Entertainment Inc."

#define APA_IDMAX           32
#define APA_PASSMAX         8
#define APA_NAMEMAX         128

#define APA_HEADER_NSECTOR  2           /* sectors per partition header */

#define APA_EMPTY_ID        "__empty"   /* the id of a free partition */
#define APA_MBR_ID          "__mbr"
#define APA_MBR_PASSWORD    "sce_mbr"
#define APA_TMP_ID          "_tmp"      /* the partition devctl() swaps names with */

#define APA_SECTOR_MBR      0           /* the header of the first partition */

/*
 * The first error record stores the sector of an unreadable header. The second stores
 * the starting sector of a damaged partition. Both precede the journal in "__mbr".
 */
#define APA_SECTOR_SECTOR_ERROR 6
#define APA_SECTOR_PART_ERROR   7
#define APA_SECTOR_JOURNAL      8       /* journal destination list */
#define APA_SECTOR_JOURNAL_DATA 10      /* journaled partition headers */

#define APA_MIN_PARTSIZE    0x40000     /* 128 MB in sectors, doubled for each size class */

/* fstype */
#define APA_TYPE_FREE       0x0000      /* free space, "__empty" */
#define APA_TYPE_MBR        0x0001
#define APA_TYPE_EXT2SWAP   0x0082
#define APA_TYPE_REISER     0x0088
#define APA_TYPE_EXT2       0x0083
#define APA_TYPE_PFS        0x0100
#define APA_TYPE_CFS        0x0101

/* flag */
#define APA_FLAG_SUB        0x0001      /* a sub-partition */

/* a date of the real-time clock, in binary */
typedef struct {
	u_char unused;
	u_char sec;
	u_char min;
	u_char hour;
	u_char day;
	u_char month;
	u_short year;
} apa_time_t;

typedef struct {
	u_int start;
	u_int nsector;
} apa_sub_t;

typedef struct {
	u_int sum;                      /* sum of the remaining words */
	u_int magic;                    /* APA_MAGIC */
	u_int next;                     /* next partition sector, or 0 at the end */
	u_int prev;                     /* previous sector, wrapping to the last partition */
	char id[APA_IDMAX];
	/* Each password encrypts the first eight ID bytes for read or full access. */
	char rpwd[APA_PASSMAX];
	char fpwd[APA_PASSMAX];
	u_int start;                    /* the sector of this header */
	u_int nsector;                  /* the size of the partition, in sectors */
	u_short fstype;                 /* APA_TYPE_* */
	u_short flag;                   /* APA_FLAG_* */
	u_int nsub;                     /* sub-partition count for a main partition */
	apa_time_t date;
	u_int main;                     /* starting sector of the parent partition */
	u_int number;                   /* one-based sub-partition index */
	u_int modver;                   /* the version of the driver that wrote the header */
	u_int rsvd[7];
	char name[APA_NAMEMAX];
	struct {
		char magic[32];             /* APA_MBR_MAGIC */
		u_int version;              /* APA_MBR_VERSION */
		u_int nsector;
		apa_time_t date;
		u_int osd_start;            /* first OSD sector */
		u_int osd_count;            /* OSD size in sectors */
		char rsvd[200];
	} mbr;                          /* in the header of the first partition only */
	apa_sub_t subs[APA_MAXSUB];     /* in the header of a main partition */
} apa_header_t;

/* Fields parsed from the partition name. */
typedef struct {
	char id[APA_IDMAX];
	u_char fpwd[APA_PASSMAX];       /* encrypted as in the header */
	u_char rpwd[APA_PASSMAX];
	u_int size;
	u_short type;                   /* APA_TYPE_* */
	u_short flags;                  /* APA_FLAG_* */
	u_int main;
	u_int number;
	char unused_40[0x78];           /* unused, but part of the layout */
} apa_params_t;

/* The status counts down as hdd_main finds, unlocks and checks the drive. */
#define HDD_STAT_READY          0
#define HDD_STAT_UNFORMATTED    1
#define HDD_STAT_LOCKED         2
#define HDD_STAT_NODRIVE        3

/* the state of each drive */
typedef struct {
	u_int totalLBA;
	u_int partitionMaxSize;
	int format;                     /* the version of the MBR */
	int status;                     /* HDD_STAT_* */
} hdd_device_t;

/* an open partition, or the list of partitions dopen() opened */
typedef struct {
	iop_file_t *f;                  /* NULL when free */
	u_int position;                 /* in sectors, after the first 4 KB of the partition */
	u_short nsub;
	u_short type;                   /* APA_TYPE_* */
	char id[APA_IDMAX];
	/* Main partition first. For dopen, parts[0].start is the next header to return. */
	apa_sub_t parts[APA_MAXSUB + 1];
} hdd_file_slot_t;

/* a link of a circular list, and the head of one */
typedef struct list {
	struct list *next;
	struct list *prev;
} list_t;

/* a header held in memory */
typedef struct apa_cache {
	list_t link;                    /* on the list of the free ones, while unused */
	u_short flags;                  /* CACHE_FLAG_* */
	u_short nused;                  /* reference count, 0 on the free list */
	int device;
	u_int sector;
	apa_header_t *header;
} apa_cache_t;

#define CACHE_FLAG_DIRTY    0x0001

/* Maps ATA transfer failures to the IOP I/O error. */
static inline int apaAtaIO(int device, void *buf, u_int lba, u_int nsectors, int dir)
{
	return sceAtaDmaTransfer(device, buf, lba, nsectors, dir) ? -EIO : 0;
}

static inline void apaSetNext(apa_cache_t *clink, u_int sector)
{
	clink->header->next = sector;
	clink->flags |= CACHE_FLAG_DIRTY;
}

static inline void apaSetPrev(apa_cache_t *clink, u_int sector)
{
	clink->header->prev = sector;
	clink->flags |= CACHE_FLAG_DIRTY;
}

/* With APA_IO_WRITE, hdd_bget reserves space for a complete header without reading the old one. */
#define APA_IO_READ         0
#define APA_IO_WRITE        1

/* hdd.c */
extern hdd_device_t hddDevices[HDD_MAX_DEVICES];
void hddStartupHook(void);

/* list.c */
void hdd_ListInsertAfter(list_t *pos, list_t *item);
list_t *hdd_ListDelete(list_t *item);
void hdd_ListForEach(list_t *head, void (*func)(list_t *));

/* cache.c */
int apaCacheTransfer(apa_cache_t *clink, int dir);
void hdd_bflush(apa_cache_t *clink);
void hdd_bflushall(int device);
apa_cache_t *hdd_bget(int device, u_int sector, int mode, int *err);
void hdd_bput(apa_cache_t *clink);
apa_cache_t *hdd_btmp(void);
int hdd_binit(u_int size);

/* des.c */
void des_encrypt64(u_long64 data, void *out, u_long64 key);

/* journal.c */
int hdd_LogWrite(int device);
int hdd_LogClear(int device);
int hdd_LogAdd(apa_cache_t *clink);
int hdd_LogCheck(int device);

/* free.c */
apa_cache_t *NewEmpty(int device, u_int start, u_int next, u_int prev, u_int length);
void apaMakeEmpty(apa_cache_t *clink);
int RemovePartition(apa_cache_t *clink);

/* misc.c */
int hdd_SetDate(apa_time_t *date);
int apaGetIlinkID(char *idbuf);
int UnLock(int device);
void *hdd_Malloc(int size);
u_int CalcSum(apa_header_t *header);
int ReadPartition(int device, apa_header_t *header, u_int lba);
int WritePartition(int device, apa_header_t *header, u_int lba);
int IsFormatted(int device, int *format);
void ErrSet(int device, void *buf, u_int lba, u_int sector);
u_int GetMaxSector(u_int totalLBA);

/* apa.c */
apa_cache_t *GetNext(apa_cache_t *clink, int *err);
int GetInstallableSize(int device, u_int *free, hdd_device_t *deviceinfo);

#endif /* HDD_H */
