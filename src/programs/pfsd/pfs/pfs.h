/*
 * PFS on APA partitions. Allocation uses zones and the metadata cache uses blocks.
 */

#ifndef PFS_H
#define PFS_H

#include "ioperrno.h"
#include "ioman.h"
#include "hddio.h"

#define PFS_VERSION         0x0201

#define SECTOR_SIZE         APA_SECTOR_SIZE
#define BLOCK_SIZE          1024        /* a block of metadata, the unit of the cache */
#define MAX_BUFFERS         127         /* the most blocks the cache and the journal hold */

/* the superblock, after the reserved area of the main partition, and its copy */
#define PFS_SUPER_SECTOR        APA_MAIN_RESERVED
#define PFS_SUPER_BACKUP_SECTOR (PFS_SUPER_SECTOR + 1)

#define PFS_SUPER_MAGIC     0x50465300  /* "\0SFP" */
#define PFS_JOURNAL_MAGIC   0x5046534c  /* "LSFP" */
#define PFS_SEGD_MAGIC      0x53454744  /* "DGES" for the inode */
#define PFS_SEGI_MAGIC      0x53454749  /* "IGES" for an indirect descriptor */
#define PFS_FORMAT_VERSION  3

#define PFS_INODE_MAX_BLOCKS    114     /* the segments in the inode */
#define INDIRECT_COUNT          123     /* the segments in an indirect descriptor */
#define FIRST_DATA_SEGMENT      1       /* segment 0 of a descriptor is the descriptor itself */
#define INITIAL_RUN_ZONES       2       /* prefer space for the inode and the first data zone */

/* pfs_cache_t flags: the state of the block, then what it holds */
#define PFS_CACHE_FLAG_DIRTY        0x01
#define PFS_CACHE_FLAG_NOLOAD       0x02    /* skip the disk read on a cache miss */
#define PFS_CACHE_FLAG_MASKSTATUS   0x0f
#define PFS_CACHE_FLAG_SEGD         0x10
#define PFS_CACHE_FLAG_SEGI         0x20
#define PFS_CACHE_FLAG_BITMAP       0x40
#define PFS_CACHE_FLAG_MASKTYPE     0xf0

/* Internal mount state in addition to the SCE_MT_* flags. */
#define PFS_MOUNT_BUSY      0x8000

/* the status word of the superblock */
#define PFS_FSCK_STAT_WRITE_ERROR   0x01
#define PFS_FSCK_STAT_ERRORS_FIXED  0x02

/* Operations on the superblock status word. */
#define PFS_MODE_SET_FLAG       0
#define PFS_MODE_REMOVE_FLAG    1
#define PFS_MODE_CHECK_FLAG     2

#define MODE_PERMS          0x0fff
#define ACCESS_EXEC         1
#define ACCESS_WRITE        2
#define ACCESS_READ         4
#define ACCESS_ALL          (ACCESS_READ | ACCESS_WRITE | ACCESS_EXEC)
#define INODE_TYPE(entry)   ((entry)->u.inode->mode & FIO_S_IFMT)
/* A symbolic link stores its target in the segment array after the descriptor slot. */
#define LINK_PATH(entry)    ((char *)&(entry)->u.inode->data[FIRST_DATA_SEGMENT])

#define EXPAND_IF_NEEDED    0
#define EXPAND_PREALLOCATE  1
#define MAX_RUN             0xffff      /* the most zones in one run, the limit of pfs_blockinfo_t.count */
#define ZONES_FOR(bytes, unit) ((((bytes) + ((unit) - 1)) & ~((unit) - 1)) / (unit))

/* Directory entries and extended attributes are aligned to four bytes. */
#define RECORD_ALIGN_MASK   3
#define RECORD_SIZE(n)      (((n) + RECORD_ALIGN_MASK) & ~RECORD_ALIGN_MASK)

#define NAME_MAX            255
#define PATH_MAX            1024
#define MAX_LINKS           4

/* st_attr */
#define PFS_FIO_ATTR_SUBDIR 0x0020
#define PFS_FIO_ATTR_CLOSED 0x0080
/* New directories receive both bits. chstat preserves them on all inodes. */
#define ATTR_PROTECTED      (PFS_FIO_ATTR_CLOSED | PFS_FIO_ATTR_SUBDIR)

/* ioctl2() */
#define PIOCALLOC           0x7001
#define PIOCFREE            0x7002
#define PIOCATTRADD         0x7003
#define PIOCATTRDEL         0x7004
#define PIOCATTRLOOKUP      0x7005
#define PIOCATTRREAD        0x7006
#define PIOCINVINODE        0x7032      /* writes the inode with a bad checksum */

/* devctl() */
#define PDIOC_ZONESZ        0x5001
#define PDIOC_ZONEFREE      0x5002
#define PDIOC_CLOSEALL      0x5003
#define PDIOC_GETFSCKSTAT   0x5004
#define PDIOC_CLRFSCKSTAT   0x5005
#define PDIOC_SETUID        0x5032      /* the owner of the files made from now on */
#define PDIOC_SETGID        0x5033
#define PDIOC_SHOWBITMAP    0x00ff

typedef unsigned long long u64;

typedef struct {
	u_char unused, sec, min, hour, day, month;
	u_short year;
} pfs_datetime_t;

typedef struct {
	u_int number;          /* first zone in this partition */
	u_short sub, count;    /* partition index (0 for main), number of zones */
} pfs_blockinfo_t;

/* Both kinds start alike. Only a direct descriptor ends in file metadata. */
typedef struct {
	u_int checksum, magic;
	pfs_blockinfo_t owner;      /* the inode */
	pfs_blockinfo_t next;       /* the next indirect descriptor */
	pfs_blockinfo_t previous;   /* the previous descriptor */
	pfs_blockinfo_t reserved_link;
	pfs_blockinfo_t data[0];
} pfs_segdesc_t;

typedef struct {
	u_int checksum, magic;
	pfs_blockinfo_t self;       /* this inode */
	pfs_blockinfo_t next;       /* the first indirect descriptor */
	pfs_blockinfo_t last;       /* the last descriptor, this inode while there is no indirect one */
	pfs_blockinfo_t reserved_link;
	pfs_blockinfo_t data[PFS_INODE_MAX_BLOCKS];
	u_short mode, attr, uid, gid;
	pfs_datetime_t atime, ctime, mtime;
	u64 size;
	/* allocated_zones counts the descriptor zones too, segments the slot 0 of each descriptor */
	u_int allocated_zones, segments, descriptors;
	u_int alloc_sub; /* round-robin cursor for new subdirectories */
	u_int reserved[4];
} pfs_inode_t;

/* Sector operations on the main partition and its sub-partitions. */
typedef struct {
	const char *name;
	int (*transfer)(int fd, void *buf, u_int sub, u_int sector, u_int count, int mode);
	int (*sub_count)(int fd);
	u_int (*size)(int fd, u_int sub);
	int (*mark_error)(int fd);
	int (*flush)(int fd);
} pfs_block_device_t;

/* a mounted partition */
typedef struct {
	pfs_block_device_t *device;
	int fd;
	u_int flags;            /* SCE_MT_*, PFS_MOUNT_BUSY */
	u_int zones, free_zones;
	u_int sector_shift, block_shift; /* zone to sector and zone to cache block */
	u_int zone_size, sub_count;
	pfs_blockinfo_t root, log, current; /* root directory, journal, current directory */
	int error;              /* first transfer error, retained until unmount */
	u_short uid, gid;       /* owner and group for new files */
	u_int free_by_sub[APA_MAXSUB + 1];
} pfs_mount_t;

/* an extended attribute: the key and then the value, without terminators */
typedef struct {
	u_char key_len, value_len;
	u_short length;         /* the size of the record, unused space included */
	char data[0];
} pfs_aentry_t;

/* a link of a circular list, and the head of one */
typedef struct list {
	struct list *next;
	struct list *prev;
} list_t;

/* a block of metadata held in memory */
typedef struct pfs_cache {
	list_t link;            /* on the list of the free ones, while unused */
	union {
		struct {
			u_short flags;  /* PFS_CACHE_FLAG_* */
			u_short nused;  /* reference count, 0 on the free list */
		} fields;
		u_int word;         /* flags and reference count together */
	} state;
	pfs_mount_t *pfsMount;  /* NULL for an unassigned block */
	u_int sub, block;
	union {
		void *data;
		pfs_inode_t *inode;
		pfs_aentry_t *aentry;
		pfs_segdesc_t *descriptor;
		u_int *words;
		u_char *bytes;
	} u;
} pfs_cache_t;

static inline void pfsCacheMarkDirty(pfs_cache_t *entry)
{
	entry->state.fields.flags |= PFS_CACHE_FLAG_DIRTY;
}

typedef struct {
	u_int block_size;
	u_int sector_shift;     /* sectors per block, as a shift */
	u_int bits_per_block;   /* zones mapped by one block of the bitmap */
	u_int maxMount, maxOpen;
} pfs_config_t;

typedef struct {
	pfs_cache_t *entry;
	u_int segment;  /* index across all descriptors, including their own slots */
	u_int zone;     /* zone within the segment */
	u_int offset;   /* byte within the zone */
} pfs_blockpos_t;

extern pfs_config_t pfs;
void pfsStartupHook(void);

pfs_block_device_t *DevLookup(const char *path);

void ListInsertAfter(list_t *pos, list_t *item);
list_t *ListDelete(list_t *item);
void ListForEach(list_t *head, void (*func)(list_t *));

int SetDate(pfs_datetime_t *date);
void *Malloc(int size);
void Free(void *ptr);
void ShowSector(const void *buf);
u_int Log2(u_int size, u_int unit);

void bflushall(pfs_mount_t *mount);
void binvalidateall(pfs_mount_t *mount);
void bcleanall(pfs_mount_t *mount, u_int sub, u_int start, u_int end);
pfs_cache_t *bget(pfs_mount_t *mount, u_int sub, u_int block, int flags, int *error);
void bput(pfs_cache_t *entry);
pfs_cache_t *bdup(pfs_cache_t *entry);
pfs_cache_t *btmp(int *error);
int bisempty(void);
int binit(u_int count, int size);

u_int SdCalcSum(const u_int *words);
void SdNew(pfs_cache_t *entry, pfs_blockinfo_t *run, u_short mode, u_short uid, u_short gid);
pfs_cache_t *SdGetFile(pfs_mount_t *mount, u_int sub, u_int number, int *error);
void SdModified(pfs_cache_t *entry);
int PosAdvance(pfs_blockpos_t *pos, u64 distance, u_int segments);
pfs_cache_t *pos2blk(pfs_blockpos_t *pos, int *error);
pfs_cache_t *fp2blk(pfs_cache_t *entry, u64 distance, u_int *offset, int *error);
int SdZoneAlloc(pfs_cache_t *entry, u_int size, int preallocate);
u_int pfsFixIndex(u_int segment);
int PosAdvanceSegment(pfs_cache_t *entry, pfs_blockpos_t *pos);
int fp2pos(pfs_cache_t *entry, pfs_blockpos_t *pos, u64 distance);
pfs_cache_t *SdEmpty(pfs_cache_t *dir, u_short mode, u_short uid, u_short gid, int *error);
u_int SdSegmentRealloc(pfs_cache_t *entry, pfs_blockpos_t *pos, u_int count);
int SdSegmentAlloc(pfs_cache_t *entry, pfs_blockpos_t *pos, u_int count);
void SdZoneFreeUnused(pfs_cache_t *entry);
void SdZoneFree(pfs_cache_t *entry);
pfs_blockinfo_t *pos2seg(pfs_blockpos_t *pos);
u_int PosAdvanceLessThanZone(pfs_blockpos_t *pos, u64 distance);

int LogClear(pfs_mount_t *mount);
int LogAdd(pfs_mount_t *mount, pfs_cache_t *entries, u_int count);
int LogCheck(pfs_mount_t *mount);
int LogMake(pfs_block_device_t *device, int fd, u_int sector);

int SpFlagOperation(pfs_mount_t *mount, void *data, u_int mask, int operation);
int SpWrite(pfs_block_device_t *device, int fd, u_int zone_size, u_int fill);
int SpAlloc(pfs_block_device_t *device, int fd, u_int unit, u_int flags);
void SpFree(pfs_mount_t *mount);
pfs_mount_t *SpGet(u_int unit);
int SpInit(u_int count);

u_int zcountfree(pfs_mount_t *mount, u_int sub);
u_int zcountzone(u_int shift, u_int sectors);
int zinit(pfs_block_device_t *device, int fd, u_int sub, int reserved, u_int shift, u_int fill);
int zalloc(pfs_mount_t *mount, pfs_blockinfo_t *run, u_int maximum);
u_int zrealloc(pfs_mount_t *mount, pfs_blockinfo_t *run, u_int count);
void zfree(pfs_mount_t *mount, pfs_blockinfo_t *run);
void zshow(pfs_mount_t *mount);

void DirDotEntry(pfs_cache_t *entry, pfs_blockinfo_t *self, pfs_blockinfo_t *parent);
void DirUpdate(pfs_cache_t *dir, pfs_cache_t *data);
pfs_cache_t *DirChangeDotDot(pfs_cache_t *dir, pfs_blockinfo_t *parent, int *error);
pfs_cache_t *DirAddEntry(pfs_cache_t *dir, const char *name, pfs_blockinfo_t *run, u_short mode, int *error);
pfs_cache_t *DirDelEntry(pfs_cache_t *dir, const char *name);
int DirIsEmpty(pfs_cache_t *dir);
pfs_cache_t *DirLookup(pfs_cache_t *dir, const char *name, int *error);
pfs_cache_t *DirGetLast(pfs_mount_t *mount, pfs_cache_t *base, const char *path, char *name, int *error);
pfs_cache_t *name2desc(pfs_mount_t *mount, pfs_cache_t *base, const char *path, int *error);
int DirRead(pfs_cache_t *dir, pfs_blockpos_t *pos, u_int *offset, char *name, pfs_blockinfo_t *run);

int AttrFunc(pfs_cache_t *inode, int command, void *arg, void *out, u_int *offset);

int Permission(pfs_cache_t *entry, int mode);

#endif
