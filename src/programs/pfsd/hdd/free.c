/*
 * A deleted partition becomes an "__empty" extent. Adjacent free extents merge
 * when size and alignment allow. Trailing free space leaves the partition list.
 */

#include <string.h>
#include "hdd.h"

/* A partition is a power of two in size, aligned to its size. */
#define IS_POWER_OF_TWO(x)  ((((x) - 1) & (x)) == 0)

/* Builds the header of a free partition in the cache. */
apa_cache_t *NewEmpty(int device, u_int start, u_int next, u_int prev, u_int length)
{
	apa_cache_t *clink;
	int err;

	if ((clink = hdd_bget(device, start, APA_IO_WRITE, &err)) == NULL) {
		return NULL;
	}
	memset(clink->header, 0, sizeof(apa_header_t));
	clink->header->magic = APA_MAGIC;
	clink->header->start = start;
	clink->header->next = next;
	clink->header->prev = prev;
	clink->header->nsector = length;
	strcpy(clink->header->id, APA_EMPTY_ID);
	hdd_SetDate(&clink->header->date);
	clink->flags |= CACHE_FLAG_DIRTY;
	return clink;
}

/* Preserves the extent and its links when clearing a partition. */
void apaMakeEmpty(apa_cache_t *clink)
{
	u_int start, next, prev, length;

	start = clink->header->start;
	next = clink->header->next;
	prev = clink->header->prev;
	length = clink->header->nsector;
	memset(clink->header, 0, sizeof(apa_header_t));
	clink->header->magic = APA_MAGIC;
	clink->header->start = start;
	clink->header->next = next;
	clink->header->prev = prev;
	clink->header->nsector = length;
	hdd_SetDate(&clink->header->date);
	strcpy(clink->header->id, APA_EMPTY_ID);
	clink->flags |= CACHE_FLAG_DIRTY;
}

/* Coalesces compatible free partitions to the left. */
static apa_cache_t *apaDeleteFixPrev(apa_cache_t *clink, int *err)
{
	apa_cache_t *neighbor;
	int device = clink->device;
	u_int length = clink->header->nsector;
	u_int old_length = length;
	u_int next = clink->header->next;
	u_int merged;

	while (clink->header->start != 0) {
		if ((neighbor = hdd_bget(device, clink->header->prev, APA_IO_READ, err)) == NULL) {
			hdd_bput(clink);
			return NULL;
		}
		merged = neighbor->header->nsector + length;
		if (neighbor->header->fstype != APA_TYPE_FREE || neighbor->header->start % merged != 0
		    || !IS_POWER_OF_TWO(merged)) {
			hdd_bput(neighbor);
			break;
		}
		length = merged;
		hdd_bput(clink);
		clink = neighbor;
	}
	if (length != old_length) {
		if ((neighbor = hdd_bget(device, next, APA_IO_READ, err)) == NULL) {
			hdd_bput(clink);
			return NULL;
		}
		clink->header->nsector = length;
		clink->header->next = clink->header->start + length;
		apaSetPrev(neighbor, clink->header->start);
		clink->flags |= CACHE_FLAG_DIRTY;
		hdd_bflushall(device);
		hdd_bput(neighbor);
	}
	return clink;
}

/* Coalesces compatible free partitions to the right. */
static apa_cache_t *apaDeleteFixNext(apa_cache_t *clink, int *err)
{
	apa_cache_t *neighbor;
	apa_header_t *header;
	int device = clink->device;
	u_int length = clink->header->nsector;
	u_int old_length = length;
	u_int next = clink->header->next;
	u_int merged;

	if (next) {
		do {
			if ((neighbor = hdd_bget(device, next, APA_IO_READ, err)) == NULL) {
				hdd_bput(clink);
				return NULL;
			}
			header = neighbor->header;
			merged = header->nsector + length;
			if (header->fstype != APA_TYPE_FREE || clink->header->start % merged != 0
			    || !IS_POWER_OF_TWO(merged)) {
				hdd_bput(neighbor);
				break;
			}
			length = merged;
			next = header->next;
			hdd_bput(neighbor);
		} while (next);
	}
	if (length != old_length) {
		if ((neighbor = hdd_bget(device, next, APA_IO_READ, err)) == NULL) {
			hdd_bput(clink);
			return NULL;
		}
		clink->header->nsector = length;
		clink->header->next = next;
		apaMakeEmpty(clink);
		apaSetPrev(neighbor, clink->header->start);
		hdd_bflushall(device);
		hdd_bput(neighbor);
	}
	return clink;
}

/* Removes a partition and releases its cache entry. */
int RemovePartition(apa_cache_t *clink)
{
	apa_cache_t *clink_mbr;
	int err = 0;
	int device = clink->device;
	u_int start, length;
	int i;

	if (clink->header->start == 0) {
		hdd_bput(clink);
		return -EACCES;
	}
	if (clink->header->next == 0) {
		/* Unlink the last partition and any adjacent free space before it. */
		if ((clink_mbr = hdd_bget(device, APA_SECTOR_MBR, APA_IO_READ, &err)) == NULL) {
			hdd_bput(clink);
			return err;
		}
		do {
			hdd_bput(clink);
			if ((clink = hdd_bget(device, clink->header->prev, APA_IO_READ, &err)) == NULL) {
				return err;     /* NOTE: bug: clink_mbr is not freed */
			}
			apaSetNext(clink, 0);
			apaSetPrev(clink_mbr, clink->header->start);
			hdd_bflushall(device);
		} while (clink->header->fstype == APA_TYPE_FREE);
		hdd_bput(clink_mbr);
	} else {
		start = clink->header->start;
		length = clink->header->nsector;
		for (i = 0; i < 2; i++) {      /* A merge on one side may enable a second merge on the other. */
			if ((clink = apaDeleteFixPrev(clink, &err)) == NULL) {
				return err;
			}
			if ((clink = apaDeleteFixNext(clink, &err)) == NULL) {
				return err;
			}
		}
		if (start == clink->header->start && length == clink->header->nsector) {
			apaMakeEmpty(clink);
			hdd_bflushall(device);
		}
	}
	hdd_bput(clink);
	return err;
}
