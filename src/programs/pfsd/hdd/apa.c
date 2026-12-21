/*
 * APA partition traversal and free space accounting.
 */

#include <stdio.h>
#include "hdd.h"

/* Releases the current cache entry and follows the forward link, checking the back link. */
apa_cache_t *GetNext(apa_cache_t *clink, int *err)
{
	u_int start = clink->header->start;

	hdd_bput(clink);
	if (clink->header->next != 0) {
		if ((clink = hdd_bget(clink->device, clink->header->next, APA_IO_READ, err)) != NULL) {
			if (start != clink->header->prev) {
				printf("hdd: warning: Invalid partition information. start != prev\n");
				apaSetPrev(clink, start);
				hdd_bflushall(clink->device);
			}
			return clink;
		}
	}
	return NULL;
}

/* Free extents of at least 1 GB contribute their full size. */
#define APA_FREE_SUM_MIN    0x200000

/* A second small extent of the same size sets all the smaller size bits. */
static void apaCalculateFree(u_int *free, u_int sectors)
{
	if (sectors >= APA_FREE_SUM_MIN) {
		*free += sectors;
	} else if ((*free & sectors) == 0) {
		*free |= sectors;
	} else {
		for (sectors /= 2; sectors >= APA_MIN_PARTSIZE; sectors /= 2) {
			*free |= sectors;
		}
	}
}

/* Counts both free partitions and the unpartitioned tail of the disk. */
int GetInstallableSize(int device, u_int *free, hdd_device_t *deviceinfo)
{
	apa_cache_t *clink;
	apa_header_t *header;
	u_int sectors = 0;
	u_int partMax;
	int err;

	clink = hdd_bget(device, APA_SECTOR_MBR, APA_IO_READ, &err);
	*free = 0;
	while (clink != NULL) {
		header = clink->header;
		if (header->fstype == APA_TYPE_FREE) {
			apaCalculateFree(free, header->nsector);
		}
		sectors += header->nsector;
		clink = GetNext(clink, &err);
	}
	if (err == 0) {
		do {
			for (partMax = deviceinfo[device].partitionMaxSize; partMax >= APA_MIN_PARTSIZE; partMax /= 2) {
				if (sectors % partMax == 0 && sectors + partMax < deviceinfo[device].totalLBA) {
					apaCalculateFree(free, partMax);
					sectors += partMax;
					break;
				}
			}
		} while (partMax >= APA_MIN_PARTSIZE);
	}
	return err;
}
