/*
 * Metadata cache. Entries without references stay on the circular free list.
 */

#include <stdio.h>
#include <string.h>
#include "pfs.h"

/* Entry 0 is the head of the free list, the buffers are entries 1 to pfsCacheNumBuffers. */
static pfs_cache_t *pfsCacheBuf;
static u_int pfsCacheNumBuffers;

static int pfsCacheTransfer(pfs_cache_t *entry, int mode)
{
	pfs_mount_t *mount = entry->pfsMount;
	int result;

	if (!mount->error) {
		result = mount->device->transfer(mount->fd, entry->u.data, entry->sub, entry->block << pfs.sector_shift,
		    1 << pfs.sector_shift, mode);
		if (!result && mode == ATA_DIR_READ) {
			if ((entry->state.fields.flags & PFS_CACHE_FLAG_SEGD)
			    && entry->u.descriptor->magic != PFS_SEGD_MAGIC)
				result = -EIO;
			if ((entry->state.fields.flags & PFS_CACHE_FLAG_SEGI)
			    && entry->u.descriptor->magic != PFS_SEGI_MAGIC)
				result = -EIO;
			if (entry->state.fields.flags & (PFS_CACHE_FLAG_SEGD | PFS_CACHE_FLAG_SEGI)) {
				if (entry->u.descriptor->checksum != SdCalcSum(entry->u.words))
					result = -EIO;
			}
		}
		if (result) {
			printf("pfs: error: disk error partition %d, block %d, err %d\n", entry->sub, entry->block,
			    result);
			mount->device->mark_error(mount->fd);
			SpFlagOperation(mount, entry->u.data, PFS_FSCK_STAT_WRITE_ERROR, PFS_MODE_SET_FLAG);
			mount->error = result;
		}
	}
	/* NOTE: bug: even failed or skipped writes clear the dirty flag. */
	entry->state.fields.flags &= ~PFS_CACHE_FLAG_DIRTY;
	return mount->error;
}

void bflushall(pfs_mount_t *mount)
{
	u_int i;
	int dirty = 0;

	for (i = 1; i < pfsCacheNumBuffers + 1; i++) {
		if (pfsCacheBuf[i].pfsMount == mount && (pfsCacheBuf[i].state.fields.flags & PFS_CACHE_FLAG_DIRTY))
			dirty = 1;
	}
	if (!dirty)
		return;

	LogAdd(mount, pfsCacheBuf + 1, pfsCacheNumBuffers);
	for (i = 1; i < pfsCacheNumBuffers + 1; i++) {
		if (pfsCacheBuf[i].pfsMount == mount && (pfsCacheBuf[i].state.fields.flags & PFS_CACHE_FLAG_DIRTY))
			pfsCacheTransfer(&pfsCacheBuf[i], ATA_DIR_WRITE);
	}
	/* NOTE: bug: the log is discarded even if a cache write failed. */
	LogClear(mount);
}

void binvalidateall(pfs_mount_t *mount)
{
	u_int i;

	bflushall(mount);
	for (i = 1; i < pfsCacheNumBuffers + 1; i++)
		if (pfsCacheBuf[i].pfsMount == mount)
			pfsCacheBuf[i].pfsMount = NULL;
}

void bcleanall(pfs_mount_t *mount, u_int sub, u_int start, u_int end)
{
	u_int i;

	for (i = 1; i < pfsCacheNumBuffers + 1; i++) {
		pfs_cache_t *entry = &pfsCacheBuf[i];

		if (entry->pfsMount == mount && entry->sub == sub && entry->block >= start && entry->block < end)
			entry->state.fields.flags &= ~PFS_CACHE_FLAG_DIRTY;
	}
}

#define FREE_LIST_EMPTY(head) ((head)->link.prev == &(head)->link && (head)->link.prev->next == (head)->link.prev)

static pfs_cache_t *pfsCacheAlloc(pfs_mount_t *mount, u_int sub, u_int block, int flags, int *error)
{
	pfs_cache_t *entry;

	if (FREE_LIST_EMPTY(pfsCacheBuf)) {
		printf("pfs: error: free buffer list is empty\n");
		*error = -ENOMEM;
		return NULL;
	}
	entry = (pfs_cache_t *)pfsCacheBuf->link.next;
	if (!entry)
		printf("pfs: panic: null pointer allocated\n");
	if (entry->pfsMount && (entry->state.fields.flags & PFS_CACHE_FLAG_DIRTY))
		bflushall(entry->pfsMount);
	entry->pfsMount = mount;
	entry->sub = sub;
	entry->block = block;
	entry->state.fields.flags = flags & PFS_CACHE_FLAG_MASKTYPE;
	entry->state.fields.nused = 1;
	return (pfs_cache_t *)ListDelete(&entry->link);
}

static inline pfs_cache_t *pfsCacheFind(pfs_mount_t *mount, u_int sub, u_int block, int flags)
{
	u_int i;

	for (i = 1; i < pfsCacheNumBuffers + 1; i++) {
		pfs_cache_t *entry = &pfsCacheBuf[i];

		if (entry->pfsMount && entry->pfsMount == mount && entry->block == block && entry->sub == sub) {
			entry->state.fields.flags =
			    (flags & PFS_CACHE_FLAG_MASKTYPE) | (entry->state.fields.flags & PFS_CACHE_FLAG_MASKSTATUS);
			return entry;
		}
	}
	return NULL;
}

pfs_cache_t *bget(pfs_mount_t *mount, u_int sub, u_int block, int flags, int *error)
{
	pfs_cache_t *entry;

	*error = 0;
	entry = pfsCacheFind(mount, sub, block, flags);
	if (entry) {
		if (!entry->state.fields.nused)
			entry = (pfs_cache_t *)ListDelete(&entry->link);
		entry->state.fields.nused++;
	} else {
		entry = pfsCacheAlloc(mount, sub, block, flags, error);
		if (entry && !(flags & PFS_CACHE_FLAG_NOLOAD)) {
			if ((*error = pfsCacheTransfer(entry, ATA_DIR_READ)) < 0) {
				entry->pfsMount = NULL;
				bput(entry);
				entry = NULL;
			}
		}
	}
	return entry;
}

void bput(pfs_cache_t *entry)
{
	if (!entry) {
		printf("pfs: warning: null buffer returned\n");
		return;
	}
	if (!entry->state.fields.nused) {
		printf("pfs: error: unused cache returned\n");
		return;
	}
	entry->state.fields.nused--;
	if (entry->pfsMount) {
		if (!entry->state.fields.nused)
			ListInsertAfter(pfsCacheBuf->link.prev, &entry->link);
	} else if (entry->state.fields.nused) {
		printf("pfs: warning: invalidated buffer is in use\n");
	} else {
		ListInsertAfter(&pfsCacheBuf->link, &entry->link);
	}
}

pfs_cache_t *bdup(pfs_cache_t *entry)
{
	entry->state.fields.nused++;
	return entry;
}

pfs_cache_t *btmp(int *error)
{
	*error = 0;
	return pfsCacheAlloc(NULL, 0, 0, 0, error);
}

int bisempty(void)
{
	return FREE_LIST_EMPTY(pfsCacheBuf);
}

int binit(u_int count, int size)
{
	u_char *data;
	u_int i;

	if (count > MAX_BUFFERS) {
		printf("pfs: error: number of buffers larger than 127.\n");
		return -EINVAL;
	}
	data = Malloc(size * count);
	if (!data || !(pfsCacheBuf = Malloc((count + 1) * sizeof(pfs_cache_t))))
		return -ENOMEM;
	pfsCacheNumBuffers = count;
	memset(pfsCacheBuf, 0, (count + 1) * sizeof(pfs_cache_t));
	pfsCacheBuf->link.prev = pfsCacheBuf->link.next = &pfsCacheBuf->link;
	for (i = 1; i < count + 1; i++) {
		pfsCacheBuf[i].u.data = data;
		ListInsertAfter(pfsCacheBuf->link.prev, &pfsCacheBuf[i].link);
		data += size;
	}
	return 0;
}
