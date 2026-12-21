/*
 * Each descriptor uses its first segment for the descriptor itself.
 */

#include <stdio.h>
#include <string.h>
#include "pfs.h"

/* The first word is the checksum itself, for both direct and indirect descriptors. */
u_int SdCalcSum(const u_int *words)
{
	u_int sum = 0, i;

	for (i = 1; i < BLOCK_SIZE / sizeof(*words); i++)
		sum += words[i];
	return sum;
}

pfs_cache_t *SdGetFile(pfs_mount_t *mount, u_int sub, u_int number, int *error)
{
	return bget(mount, sub, number << mount->block_shift, PFS_CACHE_FLAG_SEGD, error);
}

void SdModified(pfs_cache_t *entry)
{
	SetDate(&entry->u.inode->mtime);
	entry->u.inode->atime = entry->u.inode->mtime;
	pfsCacheMarkDirty(entry);
}

static pfs_cache_t *SdGetNext(pfs_cache_t *entry, int *error)
{
	bput(entry);
	if (!entry->u.descriptor->next.number) {
		printf("pfs: error: %s(), there is no next segment descriptor\n", __FUNCTION__);
		*error = -EINVAL;
		return NULL;
	}
	return bget(entry->pfsMount, entry->u.descriptor->next.sub,
	    entry->u.descriptor->next.number << entry->pfsMount->block_shift, PFS_CACHE_FLAG_SEGI, error);
}

/* Converts a file-wide segment number to a slot in its direct or indirect descriptor. */
u_int pfsFixIndex(u_int segment)
{
	if (segment < PFS_INODE_MAX_BLOCKS)
		return segment;
	return (segment - PFS_INODE_MAX_BLOCKS) % INDIRECT_COUNT;
}

int PosAdvanceSegment(pfs_cache_t *entry, pfs_blockpos_t *pos)
{
	int error = 0;

	if (pos->offset)
		return printf("pfs: panic: this is a bug.\n");
	if (!pfsFixIndex(pos->segment + 1)) {
		pfs_cache_t *next = bdup(pos->entry);

		next = SdGetNext(next, &error);
		if (!next)
			return error;
		bput(pos->entry);
		pos->entry = next;
		pos->segment++;
		if (pos->segment == entry->u.inode->segments - 1)
			return -EINVAL;
	}
	pos->zone = 0;
	pos->segment++;
	return error;
}

u_int PosAdvanceLessThanZone(pfs_blockpos_t *pos, u64 distance)
{
	pfs_mount_t *mount = pos->entry->pfsMount;
	u_int zones = distance / mount->zone_size;

	pos->offset += distance % mount->zone_size;
	if (pos->offset >= mount->zone_size) {
		pos->offset -= mount->zone_size;
		zones++;
	}
	return zones;
}

int PosAdvance(pfs_blockpos_t *pos, u64 distance, u_int segments)
{
	int error = 0;
	u_int remaining = PosAdvanceLessThanZone(pos, distance);

	while (remaining) {
		u_int index = pfsFixIndex(pos->segment);
		pfs_blockinfo_t *run = &pos->entry->u.descriptor->data[index];

		if (remaining + pos->zone < run->count) {
			pos->zone += remaining;
			break;
		}
		remaining -= run->count - pos->zone;
		if (pos->segment + 1 == segments) {
			pos->zone = run->count;
			if (remaining || pos->offset) {
				printf("pfs: panic: fp exceeds file.\n");
				return -EINVAL;
			}
		} else {
			pos->zone = 0;
			pos->segment++;
		}
		if (!pfsFixIndex(pos->segment)) {
			pos->entry = SdGetNext(pos->entry, &error);
			if (!pos->entry)
				break;
			remaining++;
		}
	}
	return error;
}

int fp2pos(pfs_cache_t *entry, pfs_blockpos_t *pos, u64 distance)
{
	pos->entry = bdup(entry);
	pos->offset = 0;
	if (entry->u.inode->size) {
		pos->segment = FIRST_DATA_SEGMENT;
		pos->zone = 0;
	} else {
		/* no data yet: the end of the inode's own zone, where the first segment will follow */
		pos->segment = 0;
		pos->zone = 1;
	}
	return PosAdvance(pos, distance, entry->u.inode->segments);
}

pfs_cache_t *pos2blk(pfs_blockpos_t *pos, int *error)
{
	pfs_mount_t *mount = pos->entry->pfsMount;
	pfs_blockinfo_t *run = &pos->entry->u.descriptor->data[pfsFixIndex(pos->segment)];

	return bget(mount, run->sub, ((run->number + pos->zone) << mount->block_shift) + pos->offset / pfs.block_size,
	    0, error);
}

pfs_cache_t *fp2blk(pfs_cache_t *entry, u64 distance, u_int *offset, int *error)
{
	pfs_blockpos_t pos;
	pfs_cache_t *data;

	*error = fp2pos(entry, &pos, distance);
	if (*error)
		return NULL;
	*offset = pos.offset % pfs.block_size;
	data = pos2blk(&pos, error);
	bput(pos.entry);
	return data;
}

void SdNew(pfs_cache_t *entry, pfs_blockinfo_t *run, u_short mode, u_short uid, u_short gid)
{
	memset(entry->u.data, 0, pfs.block_size);
	entry->u.inode->magic = PFS_SEGD_MAGIC;
	entry->u.inode->self = *run;
	entry->u.inode->last = *run;
	entry->u.inode->mode = mode;
	entry->u.inode->uid = uid;
	entry->u.inode->gid = gid;
	if ((mode & FIO_S_IFMT) == FIO_S_IFDIR) {
		entry->u.inode->attr = ATTR_PROTECTED;
		entry->u.inode->size = SECTOR_SIZE;
		entry->u.inode->allocated_zones = INITIAL_RUN_ZONES;
		entry->u.inode->segments = 2; /* the inode and the first data segment */
	} else {
		entry->u.inode->size = 0;
		entry->u.inode->allocated_zones = 1;
		entry->u.inode->segments = 1;
	}
	SetDate(&entry->u.inode->ctime);
	entry->u.inode->atime = entry->u.inode->mtime = entry->u.inode->ctime;
	entry->u.inode->descriptors = 1;
	entry->u.inode->data[0] = *run;
	entry->u.inode->alloc_sub = run->sub;
	pfsCacheMarkDirty(entry);
}

#define FREE_PERCENT(free, total) ((u_int)((u64)(free) * 100 / (total)))
#define FREE_MARGIN 10 /* percentage points below the average before another partition is chosen */

static u_int pfsGetMostFreeSub(pfs_mount_t *mount)
{
	u_int best = 0, sub = 0, selected = 0;

	for (; sub < mount->sub_count + 1; sub++) {
		u_int zones = mount->device->size(mount->fd, sub) >> mount->sector_shift;
		u_int percent = FREE_PERCENT(mount->free_by_sub[sub], zones);

		if (percent > best) {
			best = percent;
			selected = sub;
		}
	}
	return selected;
}

pfs_cache_t *SdEmpty(pfs_cache_t *dir, u_short mode, u_short uid, u_short gid, int *error)
{
	pfs_blockinfo_t run;
	pfs_mount_t *mount = dir->pfsMount;
	pfs_cache_t *entry;

	if ((mode & FIO_S_IFMT) == FIO_S_IFDIR) {
		u_int average, local;

		dir->u.inode->alloc_sub =
		    dir->u.inode->alloc_sub + 1 > mount->sub_count ? 0 : dir->u.inode->alloc_sub + 1;
		run.sub = dir->u.inode->alloc_sub;
		run.number = 0;
		average = FREE_PERCENT(mount->free_zones, mount->zones);
		local = FREE_PERCENT(mount->free_by_sub[run.sub],
		    mount->device->size(mount->fd, run.sub) >> mount->sector_shift);
		if (local < average && average - local > FREE_MARGIN)
			run.sub = pfsGetMostFreeSub(mount);
	} else {
		run = dir->u.inode->self;
	}
	run.count = 1;
	*error = zalloc(mount, &run, INITIAL_RUN_ZONES);
	if (*error < 0)
		return NULL;
	/* NOTE: bug: a cache allocation failure leaves the inode zone allocated. */
	entry =
	    bget(mount, run.sub, run.number << mount->block_shift, PFS_CACHE_FLAG_SEGD | PFS_CACHE_FLAG_NOLOAD, error);
	if (entry) {
		SdNew(entry, &run, mode, uid, gid);
		if ((mode & FIO_S_IFMT) == FIO_S_IFDIR) {
			pfs_blockinfo_t allocated = run;

			*error = zalloc(mount, &run, 0);
			if (*error < 0) {
				bput(entry);
				zfree(mount, &allocated);
				return NULL;
			}
			entry->u.inode->data[FIRST_DATA_SEGMENT] = run;
		}
	}
	return entry;
}

u_int SdSegmentRealloc(pfs_cache_t *entry, pfs_blockpos_t *pos, u_int count)
{
	pfs_blockinfo_t *run;
	u_int added;

	if (!pfsFixIndex(pos->segment))
		return 0;
	run = &pos->entry->u.descriptor->data[pfsFixIndex(pos->segment)];
	added = zrealloc(entry->pfsMount, run, count);
	if (added) {
		run->count += added;
		entry->u.inode->allocated_zones += added;
		pfsCacheMarkDirty(pos->entry);
		pfsCacheMarkDirty(entry);
	}
	return added;
}

int SdSegmentAlloc(pfs_cache_t *entry, pfs_blockpos_t *pos, u_int count)
{
	pfs_blockinfo_t run, *last;
	int error = 0;
	pfs_mount_t *mount = entry->pfsMount;
	u_int requested = count;

	if (bisempty())
		return -ENOMEM;
	if (!pfsFixIndex(entry->u.inode->segments)) {
		pfs_cache_t *next;

		last = &pos->entry->u.descriptor->data[pfsFixIndex(pos->segment)];
		run.sub = last->sub;
		run.number = last->number + last->count;
		run.count = 1;
		error = zalloc(mount, &run, entry->u.inode->allocated_zones);
		if (error < 0)
			return error;
		next = bget(mount, run.sub, run.number << mount->block_shift,
		    PFS_CACHE_FLAG_SEGI | PFS_CACHE_FLAG_NOLOAD, &error);
		memset(next->u.data, 0, BLOCK_SIZE);
		next->u.descriptor->magic = PFS_SEGI_MAGIC;
		next->u.descriptor->owner = entry->u.inode->self;
		next->u.descriptor->previous = pos->entry->u.descriptor->data[0];
		next->u.descriptor->data[0] = run;
		pfsCacheMarkDirty(next);
		entry->u.inode->allocated_zones += run.count;
		entry->u.inode->segments++;
		entry->u.inode->last = run;
		entry->u.inode->descriptors++;
		pfsCacheMarkDirty(entry);
		pos->segment++;
		pos->zone = 0;
		pos->entry->u.descriptor->next = run;
		pfsCacheMarkDirty(pos->entry);
		bput(pos->entry);
		pos->entry = next;
	}
	last = &pos->entry->u.descriptor->data[pfsFixIndex(pos->segment)];
	run.sub = last->sub;
	run.number = last->number + last->count;
	run.count = count;
	error = zalloc(mount, &run, entry->u.inode->allocated_zones);
	if (error < 0)
		return error;
	entry->u.inode->allocated_zones += run.count;
	entry->u.inode->segments++;
	pfsCacheMarkDirty(entry);
	pos->zone = 0;
	pos->segment++;
	pos->entry->u.descriptor->data[pfsFixIndex(entry->u.inode->segments - 1)] = run;
	pfsCacheMarkDirty(pos->entry);
	count -= run.count;
	if (count)
		count -= SdSegmentRealloc(entry, pos, count);
	return requested - count;
}

static pfs_cache_t *pfsGetLastDescriptor(pfs_cache_t *entry, int *error)
{
	pfs_inode_t *inode = entry->u.inode;
	int direct = inode->last.sub == inode->self.sub && inode->last.number == inode->self.number;

	return bget(entry->pfsMount, inode->last.sub, inode->last.number << entry->pfsMount->block_shift,
	    direct ? PFS_CACHE_FLAG_SEGD : PFS_CACHE_FLAG_SEGI, error);
}

int SdZoneAlloc(pfs_cache_t *entry, u_int size, int preallocate)
{
	pfs_blockpos_t pos;
	int error = 0;
	u_int unit = entry->pfsMount->zone_size;
	u_int count = ZONES_FOR(size, unit);

	if (!preallocate
	    && entry->u.inode->size + size
	        <= (u64)(entry->u.inode->allocated_zones - entry->u.inode->descriptors) * unit)
		return 0;
	pos.entry = pfsGetLastDescriptor(entry, &error);
	if (pos.entry) {
		pos.segment = entry->u.inode->segments - 1;
		pos.offset = 0;
		pos.zone = 0;
		count -= SdSegmentRealloc(entry, &pos, count);
		while (count) {
			error = SdSegmentAlloc(entry, &pos, count);
			if (error < 0)
				break;
			count -= error;
			error = 0;
		}
		bput(pos.entry);
	}
	return error;
}

static inline void freeZoneRun(pfs_mount_t *mount, pfs_blockinfo_t *run)
{
	zfree(mount, run);
	bcleanall(mount, run->sub, run->number << mount->block_shift, (run->number + run->count) << mount->block_shift);
}

void SdZoneFreeUnused(pfs_cache_t *entry)
{
	pfs_blockinfo_t tail;
	int error;
	pfs_mount_t *mount = entry->pfsMount;
	pfs_inode_t *inode = entry->u.inode;
	u_int descriptors = 1;
	u_int segments = inode->segments;
	u_int needed = inode->size / mount->zone_size + (inode->size % mount->zone_size != 0);
	u_int remaining = needed, i;
	pfs_cache_t *current;
	pfs_blockinfo_t *run;

	if (inode->allocated_zones == needed + inode->descriptors)
		return;
	tail.number = 0;
	current = bdup(entry);
	for (i = FIRST_DATA_SEGMENT; i < segments && remaining; i++) {
		if (!pfsFixIndex(i)) {
			current = SdGetNext(current, &error);
			if (!current)
				return;
			descriptors++;
			continue;
		}
		run = &current->u.descriptor->data[pfsFixIndex(i)];
		if (remaining < run->count) {
			/* NOTE: bug: the retained and released zone counts are exchanged. */
			run->count -= remaining;
			tail.sub = run->sub;
			tail.number = run->number + run->count;
			tail.count = remaining;
			pfsCacheMarkDirty(current);
			remaining = 0;
		} else {
			remaining -= run->count;
		}
	}
	entry->u.inode->segments = i;
	entry->u.inode->allocated_zones = needed + descriptors;
	entry->u.inode->descriptors = descriptors;
	entry->u.inode->last = current->u.descriptor->data[0];
	pfsCacheMarkDirty(entry);
	if (tail.number)
		zfree(mount, &tail);
	for (; i < segments; i++) {
		if (!pfsFixIndex(i)) {
			current = SdGetNext(current, &error);
			if (!current)
				return;
		}
		run = &current->u.descriptor->data[pfsFixIndex(i)];
		freeZoneRun(mount, run);
	}
	bput(current);
}

void SdZoneFree(pfs_cache_t *entry)
{
	int error;
	pfs_cache_t *current = bdup(entry);
	pfs_mount_t *mount = current->pfsMount;
	u_int i;

	for (i = 0; i < entry->u.inode->segments; i++) {
		u_int index = pfsFixIndex(i);
		pfs_blockinfo_t *run;

		if (i && !index) {
			current = SdGetNext(current, &error);
			if (!current)
				return;
		}
		run = &current->u.descriptor->data[index];
		freeZoneRun(mount, run);
	}
	bput(current);
}

pfs_blockinfo_t *pos2seg(pfs_blockpos_t *pos)
{
	return &pos->entry->u.descriptor->data[pfsFixIndex(pos->segment)];
}
