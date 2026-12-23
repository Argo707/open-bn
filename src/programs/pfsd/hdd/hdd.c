/*
 * The HDD driver exposes APA partitions to ioman as "hdd0:<id>,<fpwd>,<rpwd>,<size>,<fstype>".
 * Ordinary file I/O starts 4 KB into the partition. PFS uses ioctl2 for sector transfers.
 */

#include <stdio.h>
#include <string.h>
#include "sysclib.h"
#include "hdd.h"

char hddLibInfo[16] = "PsIIhdd     ....";

ModuleInfo hddModule = { "hdd", HDD_VERSION };

/* Number of sectors available to read and write between the header and the file system. */
#define HDD_DATA_END        (APA_MAIN_RESERVED - APA_SUB_RESERVED)

/* devctl() */
#define HDIOC_MAXSECTOR     0x4801  /* the largest size of a partition */
#define HDIOC_TOTALSECTOR   0x4802  /* the size of the drive */
#define HDIOC_IDLE          0x4803  /* the standby timer of the drive */
#define HDIOC_FLUSH         0x4804  /* flushes the write cache of the drive */
#define HDIOC_SWAPTMP       0x4805  /* gives the partition "_tmp" the name of another one */
#define HDIOC_DEV9OFF       0x4806  /* saves the SMART data and turns the drive off */
#define HDIOC_STATUS        0x4807  /* HDD_STAT_* */
#define HDIOC_FORMATVER     0x4808  /* the version of the MBR */
#define HDIOC_SMARTSTAT     0x4809  /* the SMART status of the drive */
#define HDIOC_FREESECTOR    0x480A  /* the space for new partitions */
#define HDIOC_IDLEIMMEDIATE 0x480B  /* puts the drive in idle mode now */
#define HDIOC_GETTIME       0x6832  /* the date of the clock, apa_time_t */
#define HDIOC_SETOSDMBR     0x6833  /* where the OSD is, in the MBR */
#define HDIOC_GETSECTORERROR 0x6834 /* the sector found unreadable, if any */
#define HDIOC_GETERRORPARTNAME 0x6835 /* the id of the partition marked damaged, if any */
#define HDIOC_READSECTOR    0x6836
#define HDIOC_WRITESECTOR   0x6837
#define HDIOC_SCEIDENTIFY   0x6838  /* the Sony identification of the drive */
#define HDIOC_INSTSEC       0x6839  /* the same as HDIOC_FREESECTOR */

/* the argument of HDIOC_SETOSDMBR and of format() */
typedef struct {
	u_int start;
	u_int size;
} hdd_osd_mbr_t;

/* the arguments of HDIOC_READSECTOR and HDIOC_WRITESECTOR, followed by the data to write */
typedef struct {
	u_int lba;
	u_int size;
} hdd_ata_xfer_t;

hdd_device_t hddDevices[HDD_MAX_DEVICES] = {
	{ 0, 0, 0, HDD_STAT_NODRIVE },
	{ 0, 0, 0, HDD_STAT_NODRIVE },
};

#define HDD_MAX_OPEN        32      /* the most -o allows */
#define HDD_CACHE_MIN       3       /* headers in the cache, at least */

/* One free partition per power-of-two size. */
#define EMPTY_BLOCK_SIZES   32

/* 8MB partition size to fill gap before new partition if it doesn't hit the 128 MB mark */
#define APA_GAP_PARTSIZE    0x4000

/* parts[0].start of a list opened with dopen(), after its last partition */
#define DREAD_END           ((u_int)-1)

static int maxOpen = 1;                 /* partitions open at once */
static hdd_file_slot_t *fileSlots;
static int fioSema;
static char *progname;

/* Encrypts the first eight bytes of the partition ID with the password as the key. */
static void apaEncryptPassword(const char *id, char *encrypted, const char *password)
{
	des_encrypt64(*(u_long64 *)id, encrypted, *(u_long64 *)password);
}

/* Initializes both password fields from the same key. */
static inline void apaSetPasswords(apa_cache_t *clink, const char *password)
{
	apaEncryptPassword(clink->header->id, clink->header->fpwd, password);
	apaEncryptPassword(clink->header->id, clink->header->rpwd, password);
}

/* The Linux driver treats all partition passwords as equal. */
static int apaPassCmp(const char *password1, const char *password2)
{
	return 0;
}

static int apaCheckPartitionMax(int device, u_int size)
{
	if (hddDevices[device].partitionMaxSize < size) {
		return -EINVAL;
	}
	return 0;
}

/* Converts the size field of a partition name to a sector count. */
#define NUM_PART_SIZES 9 /* 128M to 32G, doubling from APA_MIN_PARTSIZE */

static int fioPartitionSizeLookUp(char *str)
{
	char *sizes[NUM_PART_SIZES] = { "128M", "256M", "512M", "1G", "2G", "4G", "8G", "16G", "32G" };
	int i;

	for (i = 0; i < NUM_PART_SIZES; i++) {
		if (strcmp(sizes[i], str) == 0) {
			return APA_MIN_PARTSIZE << i;
		}
	}
	printf("hdd: error: Invalid partition size, %s.\n", str);
	return -EINVAL;
}

/* Copies a comma-delimited field and skips spaces before the next field. */
static int fioInputBreaker(const char **arg, char *outBuf, u_int maxout)
{
	u_int len;
	char *comma;

	if ((comma = strchr(*arg, ',')) == NULL) {
		len = strlen(*arg);
		if (maxout < len) {
			return -EINVAL;
		}
		memcpy(outBuf, *arg, len);
		*arg += len;
	} else {
		len = comma - *arg;
		if (maxout < len) {
			return -EINVAL;
		}
		memcpy(outBuf, *arg, len);
		*arg = comma + 1;
		while (**arg == ' ') {
			(*arg)++;
		}
	}
	return 0;
}

/* Looks up the file system type in a partition name. */
static inline int fioPartitionTypeLookUp(char *str)
{
	struct {
		char *name;
		u_short type;
	} types[] = {
		{ "PFS", APA_TYPE_PFS },
		{ "CFS", APA_TYPE_CFS },
		{ "EXT2", APA_TYPE_EXT2 },
		{ "EXT2SWAP", APA_TYPE_EXT2SWAP },
		{ "REISER", APA_TYPE_REISER },
	};
	u_int i;

	for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
		if (strcmp(types[i].name, str) == 0) {
			return types[i].type;
		}
	}
	printf("hdd: error: Invalid fstype, %s.\n", str);
	return -EINVAL;
}

/* Parses the partition ID and its optional passwords, size and file system type. */
static int fioGetInput(const char *arg, apa_params_t *params)
{
	char argBuf[16];
	int rv;

	if (arg == NULL) {
		return -EINVAL;
	}
	memset(params, 0, sizeof(apa_params_t));
	while (*arg == ' ') {
		arg++;
	}
	if (*arg == '\0' || *arg == ',') {
		return -EINVAL;
	}
	if ((rv = fioInputBreaker(&arg, params->id, APA_IDMAX)) != 0) {
		return rv;
	}
	if (*arg == '\0') {
		return 0;
	}
	if ((rv = fioInputBreaker(&arg, params->fpwd, APA_PASSMAX)) != 0) {
		return rv;
	}
	if (params->fpwd[0] != '\0') {
		apaEncryptPassword(params->id, params->fpwd, params->fpwd);
	}
	if (*arg == '\0') {
		return 0;
	}
	if ((rv = fioInputBreaker(&arg, params->rpwd, APA_PASSMAX)) != 0) {
		return rv;
	}
	if (params->rpwd[0] != '\0') {
		apaEncryptPassword(params->id, params->rpwd, params->rpwd);
	}
	if (*arg == '\0') {
		return 0;
	}
	memset(argBuf, 0, sizeof(argBuf));
	if ((rv = fioInputBreaker(&arg, argBuf, sizeof(argBuf))) != 0) {
		return rv;
	}
	if ((rv = fioPartitionSizeLookUp(argBuf)) < 0) {
		return rv;
	}
	params->size = rv;
	if (*arg == '\0') {
		return 0;
	}
	memset(argBuf, 0, sizeof(argBuf));
	if ((rv = fioInputBreaker(&arg, argBuf, sizeof(argBuf))) != 0) {
		return rv;
	}
	if ((rv = fioPartitionTypeLookUp(argBuf)) < 0) {
		return rv;
	}
	params->type = rv;
	return 0;
}

/* Finds a free file slot unless the partition is already open. */
static int getFileSlot(apa_params_t *params, hdd_file_slot_t **fileSlot)
{
	int i;

	for (i = 0; i < maxOpen; i++) {
		if (fileSlots[i].f != NULL && memcmp(fileSlots[i].id, params->id, APA_IDMAX) == 0) {
			return -EBUSY;
		}
	}
	for (i = 0; i < maxOpen; i++) {
		if (fileSlots[i].f == NULL) {
			*fileSlot = &fileSlots[i];
			return 0;
		}
	}
	return -EMFILE;
}

/* Initializes a main or sub-partition header at the specified sector. */
static apa_cache_t *apaFillHeader(int device, apa_params_t *params, u_int start, u_int next, u_int prev, u_int length,
    int *err)
{
	apa_cache_t *clink;

	if ((clink = hdd_bget(device, start, APA_IO_WRITE, err)) == NULL) {
		return NULL;
	}
	memset(clink->header, 0, sizeof(apa_header_t));
	clink->header->magic = APA_MAGIC;
	clink->header->start = start;
	clink->header->next = next;
	clink->header->prev = prev;
	clink->header->nsector = length;
	clink->header->fstype = params->type;
	clink->header->flag = params->flags;
	clink->header->modver = HDD_VERSION;
	memcpy(clink->header->id, params->id, APA_IDMAX);
	if (params->flags & APA_FLAG_SUB) {
		clink->header->main = params->main;
		clink->header->number = params->number;
	} else if (strncmp(clink->header->id, APA_TMP_ID, APA_IDMAX) != 0) {
		memcpy(clink->header->rpwd, params->rpwd, APA_PASSMAX);
		memcpy(clink->header->fpwd, params->fpwd, APA_PASSMAX);
	}
	hdd_SetDate(&clink->header->date);
	clink->flags |= CACHE_FLAG_DIRTY;
	return clink;
}

/* Splits a free partition in half until the first half has the requested size. */
static apa_cache_t *apaInsertPartition(int device, apa_params_t *params, u_int sector, int *err)
{
	apa_cache_t *clink_this;
	apa_cache_t *clink_next;
	apa_cache_t *clink_empty;

	if ((clink_this = hdd_bget(device, sector, APA_IO_READ, err)) == NULL) {
		return NULL;
	}
	while (clink_this->header->nsector != params->size) {
		if ((clink_next = hdd_bget(device, clink_this->header->next, APA_IO_READ, err)) == NULL) {
			hdd_bput(clink_this);
			return NULL;
		}
		clink_this->header->nsector /= 2;
		clink_empty = NewEmpty(device, clink_this->header->start + clink_this->header->nsector,
		    clink_this->header->next, clink_this->header->start, clink_this->header->nsector);
		apaSetNext(clink_this, clink_empty->header->start);
		apaSetPrev(clink_next, clink_empty->header->start);
		hdd_bflushall(device);
		hdd_bput(clink_empty);
		hdd_bput(clink_next);
	}
	hdd_bput(clink_this);
	clink_this = apaFillHeader(device, params, clink_this->header->start, clink_this->header->next,
	    clink_this->header->prev, params->size, err);
	hdd_bflushall(device);
	return clink_this;
}

/* Finds a main partition by ID and reports a missing partition through err. */
static apa_cache_t *apaFindPartition(int device, char *id, int *err)
{
	apa_cache_t *clink;

	clink = hdd_bget(device, APA_SECTOR_MBR, APA_IO_READ, err);
	while (clink != NULL) {
		if (!(clink->header->flag & APA_FLAG_SUB)) {
			if (memcmp(clink->header->id, id, APA_IDMAX) == 0) {
				return clink;
			}
		}
		clink = GetNext(clink, err);
	}
	*err = *err ? *err : -ENOENT;
	return NULL;
}

/* Records the first free partition of each size. */
static void apaAddEmptyBlock(apa_header_t *header, u_int *emptyBlocks)
{
	int i;

	if (header->fstype == APA_TYPE_FREE) {
		for (i = 0; i < EMPTY_BLOCK_SIZES; i++) {
			if (header->nsector == 1 << i) {
				if (emptyBlocks[i] == 0) {
					emptyBlocks[i] = header->start;
					break;
				}
			}
		}
	}
}

/* Uses the smallest suitable free partition or appends an aligned partition at the end of the disk. */
static apa_cache_t *apaAddPartitionHere(int device, apa_params_t *params, u_int *emptyBlocks, u_int sector, int *err)
{
	apa_cache_t *clink_this;
	apa_cache_t *clink_next;
	apa_cache_t *clink_new;
	u_int i;
	u_int part_end;
	u_int padding;

	for (i = 0; i < EMPTY_BLOCK_SIZES; i++) {
		if ((1 << i) >= params->size && emptyBlocks[i] != 0) {
			return apaInsertPartition(device, params, emptyBlocks[i], err);
		}
	}
	clink_this = hdd_bget(device, sector, APA_IO_READ, err);
	part_end = clink_this->header->start + clink_this->header->nsector;
	padding = (part_end % params->size) ? params->size - part_end % params->size : 0;
	if (part_end + params->size + padding > hddDevices[device].totalLBA) {
		*err = -ENOSPC;
		hdd_bput(clink_this);
		return NULL;
	}
	if ((clink_next = hdd_bget(device, APA_SECTOR_MBR, APA_IO_READ, err)) == NULL) {
		hdd_bput(clink_this);
		return NULL;
	}
	while (part_end % params->size) {
		for (i = params->size / 2; i >= APA_GAP_PARTSIZE; i /= 2) {
			if (part_end % i == 0) {
				clink_new = NewEmpty(device, part_end, 0, clink_this->header->start, i);
				apaSetNext(clink_this, part_end);
				apaSetPrev(clink_next, clink_new->header->start);
				part_end += i;
				hdd_bflushall(device);
				hdd_bput(clink_this);
				clink_this = clink_new;
				break;
			}
		}
		if (i < APA_GAP_PARTSIZE) {
			/* the end is not multiple of 8 MB: no free partition can fill the gap,
				give up instead of looping forever */
			*err = -ENOSPC;
			hdd_bput(clink_this);
			hdd_bput(clink_next);
			return NULL;
		}
	}
	if ((clink_new = apaFillHeader(device, params, part_end, 0, clink_this->header->start, params->size, err))
	    != NULL) {
		apaSetNext(clink_this, part_end);
		apaSetPrev(clink_next, clink_new->header->start);
		hdd_bflushall(device);
	}
	hdd_bput(clink_this);
	hdd_bput(clink_next);
	return clink_new;
}

/* Opens a partition and creates it if requested. */
static int apaOpen(int device, hdd_file_slot_t *fileSlot, apa_params_t *params, int flags)
{
	int rv;
	u_int emptyBlocks[EMPTY_BLOCK_SIZES];
	apa_cache_t *clink;
	apa_cache_t *clink_zero;
	u_int sector = 0;

	clink = hdd_bget(device, APA_SECTOR_MBR, APA_IO_READ, &rv);
	memset(emptyBlocks, 0, sizeof(emptyBlocks));
	while (clink != NULL) {
		sector = clink->sector;
		if (!(clink->header->flag & APA_FLAG_SUB)) {
			if (memcmp(clink->header->id, params->id, APA_IDMAX) == 0) {
				break;
			}
		}
		apaAddEmptyBlock(clink->header, emptyBlocks);
		clink = GetNext(clink, &rv);
	}
	if (rv != 0) {
		return rv;
	}
	if (clink == NULL && (flags & O_CREAT)) {
		if ((rv = apaCheckPartitionMax(device, params->size)) < 0) {
			return rv;
		}
		if ((clink = apaAddPartitionHere(device, params, emptyBlocks, sector, &rv)) != NULL) {
			/* Clear the first two sectors of both the data area and the file system. */
			u_int data_sector = clink->header->start + APA_SUB_RESERVED;
			u_int fs_sector = clink->header->start + APA_MAIN_RESERVED;

			clink_zero = hdd_btmp();
			memset(clink_zero->header, 0, sizeof(apa_header_t));
			apaAtaIO(device, clink_zero->header, data_sector, APA_HEADER_NSECTOR, ATA_DIR_WRITE);
			apaAtaIO(device, clink_zero->header, fs_sector, APA_HEADER_NSECTOR, ATA_DIR_WRITE);
			hdd_bput(clink_zero);
		}
	} else {
		rv = -ENOENT;
	}
	if (clink != NULL) {
		fileSlot->parts[0].start = clink->header->start;
		fileSlot->parts[0].nsector = clink->header->nsector;
		memcpy(&fileSlot->parts[1], clink->header->subs, sizeof(clink->header->subs));
		fileSlot->type = clink->header->fstype;
		fileSlot->nsub = clink->header->nsub;
		memcpy(fileSlot->id, clink->header->id, APA_IDMAX);
		hdd_bput(clink);
		if ((rv = apaPassCmp(clink->header->fpwd, params->fpwd)) == 0) {
			return 0;
		}
		/* A read password alone cannot grant write access. */
		if (flags & O_WRONLY) {
			return -EACCES;
		}
		rv = apaPassCmp(clink->header->rpwd, params->rpwd);
	}
	return rv;
}

static inline int fioIsOpen(char *id)
{
	int i;

	for (i = 0; i < maxOpen; i++) {
		if (fileSlots[i].f != NULL && memcmp(fileSlots[i].id, id, APA_IDMAX) == 0) {
			return 1;
		}
	}
	return 0;
}

/* Removes sub-partitions in reverse order before deleting the main partition. */
static int apaRemove(int device, char *id, char *fpwd)
{
	u_int nsub;
	apa_cache_t *clink;
	apa_cache_t *clink_sub;
	int rv;

	if (fioIsOpen(id)) {
		return -EBUSY;
	}
	if ((clink = apaFindPartition(device, id, &rv)) != NULL) {
		if ((rv = apaPassCmp(clink->header->fpwd, fpwd)) == 0) {
			nsub = clink->header->nsub;
			clink->header->nsub = 0;
			clink->flags |= CACHE_FLAG_DIRTY;
			hdd_bflushall(device);
			while (nsub--) {
				if ((clink_sub = hdd_bget(device, clink->header->subs[nsub].start, APA_IO_READ, &rv))
				    != NULL) {
					if ((rv = RemovePartition(clink_sub)) != 0) {
						break;
					}
				}
			}
			if (rv == 0) {
				return RemovePartition(clink);
			}
		}
		hdd_bput(clink);
	}
	return rv;
}

/* Adds a sub-partition of the size given in argp to the open partition. */
static int ioctl2AddSub(hdd_file_slot_t *fileSlot, char *argp)
{
	int rv;
	int device = fileSlot->f->unit;
	apa_params_t params;
	u_int emptyBlocks[EMPTY_BLOCK_SIZES];
	apa_cache_t *clink;
	u_int length;
	u_int sector;
	u_int last = 0;
	u_int number;

	if (!(fileSlot->f->mode & O_WRONLY)) {
		return -EACCES;
	}
	if (fileSlot->nsub >= APA_MAXSUB) {
		return -EFBIG;
	}
	memset(&params, 0, sizeof(apa_params_t));
	if ((rv = fioPartitionSizeLookUp(argp)) < 0) {
		return rv;
	}
	params.size = rv;
	params.flags = APA_FLAG_SUB;
	params.type = fileSlot->type;
	number = fileSlot->nsub + 1;            /* after the last sub-partition */
	params.main = fileSlot->parts[0].start;
	params.number = number;

	if ((rv = apaCheckPartitionMax(device, params.size)) < 0) {
		return rv;
	}
	memset(emptyBlocks, 0, sizeof(emptyBlocks));
	clink = hdd_bget(device, APA_SECTOR_MBR, APA_IO_READ, &rv);
	while (clink != NULL) {
		last = clink->sector;
		apaAddEmptyBlock(clink->header, emptyBlocks);
		clink = GetNext(clink, &rv);
	}
	if (rv != 0) {
		return rv;
	}
	if ((clink = apaAddPartitionHere(device, &params, emptyBlocks, last, &rv)) == NULL) {
		return rv;
	}
	sector = clink->header->start;
	length = clink->header->nsector;
	hdd_bput(clink);
	if ((clink = hdd_bget(device, fileSlot->parts[0].start, APA_IO_READ, &rv)) == NULL) {
		return rv;
	}
	clink->header->subs[clink->header->nsub].start = sector;
	clink->header->subs[clink->header->nsub].nsector = length;
	clink->header->nsub++;
	fileSlot->nsub++;
	fileSlot->parts[fileSlot->nsub].start = sector;
	fileSlot->parts[fileSlot->nsub].nsector = length;
	clink->flags |= CACHE_FLAG_DIRTY;
	hdd_bflushall(device);
	hdd_bput(clink);
	return rv;
}

/* Removes the last sub-partition of the open partition. */
static int ioctl2DeleteLastSub(hdd_file_slot_t *fileSlot)
{
	int rv;
	int device = fileSlot->f->unit;
	apa_cache_t *mainPart;
	apa_cache_t *subPart;

	if (!(fileSlot->f->mode & O_WRONLY)) {
		return -EACCES;
	}
	if (fileSlot->nsub == 0) {
		return -ENOENT;
	}
	if ((mainPart = hdd_bget(device, fileSlot->parts[0].start, APA_IO_READ, &rv)) != NULL) {
		if ((subPart = hdd_bget(device, mainPart->header->subs[mainPart->header->nsub - 1].start, APA_IO_READ,
		         &rv))
		    != NULL) {
			fileSlot->nsub--;
			mainPart->header->nsub--;
			mainPart->flags |= CACHE_FLAG_DIRTY;
			hdd_bflushall(device);
			rv = RemovePartition(subPart);
		}
		hdd_bput(mainPart);
	}
	return rv;
}

/* The private fields hold the sub-partition index or count and the starting sector. */
static void fioGetStatFiller(apa_cache_t *clink, struct stat *stat)
{
	stat->st_mode = clink->header->fstype;
	stat->st_attr = clink->header->flag;
	stat->st_size = clink->header->nsector;
	stat->st_hisize = 0;
	memcpy(stat->st_ctime, &clink->header->date, sizeof(apa_time_t));
	memcpy(stat->st_atime, &clink->header->date, sizeof(apa_time_t));
	memcpy(stat->st_mtime, &clink->header->date, sizeof(apa_time_t));
	if (clink->header->flag & APA_FLAG_SUB) {
		stat->st_private[0] = clink->header->number;
	} else {
		stat->st_private[0] = clink->header->nsub;
	}
	stat->st_private[1] = 0;
	stat->st_private[2] = 0;
	stat->st_private[3] = 0;
	stat->st_private[4] = 0;
	stat->st_private[5] = clink->header->start;
}

/* Swaps the named partition with "_tmp", keeping the passwords with the name. */
static int devctlSwapTemp(int device, char *argp)
{
	int rv;
	apa_params_t params;
	char tmpId[APA_IDMAX];
	apa_cache_t *partTemp;
	apa_cache_t *partNew;

	if ((rv = fioGetInput(argp, &params)) < 0) {
		return rv;
	}
	memset(tmpId, 0, sizeof(tmpId));
	strcpy(tmpId, APA_TMP_ID);
	if ((partTemp = apaFindPartition(device, tmpId, &rv)) == NULL) {
		return rv;
	}
	if ((partNew = apaFindPartition(device, params.id, &rv)) != NULL) {
		if ((rv = apaPassCmp(partNew->header->fpwd, params.fpwd)) == 0) {
			memcpy(partTemp->header->id, partNew->header->id, APA_IDMAX);
			memcpy(partTemp->header->rpwd, partNew->header->rpwd, APA_PASSMAX);
			memcpy(partTemp->header->fpwd, partNew->header->fpwd, APA_PASSMAX);
			memset(partNew->header->id, 0, 8);  /* NOTE: bug: clears 8 of the 32 bytes of the id */
			strcpy(partNew->header->id, APA_TMP_ID);
			memset(partNew->header->rpwd, 0, APA_PASSMAX);
			memset(partNew->header->fpwd, 0, APA_PASSMAX);
			partTemp->flags |= CACHE_FLAG_DIRTY;
			partNew->flags |= CACHE_FLAG_DIRTY;
			hdd_bflushall(device);
		}
		hdd_bput(partNew);
	}
	hdd_bput(partTemp);
	return rv;
}

/* Marks the damaged partition by its start sector. Zero clears the mark. */
static void apaSetPartErrorSector(int device, u_int lba)
{
	apa_cache_t *clink;

	clink = hdd_btmp();
	ErrSet(device, clink->header, APA_SECTOR_PART_ERROR, lba);
	hdd_bput(clink);
}

/* Returns one if the error record contains a sector number. */
static int apaGetPartErrorSector(int device, u_int lba, u_int *lba_out)
{
	apa_cache_t *clink;
	int rv;

	if ((clink = hdd_btmp()) == NULL) {
		return -ENOMEM;
	}
	if ((rv = apaAtaIO(device, clink->header, lba, 1, ATA_DIR_READ)) == 0) {
		if (lba_out != NULL) {
			*lba_out = *(u_int *)clink->header;
		}
		if (*(u_int *)clink->header != 0) {
			rv = 1;
		}
	}
	hdd_bput(clink);
	return rv;
}

static int devctlSetOsdMBR(int device, hdd_osd_mbr_t *mbrInfo)
{
	int rv;
	apa_cache_t *clink;

	if ((clink = hdd_bget(device, APA_SECTOR_MBR, APA_IO_READ, &rv)) != NULL) {
		clink->header->mbr.osd_start = mbrInfo->start;
		clink->header->mbr.osd_count = mbrInfo->size;
		clink->flags |= CACHE_FLAG_DIRTY;
		hdd_bflushall(device);
		hdd_bput(clink);
	}
	return rv;
}

/* Returns the damaged partition ID and clears stale marks that no longer identify a main partition. */
static int apaGetPartErrorName(int device, char *name)
{
	u_int lba;
	int rv;
	apa_cache_t *clink;

	if ((rv = apaGetPartErrorSector(device, APA_SECTOR_PART_ERROR, &lba)) > 0) {
		rv = 0;
		clink = hdd_bget(device, APA_SECTOR_MBR, APA_IO_READ, &rv);
		while (clink != NULL) {
			if (clink->header->fstype != APA_TYPE_FREE && !(clink->header->flag & APA_FLAG_SUB)
			    && clink->header->start == lba) {
				if (name != NULL) {
					strncpy(name, clink->header->id, APA_IDMAX);
				}
				hdd_bput(clink);
				return 1;
			}
			clink = GetNext(clink, &rv);
		}
		if (rv == 0) {
			apaSetPartErrorSector(device, 0);
		}
	}
	return rv;
}

/* Transfers whole sectors at the current position. The result is a byte count. */
static int fioDataTransfer(iop_file_t *f, void *buf, int size, int dir)
{
	hdd_file_slot_t *fileSlot = f->privdata;
	u_int nsectors = (u_int)size / APA_SECTOR_SIZE;
	int rv;

	if (size & (APA_SECTOR_SIZE - 1)) {
		return -EINVAL;
	}
	if (nsectors == 0) {
		return 0;
	}
	WaitSema(fioSema);
	rv = apaAtaIO(f->unit, buf, fileSlot->position + fileSlot->parts[0].start + APA_SUB_RESERVED, nsectors, dir);
	SignalSema(fioSema);
	if (rv == 0) {
		fileSlot->position += nsectors;
		rv = nsectors * APA_SECTOR_SIZE;
	}
	return rv;
}

static int ioctl2Transfer(int device, hdd_file_slot_t *fileSlot, struct hdd_xfer *arg)
{
	u_int sub = arg->sub;
	u_int sector = arg->sector;
	u_int size = arg->size;

	if (fileSlot->nsub < sub) {
		return -ENODEV;
	}
	/* Skip the sub-partition header or the entire reserved area of the main partition. */
	if (sub == 0 ? sector < APA_MAIN_RESERVED : sector < APA_HEADER_NSECTOR) {
		return -ENXIO;
	}
	if (fileSlot->parts[sub].nsector < sector + size) {
		return -ENXIO;
	}
	return apaAtaIO(device, arg->buf, fileSlot->parts[sub].start + sector, size, arg->mode);
}

static int hddInit(iop_device_t *f)
{
	struct SemaParam sema;

	sema.attr = SA_THPRI;
	sema.initCount = 1;
	sema.maxCount = 1;
	sema.option = 0;
	fioSema = CreateSema(&sema);
	return 0;
}

static int hddDeinit(iop_device_t *f)
{
	DeleteSema(fioSema);
	return 0;
}

/* Creates an empty APA table and optionally records the OSD location in its MBR. */
static inline int apaFormat(int device, hdd_osd_mbr_t *mbrInfo)
{
	int rv;
	apa_cache_t *clink;
	u_int i;

	/* Clear the error records and any old file system signatures at partition boundaries. */
	clink = hdd_btmp();
	memset(clink->header, 0, sizeof(apa_header_t));
	if ((rv = apaAtaIO(device, clink->header, APA_SECTOR_SECTOR_ERROR, 1, ATA_DIR_WRITE)) != 0
	    || (rv = apaAtaIO(device, clink->header, APA_SECTOR_PART_ERROR, 1, ATA_DIR_WRITE)) != 0) {
		hdd_bput(clink);
	} else {
		for (i = 0; i + APA_MAIN_RESERVED < hddDevices[device].totalLBA; i += APA_MIN_PARTSIZE) {
			apaAtaIO(device, clink->header, i + APA_MAIN_RESERVED, APA_HEADER_NSECTOR, ATA_DIR_WRITE);
		}

		hdd_bput(clink);
		if ((rv = hdd_LogClear(device)) != 0) {
			return rv;
		}

		if ((clink = hdd_bget(device, APA_SECTOR_MBR, APA_IO_WRITE, &rv)) != NULL) {
			memset(clink->header, 0, sizeof(apa_header_t));
			clink->header->magic = APA_MAGIC;
			clink->header->nsector = APA_MIN_PARTSIZE;
			clink->header->fstype = APA_TYPE_MBR;
			strcpy(clink->header->id, APA_MBR_ID);
			apaSetPasswords(clink, APA_MBR_PASSWORD);

			if (mbrInfo != NULL) {
				clink->header->mbr.osd_start = mbrInfo->start;
				clink->header->mbr.osd_count = mbrInfo->size;
			}
			strncpy(clink->header->mbr.magic, APA_MBR_MAGIC, sizeof(clink->header->mbr.magic));
			clink->header->mbr.version = APA_MBR_VERSION;
			clink->header->mbr.nsector = 0;
			hdd_SetDate(&clink->header->date);
			hdd_SetDate(&clink->header->mbr.date);
			clink->header->sum = CalcSum(clink->header);
			clink->flags |= CACHE_FLAG_DIRTY;
			hdd_bflush(clink);
			sceAtaFlushCache(device);
			hdd_bput(clink);
			hddDevices[device].status = HDD_STAT_READY;
			hddDevices[device].format = APA_MBR_VERSION;
		}
	}
	return rv;
}

static int hddFormat(iop_file_t *f, const char *dev, const char *blockdev, void *arg, int arglen)
{
	if (f->unit >= HDD_MAX_DEVICES) {
		return -ENXIO;
	}
	return apaFormat(f->unit, arg);
}

/* Opens a partition, or the list of partitions for dopen(). */
static int hddOpen(iop_file_t *f, const char *name, int flags, int mode)
{
	int rv;
	apa_params_t params;
	hdd_file_slot_t *fileSlot;

	if (f->unit >= HDD_MAX_DEVICES || hddDevices[f->unit].status != HDD_STAT_READY) {
		return -ENODEV;
	}
	if (!(f->mode & O_DIROPEN)) {
		if ((rv = fioGetInput(name, &params)) < 0) {
			return rv;
		}
	}
	WaitSema(fioSema);
	if ((rv = getFileSlot(&params, &fileSlot)) == 0) {  /* NOTE: bug: params is not set for dopen() */
		if (!(f->mode & O_DIROPEN)) {
			rv = apaOpen(f->unit, fileSlot, &params, flags);
		} else {
			fileSlot->parts[0].start = APA_SECTOR_MBR;
		}
		if (!rv) {
			fileSlot->f = f;
			f->privdata = fileSlot;
		}
	}
	SignalSema(fioSema);
	return rv;
}

static int hddClose(iop_file_t *f)
{
	hdd_file_slot_t *fileSlot = f->privdata;

	WaitSema(fioSema);
	memset(fileSlot, 0, sizeof(hdd_file_slot_t));
	SignalSema(fioSema);
	return 0;
}

static int hddRead(iop_file_t *f, void *buf, int size)
{
	return fioDataTransfer(f, buf, size, ATA_DIR_READ);
}

static int hddWrite(iop_file_t *f, void *buf, int size)
{
	if (!(f->mode & O_WRONLY)) {
		return -EACCES;
	}
	return fioDataTransfer(f, buf, size, ATA_DIR_WRITE);
}

/* Seeks in whole sectors. SEEK_END uses the start of the file system as its base. */
static int hddLseek(iop_file_t *f, int offset, int whence)
{
	int rv;
	hdd_file_slot_t *fileSlot;
	u_int base;
	int delta;
	u_int newpos;

	WaitSema(fioSema);
	fileSlot = f->privdata;
	base = 0;
	delta = offset / APA_SECTOR_SIZE;
	if (offset & (APA_SECTOR_SIZE - 1)) {
		rv = -EINVAL;
	} else {
		switch (whence) {
		case SEEK_SET:
			break;
		case SEEK_CUR:
			base = fileSlot->position;
			break;
		case SEEK_END:
			base = HDD_DATA_END;
			break;
		default:
			rv = -EINVAL;
			goto out;
		}
		newpos = base + delta;
		if ((delta < 0 && newpos > base) || (delta > 0 && newpos < base)) {
			rv = -EINVAL;
		} else {
			fileSlot->position = newpos;
			rv = newpos * APA_SECTOR_SIZE;
		}
	}
out:
	SignalSema(fioSema);
	return rv;
}

static int hddIoctl2(iop_file_t *f, int req, void *argp, u_int arglen, void *bufp, u_int buflen)
{
	int rv = 0;
	hdd_file_slot_t *fileSlot = f->privdata;
	u_int lba;

	WaitSema(fioSema);
	switch (req) {
	case HIOCADDSUB:
		rv = ioctl2AddSub(fileSlot, (char *)argp);
		break;
	case HIOCDELSUB:
		rv = ioctl2DeleteLastSub(fileSlot);
		break;
	case HIOCNSUB:
		rv = fileSlot->nsub;
		break;
	case HIOCFLUSH:
		rv = sceAtaFlushCache(f->unit) ? -EIO : 0;
		break;
	case HIOCXFER:
		rv = ioctl2Transfer(f->unit, fileSlot, argp);
		break;
	case HIOCGETSIZE:
		rv = fileSlot->parts[*(u_int *)argp].nsector;  /* NOTE: bug: the index is not checked against nsub */
		break;
	case HIOCSETPARTERROR:
		apaSetPartErrorSector(f->unit, fileSlot->parts[0].start);
		break;
	case HIOCGETPARTERROR:
		if ((rv = apaGetPartErrorSector(f->unit, APA_SECTOR_PART_ERROR, &lba)) > 0) {
			if (lba == fileSlot->parts[0].start) {
				apaSetPartErrorSector(f->unit, 0);
			}
			rv = 0;
		}
		break;
	default:
		rv = -EINVAL;
		break;
	}
	SignalSema(fioSema);
	return rv;
}

static int hddRemove(iop_file_t *f, const char *name)
{
	int rv;
	apa_params_t params;

	if ((rv = fioGetInput(name, &params)) < 0) {
		return rv;
	}
	WaitSema(fioSema);
	rv = apaRemove(f->unit, params.id, params.fpwd);
	SignalSema(fioSema);
	return rv;
}

static int hddGetStat(iop_file_t *f, const char *name, void *stat)
{
	apa_cache_t *clink;
	apa_params_t params;
	int rv;

	if ((rv = fioGetInput(name, &params)) < 0) {
		return rv;
	}
	WaitSema(fioSema);
	if ((clink = apaFindPartition(f->unit, params.id, &rv)) != NULL) {
		if ((rv = apaPassCmp(clink->header->rpwd, params.rpwd)) == 0
		    || (rv = apaPassCmp(clink->header->fpwd, params.fpwd)) == 0) {
			fioGetStatFiller(clink, stat);
		}
		hdd_bput(clink);
	}
	SignalSema(fioSema);
	return rv;
}

/* Lists each sub-partition under the ID of its main partition. */
static int hddDread(iop_file_t *f, void *buf)
{
	struct dirent *dirent = buf;
	int rv;
	hdd_file_slot_t *fileSlot = f->privdata;
	apa_cache_t *clink;
	apa_cache_t *clink_main;

	if (!(f->mode & O_DIROPEN)) {
		return -ENOTDIR;
	}
	if (fileSlot->parts[0].start == DREAD_END) {
		return 0;
	}
	WaitSema(fioSema);
	if ((clink = hdd_bget(f->unit, fileSlot->parts[0].start, APA_IO_READ, &rv)) != NULL) {
		if (clink->header->nsector != 0) {
			if (clink->header->flag & APA_FLAG_SUB) {
				if ((clink_main = hdd_bget(f->unit, clink->header->main, APA_IO_READ, &rv)) != NULL) {
					rv = strlen(clink_main->header->id);
					strcpy(dirent->d_name, clink_main->header->id);
					hdd_bput(clink_main);
				}
			} else {
				rv = strlen(clink->header->id);
				strcpy(dirent->d_name, clink->header->id);
			}
			fioGetStatFiller(clink, &dirent->d_stat);
			if (clink->header->next == 0) {
				fileSlot->parts[0].start = DREAD_END;
			} else {
				fileSlot->parts[0].start = clink->header->next;
			}
		}
		hdd_bput(clink);
	}
	SignalSema(fioSema);
	return rv;
}

static int hddDevctl(iop_file_t *f, const char *devname, int cmd, void *arg, u_int arglen, void *bufp, u_int buflen)
{
	int rv = 0;
	hdd_ata_xfer_t *xfer;

	WaitSema(fioSema);
	switch (cmd) {
	case HDIOC_MAXSECTOR:
		rv = hddDevices[f->unit].partitionMaxSize;
		break;
	case HDIOC_TOTALSECTOR:
		rv = hddDevices[f->unit].totalLBA;
		break;
	case HDIOC_IDLE:
		rv = sceAtaIdle(f->unit, *(u_char *)arg);
		break;
	case HDIOC_FLUSH:
		rv = sceAtaFlushCache(f->unit) ? -EIO : 0;
		break;
	case HDIOC_SWAPTMP:
		rv = devctlSwapTemp(f->unit, (char *)arg);
		break;
	case HDIOC_DEV9OFF: {
		int i;

		for (i = 0; i < HDD_MAX_DEVICES; i++) {
			if (hddDevices[i].status == HDD_STAT_READY) {
				sceAtaSmartSaveAttr(i);
			}
		}
		Dev9CardStop();
		break;
	}
	case HDIOC_STATUS:
		rv = hddDevices[f->unit].status;
		break;
	case HDIOC_FORMATVER:
		rv = hddDevices[f->unit].format;
		break;
	case HDIOC_SMARTSTAT:
		rv = sceAtaSmartReturnStatus(f->unit);
		break;
	case HDIOC_IDLEIMMEDIATE:
		rv = sceAtaIdleImmediate(f->unit);
		break;
	case HDIOC_GETTIME:
		rv = hdd_SetDate((apa_time_t *)bufp);
		break;
	case HDIOC_SCEIDENTIFY:
		rv = sceAtaGetSceId(f->unit, bufp);
		break;
	case HDIOC_SETOSDMBR:
		rv = devctlSetOsdMBR(f->unit, (hdd_osd_mbr_t *)arg);
		break;
	case HDIOC_GETSECTORERROR:
		rv = apaGetPartErrorSector(f->unit, APA_SECTOR_SECTOR_ERROR, NULL);
		break;
	case HDIOC_GETERRORPARTNAME:
		rv = apaGetPartErrorName(f->unit, (char *)bufp);
		break;
	case HDIOC_READSECTOR:
		xfer = arg;
		rv = apaAtaIO(f->unit, bufp, xfer->lba, xfer->size, ATA_DIR_READ);
		break;
	case HDIOC_WRITESECTOR:
		xfer = arg;
		rv = apaAtaIO(f->unit, xfer + 1, xfer->lba, xfer->size, ATA_DIR_WRITE);
		break;
	case HDIOC_FREESECTOR:
	case HDIOC_INSTSEC:
		rv = GetInstallableSize(f->unit, (u_int *)bufp, hddDevices);
		break;
	default:
		rv = -EINVAL;
		break;
	}
	SignalSema(fioSema);
	return rv;
}

static int hddUnsupported(void)
{
	return -1;
}

static iop_device_ops_t hddOps = {
	hddInit,
	hddDeinit,
	hddFormat,
	hddOpen,
	hddClose,
	hddRead,
	hddWrite,
	hddLseek,
	(void *)hddUnsupported,     /* ioctl */
	hddRemove,
	(void *)hddUnsupported,     /* mkdir */
	(void *)hddUnsupported,     /* rmdir */
	(void *)hddOpen,            /* dopen */
	hddClose,                   /* dclose */
	hddDread,
	hddGetStat,
	(void *)hddUnsupported,     /* chstat */
	(void *)hddUnsupported,     /* rename */
	(void *)hddUnsupported,     /* chdir */
	(void *)hddUnsupported,     /* sync */
	(void *)hddUnsupported,     /* mount */
	(void *)hddUnsupported,     /* umount */
	(void *)hddUnsupported,     /* lseek64 */
	hddDevctl,
	(void *)hddUnsupported,     /* symlink */
	(void *)hddUnsupported,     /* readlink */
	hddIoctl2,
};

static iop_device_t hddFioDev = {
	"hdd",
	IOP_DT_FS | IOP_DT_FSEXT,
	1,                          /* version */
	"HDD",
	&hddOps,
};

/* APA-Jail of the PSBBN Definitive Patch: the first sector carries the signature "APAJ-A2" and a DOS partition
   table whose first partition (type 0x17) holds the APA partitions; the RECOVERY and exFAT partitions follow it. A new
   APA partition must end before them, so the end of that first partition becomes the end of the disk for the APA
   partitions. Without APA-Jail, or with a table that does not fit the disk, the size of the disk is kept. */
#define APAJAIL_MAGIC_OFFSET 224
#define DOS_PART_TABLE       446
#define DOS_TYPE_APA         0x17

static u_int GetLE32(const u_char *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (u_int)p[3] << 24;
}

static u_int apaJailLimit(int device, u_int totalLBA)
{
	u_char buf[APA_SECTOR_SIZE];
	u_char *entry = buf + DOS_PART_TABLE;
	u_int start, count, end;

	if (apaAtaIO(device, buf, APA_SECTOR_MBR, 1, ATA_DIR_READ) != 0) {
		return totalLBA;
	}
	if (memcmp(buf + APAJAIL_MAGIC_OFFSET, "APAJ-A2", 8) != 0 || buf[510] != 0x55 || buf[511] != 0xAA
	    || entry[4] != DOS_TYPE_APA) {
		return totalLBA;
	}
	start = GetLE32(entry + 8);
	count = GetLE32(entry + 12);
	end = start + count;
	if (count == 0 || end < start || end >= totalLBA) {
		return totalLBA;
	}
	printf("hdd: APA-Jail: APA partitions end at sector %u of %u\n", end, totalLBA);
	return end;
}

static int usage(void)
{
	printf("hdd: error: Usage: %s [-o <maxopen>]\n", progname);
	return NO_RESIDENT_END;
}

void hddStartupHook(void)
{}

int hdd_main(int argc, char *argv[])
{
	int i;
	int value;
	u_int cacheSize;
	int slotsSize;
	apa_time_t date;
	ata_devinfo_t *devinfo;
	char *slash;

	cacheSize = HDD_CACHE_MIN;
	progname = (slash = strrchr(argv[0], '/')) != NULL ? slash + 1 : argv[0];

	argc--;
	argv++;
	while (argc > 0 && argv[0][0] == '-') {
		if (strcmp("-o", argv[0]) == 0) {
			argc--;
			argv++;
			if (argc <= 0) {
				return usage();
			}
			value = strtol(argv[0], NULL, 10);
			maxOpen = value > 0 && value <= HDD_MAX_OPEN ? value : maxOpen;
		} else if (strcmp("-n", argv[0]) == 0) {
			argc--;
			argv++;
			if (argc <= 0) {
				return usage();
			}
			value = strtol(argv[0], NULL, 10);
			if (cacheSize < value) {
				cacheSize = value;
			}
		} else {
			return usage();
		}
		argc--;
		argv++;
	}

	if (sizeof(apa_header_t) != APA_SECTOR_SIZE * APA_HEADER_NSECTOR) {
		printf("hdd: error: Partition = %d\n", sizeof(apa_header_t));
		return NO_RESIDENT_END;
	}
	if (hdd_SetDate(&date) != 0) {
		printf("hdd: error: could not get date\n");
		return NO_RESIDENT_END;
	}

	for (i = 0; i < HDD_MAX_DEVICES; i++) {
		if ((devinfo = sceAtaInit(i)) == NULL) {
			printf("hdd: error: ata initialization failed.\n");
			return NO_RESIDENT_END;
		}
		if (devinfo->exists && devinfo->has_packet == 0) {
			hddDevices[i].status--;
			hddDevices[i].totalLBA = devinfo->total_sectors;
			hddDevices[i].partitionMaxSize = GetMaxSector(hddDevices[i].totalLBA);
			if (UnLock(i) == 0) {
				hddDevices[i].status--;
			}
		}
	}

	slotsSize = maxOpen * sizeof(hdd_file_slot_t);
	if ((fileSlots = hdd_Malloc(slotsSize)) != NULL) {
		memset(fileSlots, 0, slotsSize);
	}
	hdd_binit(cacheSize);

	for (i = 0; i < HDD_MAX_DEVICES; i++) {
		if (hddDevices[i].status < HDD_STAT_LOCKED) {
			if (hdd_LogCheck(i) != 0) {
				return NO_RESIDENT_END;
			}
			if (IsFormatted(i, &hddDevices[i].format)) {
				hddDevices[i].status--;
				hddDevices[i].totalLBA = apaJailLimit(i, hddDevices[i].totalLBA);
			}
		}
	}

	DelDrv("hdd");
	if (AddDrv(&hddFioDev) != 0) {
		return NO_RESIDENT_END;
	}
	return RESIDENT_END;
}
