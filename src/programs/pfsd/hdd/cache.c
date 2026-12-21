/*
 * Cache of two-sector APA headers. Unreferenced entries form a least-recently-used list.
 * Changed headers reach disk through the journal.
 */

#include <stdio.h>
#include <string.h>
#include "hdd.h"

/* the device and sector of a buffer that holds no header of the disk */
#define CACHE_NO_DEVICE     (-1)
#define CACHE_NO_SECTOR     ((u_int)-1)

static apa_cache_t *cacheBuf;       /* the head of the list, then the buffers */
static u_int cacheSize;             /* the number of buffers */

/* Transfers a header and records its sector on the drive if a read fails. */
int apaCacheTransfer(apa_cache_t *clink, int dir)
{
	int err;

	if (dir != APA_IO_READ) {
		err = WritePartition(clink->device, clink->header, clink->sector);
	} else {
		err = ReadPartition(clink->device, clink->header, clink->sector);
	}
	if (err) {
		printf("hdd: error: disk err %d on device %d, sector %d, type %d\n", err, clink->device, clink->sector,
		    dir);
		if (dir == APA_IO_READ) {
			ErrSet(clink->device, clink->header, APA_SECTOR_SECTOR_ERROR, clink->sector);
		}
	}
	/* NOTE: bug: a failed write also clears the dirty flag. */
	clink->flags &= ~CACHE_FLAG_DIRTY;
	return err;
}

void hdd_bflush(apa_cache_t *clink)
{
	if (clink->flags & CACHE_FLAG_DIRTY) {
		apaCacheTransfer(clink, APA_IO_WRITE);
	}
}

/* Commits changed headers to the journal before updating the partition table. */
void hdd_bflushall(int device)
{
	u_int i;

	for (i = 1; i < cacheSize + 1; i++) {
		if ((cacheBuf[i].flags & CACHE_FLAG_DIRTY) && cacheBuf[i].device == device) {
			hdd_LogAdd(&cacheBuf[i]);
		}
	}
	hdd_LogWrite(device);
	for (i = 1; i < cacheSize + 1; i++) {
		if ((cacheBuf[i].flags & CACHE_FLAG_DIRTY) && cacheBuf[i].device == device) {
			apaCacheTransfer(&cacheBuf[i], APA_IO_WRITE);
		}
	}
	/* NOTE: bug: the journal is cleared even if a header could not be written. */
	hdd_LogClear(device);
}

static inline apa_cache_t *apaCacheFind(int device, u_int sector)
{
	u_int i;

	for (i = 1; i < cacheSize + 1; i++) {
		if (cacheBuf[i].sector == sector && cacheBuf[i].device == device) {
			return &cacheBuf[i];
		}
	}
	return NULL;
}

#define FREE_LIST_EMPTY(head) ((head)->link.prev == &(head)->link && (head)->link.prev->next == (head)->link.prev)

/* Takes the least recently used free buffer for a partition header. */
static inline apa_cache_t *apaCacheGet(int device, u_int sector)
{
	apa_cache_t *clink;

	if (FREE_LIST_EMPTY(cacheBuf)) {
		printf("hdd: error: free buffer empty\n");
		return NULL;
	}
	clink = (apa_cache_t *)cacheBuf->link.next;
	if (clink->flags & CACHE_FLAG_DIRTY) {
		printf("hdd: error: dirty buffer allocated\n");
	}
	clink->flags = 0;
	clink->nused = 1;
	clink->device = device;
	clink->sector = sector;
	return (apa_cache_t *)hdd_ListDelete(&clink->link);
}

/* Reads the header on a cache miss unless the caller will overwrite it. */
apa_cache_t *hdd_bget(int device, u_int sector, int mode, int *err)
{
	apa_cache_t *clink;

	*err = 0;
	if ((clink = apaCacheFind(device, sector)) != NULL) {
		if (clink->nused == 0) {
			clink = (apa_cache_t *)hdd_ListDelete(&clink->link);
		}
		clink->nused++;
	} else {
		clink = apaCacheGet(device, sector);
		if (clink == NULL) {
			*err = -ENOMEM;
		} else if (mode == APA_IO_READ) {
			if ((*err = apaCacheTransfer(clink, APA_IO_READ)) < 0) {
				clink->nused = 0;
				clink->device = CACHE_NO_DEVICE;
				hdd_ListInsertAfter(&cacheBuf->link, &clink->link);
				clink = NULL;
			}
		}
	}
	return clink;
}

void hdd_bput(apa_cache_t *clink)
{
	if (clink == NULL) {
		printf("hdd: error: null buffer returned\n");
		return;
	}
	if (clink->nused == 0) {
		printf("hdd: error: unused cache returned\n");
		return;
	}
	if (clink->flags & CACHE_FLAG_DIRTY) {
		printf("hdd: error: dirty buffer returned\n");
	}
	if (--clink->nused == 0) {
		hdd_ListInsertAfter(cacheBuf->link.prev, &clink->link);
	}
}

/* Borrows a buffer without associating it with a disk sector. */
apa_cache_t *hdd_btmp(void)
{
	return apaCacheGet(CACHE_NO_DEVICE, CACHE_NO_SECTOR);
}

int hdd_binit(u_int size)
{
	apa_header_t *header;
	u_int i;

	cacheSize = size;
	if ((header = hdd_Malloc(size * sizeof(apa_header_t))) == NULL
	    || (cacheBuf = hdd_Malloc((size + 1) * sizeof(apa_cache_t))) == NULL) {
		return -ENOMEM;
	}
	memset(cacheBuf, 0, (size + 1) * sizeof(apa_cache_t));
	cacheBuf->link.next = &cacheBuf->link;
	cacheBuf->link.prev = &cacheBuf->link;
	for (i = 1; i < size + 1; i++) {
		cacheBuf[i].header = header++;
		cacheBuf[i].device = CACHE_NO_DEVICE;
		hdd_ListInsertAfter(cacheBuf->link.prev, &cacheBuf[i].link);
	}
	return 0;
}
