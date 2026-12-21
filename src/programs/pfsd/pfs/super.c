/*
 * Superblock, journal placement and mounted partitions.
 */

#include <stdio.h>
#include <string.h>
#include "pfs.h"

/* zone sizes and the size of the journal, in bytes */
#define MIN_ZONE 2048
#define MAX_ZONE (128 * 1024)
#define LOG_SIZE (128 * 1024)
#define ROOT_MODE (FIO_S_IFDIR | 0777)

typedef struct {
	u_int magic, version;
	u_int driver; /* the PFS_VERSION that formatted the partition */
	u_int status; /* PFS_FSCK_STAT_* */
	u_int zone_size, sub_count;
	pfs_blockinfo_t log, root;
} pfs_super_block_t;

static pfs_mount_t *pfsMountBuf;

int SpFlagOperation(pfs_mount_t *mount, void *data, u_int mask, int operation)
{
	pfs_super_block_t *super = data;

	if (!mount->device->transfer(mount->fd, super, 0, PFS_SUPER_SECTOR, 1, ATA_DIR_READ)) {
		switch (operation) {
		case PFS_MODE_SET_FLAG:
			super->status |= mask;
			break;
		case PFS_MODE_REMOVE_FLAG:
			super->status &= ~mask;
			break;
		default:
			return (super->status & mask) != 0;
		}
		mount->device->transfer(mount->fd, super, 0, PFS_SUPER_SECTOR, 1, ATA_DIR_WRITE);
		mount->device->flush(mount->fd);
	}
	return 0;
}

static int pfsCheckZoneSize(u_int size)
{
	if ((size & (size - 1)) || size < MIN_ZONE || size > MAX_ZONE) {
		printf("pfs: error: invalid zone size\n");
		return 0;
	}
	return 1;
}

static inline int formatRoot(pfs_block_device_t *device, int fd, pfs_super_block_t *super, u_int shift)
{
	int error;
	pfs_cache_t *entry = btmp(&error);
	pfs_blockinfo_t *root = &super->root;

	if (entry) {
		DirDotEntry(entry, root, root);
		error = device->transfer(fd, entry->u.data, 0, (super->root.number + 1) << shift, 1 << pfs.sector_shift,
		    ATA_DIR_WRITE);
		if (!error) {
			SdNew(entry, root, ROOT_MODE, 0, 0);
			entry->u.inode->data[FIRST_DATA_SEGMENT].sub = 0;
			entry->u.inode->data[FIRST_DATA_SEGMENT].number = super->root.number + 1;
			entry->u.inode->data[FIRST_DATA_SEGMENT].count = 1;
			entry->u.inode->checksum = SdCalcSum(entry->u.words);
			error = device->transfer(fd, entry->u.data, 0, super->root.number << shift,
			    1 << pfs.sector_shift, ATA_DIR_WRITE);
		}
		bput(entry);
	}
	return error;
}

int SpWrite(pfs_block_device_t *device, int fd, u_int zone_size, u_int fill)
{
	u_int subs = device->sub_count(fd);
	u_int sectors = device->size(fd, 0);
	u_int shift, i;
	pfs_cache_t *entry;
	pfs_super_block_t *super;
	int error;

	if (!pfsCheckZoneSize(zone_size))
		return -EINVAL;
	shift = Log2(zone_size, SECTOR_SIZE);
	entry = btmp(&error);
	if (!entry)
		return error;
	super = entry->u.data;
	memset(super, 0, pfs.block_size);
	super->magic = PFS_SUPER_MAGIC;
	super->version = PFS_FORMAT_VERSION;
	super->driver = PFS_VERSION;
	super->zone_size = zone_size;
	super->sub_count = subs;
	{
		/* The journal follows the superblock zone and the bitmap. */
		u_int zones = zcountzone(shift, sectors);
		u_int base = PFS_SUPER_SECTOR >> shift;

		zones += 1; /* Include the superblock zone. */
		super->log.number = base + zones;
	}
	super->log.count = LOG_SIZE / zone_size ? LOG_SIZE / zone_size : 1;
	super->root.number = super->log.number + super->log.count;
	super->root.count = 1;
	error = LogMake(device, fd, super->log.number << shift);
	if (error < 0)
		goto out;
	error = formatRoot(device, fd, super, shift);
	if (error < 0)
		goto out;
	for (i = 0; i < subs + 1; i++) {
		/*
		 * Zone 0 of a sub-partition. On the main partition, the zones up to the end of the root
		 * directory: the superblock zone, the journal and the two zones of the root (zinit adds the bitmap).
		 */
		int reserved = 1;

		if (!i) {
			int base = PFS_SUPER_SECTOR >> shift;
			int metadata = super->log.count + 3;

			reserved = base + metadata;
		}

		error = zinit(device, fd, i, reserved, shift, fill);
		if (error < 0)
			break;
	}
	if (!error) {
		error = device->transfer(fd, super, 0, PFS_SUPER_BACKUP_SECTOR, 1, ATA_DIR_WRITE);
		if (!error)
			error = device->transfer(fd, super, 0, PFS_SUPER_SECTOR, 1, ATA_DIR_WRITE);
	}
out:
	bput(entry);
	device->flush(fd);
	return error;
}

static int pfsUpdateSuperBlock(pfs_mount_t *mount, pfs_super_block_t *super, u_int subs)
{
	u_int shift = Log2(super->zone_size, SECTOR_SIZE);
	int error;
	u_int i;

	/* Sub-partitions added since the format get a bitmap of their own. */
	for (i = super->sub_count + 1; i < subs + 1; i++) {
		error = zinit(mount->device, mount->fd, i, 1, shift, 0);
		if (error < 0)
			return error;
	}
	super->sub_count = subs;
	error = mount->device->transfer(mount->fd, super, 0, PFS_SUPER_SECTOR, 1, ATA_DIR_WRITE);
	if (!error)
		error = mount->device->transfer(mount->fd, super, 0, PFS_SUPER_BACKUP_SECTOR, 1, ATA_DIR_WRITE);
	mount->device->flush(mount->fd);
	return error;
}

static int pfsMountSuperBlock(pfs_mount_t *mount)
{
	u_int subs = mount->device->sub_count(mount->fd);
	int error;
	pfs_cache_t *entry = btmp(&error);
	pfs_super_block_t *super;
	u_int i;

	if (!entry)
		return error;
	super = entry->u.data;
	error = mount->device->transfer(mount->fd, super, 0, PFS_SUPER_SECTOR, 1, ATA_DIR_READ);
	if (error)
		goto out;
	if (super->magic != PFS_SUPER_MAGIC || super->version > PFS_FORMAT_VERSION) {
		printf("pfs: error: invalid magic/version\n");
		bput(entry);
		return -EIO;
	}
	if (!pfsCheckZoneSize(super->zone_size))
		error = -EIO;
	if ((super->status & PFS_FSCK_STAT_WRITE_ERROR) && (mount->flags & SCE_MT_ERRCHECK))
		error = -EIO;
	if (super->sub_count > subs) {
		printf("pfs: error: filesystem larger than partition\n");
		error = -EIO;
	}
	if (!error && super->sub_count < subs)
		error = pfsUpdateSuperBlock(mount, super, subs);
	if (!error) {
		mount->zone_size = super->zone_size;
		mount->sector_shift = Log2(mount->zone_size, SECTOR_SIZE);
		mount->block_shift = Log2(mount->zone_size, pfs.block_size);
		mount->sub_count = super->sub_count;
		mount->root = super->root;
		mount->log = super->log;
		mount->current = super->root;
		mount->zones = 0;
		mount->uid = 0;
		mount->gid = 0;
		/* NOTE: bug: a journal recovery error does not abort the mount. */
		LogCheck(mount);
		for (i = 0; i < mount->sub_count + 1; i++) {
			mount->zones += mount->device->size(mount->fd, i) >> mount->sector_shift;
			mount->free_by_sub[i] = zcountfree(mount, i);
			mount->free_zones += mount->free_by_sub[i];
		}
	}
out:
	bput(entry);
	return error;
}

int SpAlloc(pfs_block_device_t *device, int fd, u_int unit, u_int flags)
{
	u_int i;
	int error;

	if (unit >= pfs.maxMount)
		return -EMFILE;
	if (pfsMountBuf[unit].flags & PFS_MOUNT_BUSY)
		return -EBUSY;
	for (i = 0; i < pfs.maxMount; i++)
		if ((pfsMountBuf[i].flags & PFS_MOUNT_BUSY) && pfsMountBuf[i].device == device
		    && pfsMountBuf[i].fd == fd)
			return -EBUSY;

	pfsMountBuf[unit].device = device;
	pfsMountBuf[unit].fd = fd;
	pfsMountBuf[unit].flags = flags;
	error = pfsMountSuperBlock(&pfsMountBuf[unit]);
	if (error < 0)
		return error;
	pfsMountBuf[unit].flags |= PFS_MOUNT_BUSY;
	return 0;
}

void SpFree(pfs_mount_t *mount)
{
	memset(mount, 0, sizeof(*mount));
}

pfs_mount_t *SpGet(u_int unit)
{
	if (unit >= pfs.maxMount)
		return NULL;
	if (pfsMountBuf[unit].flags & PFS_MOUNT_BUSY)
		return &pfsMountBuf[unit];
	return NULL;
}

int SpInit(u_int count)
{
	pfsMountBuf = Malloc(count * sizeof(pfs_mount_t));
	if (!pfsMountBuf)
		return -ENOMEM;
	memset(pfsMountBuf, 0, count * sizeof(pfs_mount_t));
	return 0;
}
