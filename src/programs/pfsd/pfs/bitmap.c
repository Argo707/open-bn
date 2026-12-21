/*
 * Each bit represents a zone. The main partition has a reserved area before its bitmap.
 */

#include <stdio.h>
#include "pfs.h"

#define MARK_ALLOCATED 0
#define MARK_FREE 1
#define WORD_BITS 32
#define WORDS_PER_SECTOR (SECTOR_SIZE / 4)
#define MAX_SEARCH_RUN 32 /* cap on the preferred run length, in zones */
#define WORD_MASK (WORD_BITS - 1)
#define MAP_END(map) ((map).full_blocks + ((map).tail_bits != 0))
#define MAP_BYTES(map) ((map).index == (map).full_blocks ? (map).tail_bits / 8 : pfs.block_size)

/* a position in the bitmap of one partition, and its extent */
typedef struct {
	u_int index, word, bit;       /* bitmap block, word within it, bit within the word */
	u_int full_blocks, tail_bits; /* complete bitmap blocks, zones mapped by the partial last one */
} pfs_bitmap_info_t;

static void pfsBitmapSetupInfo(pfs_mount_t *mount, pfs_bitmap_info_t *map, u_int sub, u_int zone)
{
	u_int size = mount->device->size(mount->fd, sub);
	u_int zones = size >> mount->sector_shift;

	map->index = zone / pfs.bits_per_block;
	map->word = (zone % pfs.bits_per_block) / WORD_BITS;
	map->bit = zone & WORD_MASK;
	map->full_blocks = zones / pfs.bits_per_block;
	map->tail_bits = zones % pfs.bits_per_block;
}

/* The bitmap starts one zone into a sub-partition, and one zone after the superblock on the main one. */
static inline pfs_cache_t *pfsBitmapGetChunk(pfs_mount_t *mount, u_int sub, u_int index)
{
	int error;
	u_int number = (1 << mount->block_shift) + index;

	if (!sub)
		number += PFS_SUPER_SECTOR >> pfs.sector_shift;
	return bget(mount, sub, number, PFS_CACHE_FLAG_BITMAP, &error);
}

static void pfsBitmapAllocFree(pfs_cache_t *entry, int release, u_int sub, u_int index, u_int word, u_int bit,
    u_int count)
{
	while (entry) {
		u_int *ptr;
		u_int *end = (u_int *)(entry->u.bytes + pfs.block_size);

		for (ptr = entry->u.words + word; ptr < end && count; ptr++, bit = 0) {
			u_int i;

			for (i = bit; i < WORD_BITS && count; i++, count--) {
				if (!release) {
					if (*ptr & (1 << i))
						printf("pfs: error: tried to allocate used block\n");
					*ptr |= 1 << i;
				} else {
					if (!(*ptr & (1 << i)))
						printf("pfs: error: tried to free unused block\n");
					*ptr &= ~(1 << i);
				}
			}
		}
		word = 0;
		pfsCacheMarkDirty(entry);
		index++;
		bput(entry);
		if (!count)
			break;
		entry = pfsBitmapGetChunk(entry->pfsMount, sub, index);
	}
}

static int pfsBitmapAllocZones(pfs_mount_t *mount, pfs_blockinfo_t *run, u_int length)
{
	pfs_bitmap_info_t map;
	u_int start_bit, start_word, start_block, found;

	start_bit = start_word = start_block = found = 0;
	pfsBitmapSetupInfo(mount, &map, run->sub, run->number);
	for (; map.index < MAP_END(map); map.index++, map.word = 0) {
		pfs_cache_t *entry = pfsBitmapGetChunk(mount, run->sub, map.index);
		int *ptr, *end;

		if (!entry)
			return 0;
		end = (int *)(entry->u.bytes + MAP_BYTES(map));
		for (ptr = (int *)entry->u.data + map.word; ptr < end; ptr++, map.bit = 0) {
			u_int bit;

			for (bit = map.bit; bit < WORD_BITS; bit++) {
				if (!((*ptr >> bit) & 1)) {
					if (!found) {
						start_bit = bit;
						start_word = ptr - (int *)entry->u.data;
						start_block = map.index;
					}
					if (++found == length) {
						run->number = start_block * pfs.bits_per_block + start_word * WORD_BITS
						    + start_bit;
						if (found < run->count)
							run->count = found;
						/* NOTE: bug: the main partition comparison omits the reserved area. */
						if (entry->block != (1 << mount->block_shift) + start_block) {
							bput(entry);
							entry = pfsBitmapGetChunk(mount, run->sub, start_block);
						}
						pfsBitmapAllocFree(entry, MARK_ALLOCATED, run->sub, start_block,
						    start_word, start_bit, run->count);
						return 1;
					}
				} else {
					found = 0;
				}
			}
		}
		bput(entry);
	}
	return 0;
}

int zalloc(pfs_mount_t *mount, pfs_blockinfo_t *run, u_int maximum)
{
	int remaining = mount->sub_count + 1;
	u_int length, limit;

	if (run->sub >= remaining)
		run->sub = 0;
	if (run->number)
		remaining++;
	limit = maximum > MAX_SEARCH_RUN ? MAX_SEARCH_RUN : maximum;
	if (limit < run->count)
		limit = run->count;
	while (remaining--) {
		for (length = limit; length; length >>= 1) {
			if (mount->free_by_sub[run->sub] >= length && pfsBitmapAllocZones(mount, run, length)) {
				mount->free_by_sub[run->sub] -= run->count;
				mount->free_zones -= run->count;
				return 0;
			}
		}
		run->number = 0;
		run->sub++;
		if (run->sub == mount->sub_count + 1)
			run->sub = 0;
	}
	return -ENOSPC;
}

u_int zrealloc(pfs_mount_t *mount, pfs_blockinfo_t *run, u_int count)
{
	pfs_bitmap_info_t map;
	u_int added = 0;

	pfsBitmapSetupInfo(mount, &map, run->sub, run->number + run->count);
	if (count > MAX_RUN - run->count)
		count = MAX_RUN - run->count;
	for (; map.index < MAP_END(map) && count; map.index++, map.word = 0) {
		pfs_cache_t *entry = pfsBitmapGetChunk(mount, run->sub, map.index);
		u_int *ptr, *end;

		if (!entry)
			break;
		end = (u_int *)(entry->u.bytes + MAP_BYTES(map));
		for (ptr = entry->u.words + map.word; ptr < end && count; ptr++, map.bit = 0) {
			u_int bit;

			for (bit = map.bit; bit < WORD_BITS && count; bit++) {
				if (*ptr & (1 << bit)) {
					bput(entry);
					goto done;
				}
				*ptr |= 1 << bit;
				added++;
				count--;
				pfsCacheMarkDirty(entry);
			}
		}
		bput(entry);
	}
done:
	mount->free_by_sub[run->sub] -= added;
	mount->free_zones -= added;
	return added;
}

void zfree(pfs_mount_t *mount, pfs_blockinfo_t *run)
{
	pfs_bitmap_info_t map;
	pfs_cache_t *entry;

	pfsBitmapSetupInfo(mount, &map, run->sub, run->number);
	entry = pfsBitmapGetChunk(mount, run->sub, map.index);
	if (entry) {
		pfsBitmapAllocFree(entry, MARK_FREE, run->sub, map.index, map.word, map.bit, run->count);
		mount->free_by_sub[run->sub] += run->count;
		mount->free_zones += run->count;
	}
}

/* Number of zero bits in each nibble. */
static u_int free_bits[] = { 4, 3, 3, 2, 3, 2, 2, 1, 3, 2, 2, 1, 2, 1, 1, 0 };

u_int zcountfree(pfs_mount_t *mount, u_int sub)
{
	pfs_bitmap_info_t map;
	u_int count = 0;

	pfsBitmapSetupInfo(mount, &map, sub, 0);
	for (; map.index < MAP_END(map); map.index++) {
		u_int i, bytes = MAP_BYTES(map);
		pfs_cache_t *entry = pfsBitmapGetChunk(mount, sub, map.index);

		if (entry) {
			u_char *data = entry->u.bytes;

			for (i = 0; i < bytes; i++)
				count += free_bits[data[i] & 0x0f] + free_bits[data[i] >> 4];
			bput(entry);
		}
	}
	return count;
}

void zshow(pfs_mount_t *mount)
{
	pfs_bitmap_info_t map;
	u_int sub;

	for (sub = 0; sub < mount->sub_count + 1; sub++) {
		u_int bits = pfs.bits_per_block;

		pfsBitmapSetupInfo(mount, &map, sub, 0);
		for (; map.index < MAP_END(map); map.index++) {
			pfs_cache_t *entry = pfsBitmapGetChunk(mount, sub, map.index);
			u_char *data = entry->u.bytes;
			u_int sector, offset = 0;

			if (map.index == map.full_blocks)
				bits = map.tail_bits;
			for (sector = 0; sector < (u_int)(1 << pfs.sector_shift); sector++) {
				if (offset >= bits / 8)
					break;
				ShowSector(data);
				offset += SECTOR_SIZE;
				data += SECTOR_SIZE;
			}
			bput(entry);
		}
	}
}

static inline int zonesToBytes(int zones)
{
	int extra = (zones % 8 != 0);

	return zones / 8 + extra;
}

static inline int bytesToSectors(int bytes)
{
	int extra = (bytes % SECTOR_SIZE != 0);

	return bytes / SECTOR_SIZE + extra;
}

static u_int pfsGetBitmapSizeSectors(u_int shift, u_int sectors)
{
	int zones = sectors / (1U << shift);
	int bytes = zonesToBytes(zones);

	return bytesToSectors(bytes);
}

u_int zcountzone(u_int shift, u_int sectors)
{
	u_int size = pfsGetBitmapSizeSectors(shift, sectors);
	u_int unit = 1 << shift;
	int extra = size % unit != 0;

	return size / unit + extra;
}

int zinit(pfs_block_device_t *device, int fd, u_int sub, int reserved, u_int shift, u_int fill)
{
	int error = 0;
	u_int size = device->size(fd, sub);
	u_int sector = 1 << shift;
	u_int count = pfsGetBitmapSizeSectors(shift, size);
	pfs_cache_t *entry;

	/* Only the main partition reserves more than zone 0: its bitmap follows the superblock. */
	if ((u_int)reserved > 1)
		sector += PFS_SUPER_SECTOR;
	reserved += zcountzone(shift, size);
	entry = btmp(&error);
	if (entry) {
		u_int *data = entry->u.words;
		int i, word;

		for (i = 0; i < WORDS_PER_SECTOR; i++)
			data[i] = fill;
		/* Only the first sector carries the reservation for the volume metadata. */
		for (i = word = 0; i < reserved; i++) {
			if (i && !(i & WORD_MASK))
				word++;
			data[word] |= 1U << (i & WORD_MASK);
		}
		for (; count; count--, sector++) {
			error = device->transfer(fd, data, sub, sector, 1, ATA_DIR_WRITE);
			if (error < 0)
				break;
			for (i = 0; i < WORDS_PER_SECTOR; i++)
				data[i] = fill;
		}
		bput(entry);
	}
	return error;
}
