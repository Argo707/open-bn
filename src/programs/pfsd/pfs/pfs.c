/*
 * PFS file and directory operations for ioman.
 */

#include <stdio.h>
#include <string.h>
#include "sysclib.h"
#include "pfs.h"

char pfsLibInfo[16] = "PsIIpfs     ....";
ModuleInfo pfsModule = { "pfs", PFS_VERSION };
/* two sectors per block; one mount and two open files unless pfs_main is told otherwise */
pfs_config_t pfs = { BLOCK_SIZE, 1, BLOCK_SIZE * 8, 1, 2 };

#define CREATE_ONLY 0x10000 /* openFile mode bit: fail if the name exists */
#define TRANSFER_ERROR 0x10000 /* ORed into negative error codes, where bit 16 is already set: no effect */

/* one sector staged for transfers that are not whole, aligned sectors */
typedef struct {
	u_short dirty, sub;
	u_int sector;
	u_char data[SECTOR_SIZE];
} pfs_unaligned_io_t;

typedef struct {
	iop_file_t *handle;
	pfs_cache_t *inode;
	u_int attr_offset; /* the cursor of PIOCATTRREAD */
	union {
		u64 file;
		u_int directory;
	} offset;
	pfs_blockpos_t pos;
	pfs_unaligned_io_t buffer;
} pfs_file_slot_t;

static pfs_file_slot_t *pfsFileSlots;
static int pfsFioSema;

static int pfsFioCheckForLastError(pfs_mount_t *mount, int result)
{
	return mount->error ? mount->error : result;
}

/* On success the caller holds the file system semaphore. */
static int pfsFioCheckFileSlot(pfs_file_slot_t *file)
{
	WaitSema(pfsFioSema);
	if (!file->inode) {
		SignalSema(pfsFioSema);
		return -EBADF;
	}
	return 0;
}

static pfs_mount_t *pfsFioGetMountedUnit(u_int unit)
{
	pfs_mount_t *mount;

	WaitSema(pfsFioSema);
	mount = SpGet(unit);
	if (!mount)
		SignalSema(pfsFioSema);
	return mount;
}

int Permission(pfs_cache_t *entry, int requested)
{
	u_short mode = entry->u.inode->mode;

	if ((entry->pfsMount->flags & SCE_MT_RDONLY) && (requested & ACCESS_WRITE))
		return -EROFS;
	if ((mode & FIO_S_IFMT) == FIO_S_IFDIR || (mode & (FIO_S_IXUSR | FIO_S_IXGRP | FIO_S_IXOTH)))
		mode = ACCESS_ALL;
	else
		mode = ACCESS_READ | ACCESS_WRITE;
	if ((mode & requested & ACCESS_ALL) == requested)
		return 0;
	return -EACCES;
}

static inline int clearAttributes(pfs_cache_t *inode)
{
	int error;
	pfs_cache_t *data = bget(inode->pfsMount, inode->sub, inode->block + 1, PFS_CACHE_FLAG_NOLOAD, &error);

	if (data) {
		memset(data->u.data, 0, BLOCK_SIZE);
		data->u.aentry->length = BLOCK_SIZE;
		pfsCacheMarkDirty(data);
		bput(data);
	}
	return error;
}

static inline int createDirectory(pfs_cache_t *inode, pfs_cache_t *parent)
{
	int error;
	pfs_blockinfo_t *run = &inode->u.inode->data[FIRST_DATA_SEGMENT];
	pfs_cache_t *data =
	    bget(inode->pfsMount, run->sub, run->number << inode->pfsMount->block_shift, PFS_CACHE_FLAG_NOLOAD, &error);

	if (data) {
		DirDotEntry(data, &inode->u.inode->self, &parent->u.inode->self);
		pfsCacheMarkDirty(data);
		bput(data);
	}
	return error;
}

/* Opens a file in its slot. For symlink, file holds the target path. For mkdir it is NULL. */
static int openFile(pfs_mount_t *mount, pfs_file_slot_t *file, const char *path, int flags, int mode)
{
	char name[NAME_MAX + 1];
	int error = 0;
	pfs_cache_t *dir, *inode, *data;

	dir = DirGetLast(mount, NULL, path, name, &error);
	if (!dir)
		return error;
	inode = DirLookup(dir, name, &error);
	if (inode) {
		static const char access[8] = { 0, ACCESS_READ, ACCESS_WRITE, ACCESS_READ | ACCESS_WRITE };
		int rights = access[flags & O_RDWR];
		u_short requested;
		int depth;

		if (flags & O_TRUNC)
			rights |= ACCESS_WRITE;
		requested = (flags & O_DIROPEN) ? rights | ACCESS_READ : rights;
		depth = 0;
		if ((mode & CREATE_ONLY) || (flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL)) {
			error = -EEXIST;
			goto done;
		}
		while (INODE_TYPE(inode) == FIO_S_IFLNK) {
			if (depth++ >= MAX_LINKS) {
				error = -ELOOP;
				goto done;
			}
			dir = DirGetLast(mount, dir, LINK_PATH(inode), name, &error);
			/* NOTE: bug: when DirGetLast fails, the cleanup releases this inode twice. */
			bput(inode);
			if (!dir)
				goto done;
			inode = DirLookup(dir, name, &error);
			if (!inode)
				goto done;
		}
		if (!(flags & O_DIROPEN)) {
			if (INODE_TYPE(inode) == FIO_S_IFDIR)
				error = -EISDIR;
		} else if (INODE_TYPE(inode) != FIO_S_IFDIR) {
			error = -ENOTDIR;
		}
		if (error)
			goto done;
		error = Permission(inode, requested);
		if (error)
			goto done;
		if (flags & O_TRUNC) {
			error = clearAttributes(inode);
			if (error)
				goto done;
			inode->u.inode->size = 0;
			inode->u.inode->attr &= ~PFS_FIO_ATTR_CLOSED;
			pfsCacheMarkDirty(inode);
			SdZoneFreeUnused(inode);
		}
	} else if ((flags & O_CREAT) && error == -ENOENT) {
		error = Permission(dir, ACCESS_WRITE);
		if (error)
			goto done;
		inode = SdEmpty(dir, mode, mount->uid, mount->gid, &error);
		if (!inode)
			goto done;
		if ((mode & FIO_S_IFMT) == FIO_S_IFLNK) {
			/* NOTE: bug: a target longer than the remaining segment array overwrites inode metadata. */
			strcpy(LINK_PATH(inode), (const char *)file);
			file = NULL;
		}
		if ((mode & FIO_S_IFMT) == FIO_S_IFDIR)
			error = createDirectory(inode, dir);
		else
			error = clearAttributes(inode);
		if (error)
			goto done;
		data = DirAddEntry(dir, name, &inode->u.inode->self, mode, &error);
		if (data) {
			DirUpdate(dir, data);
			bput(data);
		}
	}
done:
	bput(dir);
	if (!error && file && inode) {
		file->inode = inode;
		if (flags & O_APPEND)
			file->offset.file = inode->u.inode->size;
		else
			file->offset.file = 0;
		error = fp2pos(file->inode, &file->pos, file->offset.file);
		if (!error) {
			if ((flags & O_WRONLY) && (inode->u.inode->attr & PFS_FIO_ATTR_CLOSED)) {
				inode->u.inode->attr &= ~PFS_FIO_ATTR_CLOSED;
				pfsCacheMarkDirty(inode);
				if (mount->flags & SCE_MT_ROBUST)
					bflushall(mount);
			}
			error = pfsFioCheckForLastError(mount, error);
			if (!error)
				return 0;
		}
		file->inode = NULL;
	}
	bput(inode);
	return pfsFioCheckForLastError(mount, error);
}

static void pfsFioCloseFileSlot(pfs_file_slot_t *file)
{
	pfs_mount_t *mount = file->inode->pfsMount;

	if (file->handle->mode & O_WRONLY) {
		if (file->buffer.dirty)
			mount->device->transfer(mount->fd, file->buffer.data, file->buffer.sub, file->buffer.sector, 1,
			    ATA_DIR_WRITE);
		SdModified(file->inode);
		file->inode->u.inode->attr |= PFS_FIO_ATTR_CLOSED;
		if (mount->flags & SCE_MT_ROBUST)
			bflushall(mount);
	}
	bput(file->pos.entry);
	bput(file->inode);
	memset(file, 0, sizeof(pfs_file_slot_t));
}

#define POS_SECTOR(run, pos, mount) \
	((((run)->number + (pos)->zone) << (mount)->sector_shift) + (pos)->offset / SECTOR_SIZE)

static int fileTransferRemainder(pfs_file_slot_t *file, u_char *ptr, u_int size, int mode)
{
	pfs_mount_t *mount = file->inode->pfsMount;
	pfs_blockpos_t *pos = &file->pos;
	pfs_unaligned_io_t *buffer = &file->buffer;
	pfs_blockinfo_t *run = pos2seg(pos);
	u_int sector = POS_SECTOR(run, pos, mount);
	u_int offset = pos->offset % SECTOR_SIZE;
	u_int length;
	int error;

	if (buffer->sector != sector || buffer->sub != run->sub) {
		if (file->buffer.dirty) {
			error = mount->device->transfer(mount->fd, file->buffer.data, buffer->sub, buffer->sector, 1,
			    ATA_DIR_WRITE);
			if (error)
				return error;
			file->buffer.dirty = 0;
		}
		/* NOTE: bug: a failed read leaves the old bytes tagged with the new sector. */
		buffer->sub = run->sub;
		buffer->sector = sector;
		if (offset || file->offset.file != file->inode->u.inode->size) {
			error = mount->device->transfer(mount->fd, buffer->data, buffer->sub, buffer->sector, 1,
			    ATA_DIR_READ);
			if (error)
				return error | TRANSFER_ERROR;
		}
	}
	{
		u_char *data = buffer->data;
		void *src, *dst;
		u_int count = size;

		length = SECTOR_SIZE - offset;
		if (mode == ATA_DIR_READ) {
			dst = ptr;
			src = data + offset;
		} else {
			dst = data + offset;
			src = ptr;
		}
		length = length > count ? count : length;
		memcpy(dst, src, length);
		size = length;
	}
	if (mode == ATA_DIR_WRITE) {
		if (mount->flags & SCE_MT_ROBUST) {
			error = mount->device->transfer(mount->fd, buffer->data, buffer->sub, buffer->sector, 1,
			    ATA_DIR_WRITE);
			if (error)
				return error;
		} else {
			buffer->dirty = 1;
		}
	}
	return size;
}

#define SEGMENT_LEFT(run, pos, mount) (((run)->count - (pos)->zone) * (mount)->zone_size - (pos)->offset)

/* NOTE: bug: the panic paths report the return value of printf as a byte count. */
static int fileTransfer(pfs_file_slot_t *file, u_char *ptr, u_int size, int mode)
{
	int result = 0;
	pfs_mount_t *mount = file->inode->pfsMount;
	pfs_blockpos_t *pos = &file->pos;
	u_int requested = size;
	pfs_blockinfo_t *run = pos2seg(pos);
	pfs_unaligned_io_t *buffer = &file->buffer;
	u64 left;

	if (mode == ATA_DIR_WRITE && pos->segment == file->inode->u.inode->segments - 1) {
		left = SEGMENT_LEFT(run, pos, mount);
		if (left < size)
			SdSegmentRealloc(file->inode, pos, ZONES_FOR(size - left, mount->zone_size));
	}
	while (size) {
		run = pos2seg(pos);
		left = SEGMENT_LEFT(run, pos, mount);
		if (!left) {
			if (pos->segment == file->inode->u.inode->segments - 1) {
				if (mode == ATA_DIR_READ)
					return printf("pfs: panic: this is a bug\n");
				result = SdSegmentAlloc(file->inode, pos, ZONES_FOR(size, mount->zone_size));
				if (result < 0)
					break;
			} else {
				result = PosAdvanceSegment(file->inode, pos);
				if (result)
					return result;
			}
			run = pos2seg(pos);
			left = SEGMENT_LEFT(run, pos, mount);
		}
		if (!left)
			return printf("pfs: panic: there is no zone.\n");
		if (buffer->dirty
		    && (buffer->sector != POS_SECTOR(run, pos, mount) || buffer->sub != run->sub
		        || size >= SECTOR_SIZE)) {
			result = mount->device->transfer(mount->fd, buffer->data, buffer->sub, buffer->sector, 1,
			    ATA_DIR_WRITE);
			if (result)
				return result;
			buffer->dirty = 0;
		}
		/* Only whole sectors to or from a word-aligned buffer bypass the sector buffer. */
		if (pos->offset % SECTOR_SIZE || size < SECTOR_SIZE || ((u_int)ptr & 3)) {
			result = fileTransferRemainder(file, ptr, size, mode);
			if (result < 0)
				break;
		} else {
			u_int count, sector;
			int available = left / SECTOR_SIZE;

			count = (size / SECTOR_SIZE) < available ? (size / SECTOR_SIZE) : available;
			sector = POS_SECTOR(run, pos, mount);
			result = mount->device->transfer(mount->fd, ptr, run->sub, sector, count, mode);
			if (result < 0) {
				result |= TRANSFER_ERROR;
				break;
			}
			result = count * SECTOR_SIZE;
		}
		size -= result;
		file->offset.file += result;
		ptr += result;
		if (file->offset.file > file->inode->u.inode->size) {
			file->inode->u.inode->size = file->offset.file;
			pfsCacheMarkDirty(file->inode);
		}
		pos->zone += PosAdvanceLessThanZone(pos, result);
	}
	return result < 0 ? result : requested;
}

/* Keeps the file position and the segment cursor in step. */
static long long seekFile(pfs_file_slot_t *file, long long offset, int whence, int flags)
{
	u64 base, target;
	int error;

	if (flags & O_DIROPEN)
		return -EISDIR;
	switch (whence) {
	case SEEK_SET:
		base = 0;
		break;
	case SEEK_CUR:
		base = file->offset.file;
		break;
	case SEEK_END:
		base = file->inode->u.inode->size;
		break;
	default:
		return -EINVAL;
	}
	target = base + offset;
	if ((offset < 0 && target > base) || (offset > 0 && target < base) || target > file->inode->u.inode->size)
		return -EINVAL;
	bput(file->pos.entry);
	error = fp2pos(file->inode, &file->pos, target);
	if (!error) {
		file->offset.file = target;
	} else {
		file->offset.file = 0;
		fp2pos(file->inode, &file->pos, 0);
	}
	return error ? (long long)error : target;
}

static void fioStatFiller(pfs_cache_t *entry, struct stat *stat)
{
	stat->st_mode = entry->u.inode->mode;
	stat->st_attr = entry->u.inode->attr;
	stat->st_size = entry->u.inode->size;
	stat->st_hisize = entry->u.inode->size >> 32;
	memcpy(stat->st_ctime, &entry->u.inode->ctime, sizeof(pfs_datetime_t));
	memcpy(stat->st_atime, &entry->u.inode->atime, sizeof(pfs_datetime_t));
	memcpy(stat->st_mtime, &entry->u.inode->mtime, sizeof(pfs_datetime_t));
	stat->st_private[0] = entry->u.inode->uid;
	stat->st_private[1] = entry->u.inode->gid;
	stat->st_private[2] = entry->u.inode->allocated_zones;
	stat->st_private[3] = entry->u.inode->segments;
	stat->st_private[4] = 0;
	stat->st_private[5] = 0;
}

static int pfsInodeRemove(pfs_cache_t *dir, pfs_cache_t *inode, const char *name)
{
	int error = 0;
	pfs_cache_t *data = DirDelEntry(dir, name);

	if (data) {
		DirUpdate(dir, data);
		bput(data);
	} else {
		error = -ENOENT;
	}
	bput(dir);
	if (!error) {
		inode->state.fields.flags &= ~PFS_CACHE_FLAG_DIRTY;
		SdZoneFree(inode);
		if (dir->pfsMount->flags & SCE_MT_ROBUST)
			bflushall(dir->pfsMount);
	}
	bput(inode);
	return error;
}

#define SAME_BLOCK(a, b) ((a).number == (b).number && (a).sub == (b).sub)

/* A directory must be empty and cannot be the root or current directory. */
static int removePath(pfs_mount_t *mount, const char *path, int directory)
{
	char name[NAME_MAX + 1];
	int error = 0;
	pfs_cache_t *dir = DirGetLast(mount, NULL, path, name, &error);
	pfs_cache_t *inode;

	if (!dir)
		return error;
	inode = DirLookup(dir, name, &error);
	if (inode) {
		if (directory) {
			if (INODE_TYPE(inode) != FIO_S_IFDIR)
				error = -ENOTDIR;
			else if (!DirIsEmpty(inode))
				error = -ENOTEMPTY;
			else if (SAME_BLOCK(inode->u.inode->self, mount->root)
			    || SAME_BLOCK(inode->u.inode->self, mount->current))
				error = -EBUSY;
		} else if (INODE_TYPE(inode) == FIO_S_IFDIR) {
			error = -EISDIR;
		}
		if (!error) {
			if (inode->u.inode->uid)
				error = Permission(inode, ACCESS_WRITE);
			if (inode->state.fields.nused > 1)
				error = -EBUSY;
			if (!error)
				return pfsInodeRemove(dir, inode, name);
		}
		bput(inode);
	}
	bput(dir);
	return pfsFioCheckForLastError(mount, error);
}

/* Writes the staged sector of every open file. */
static void flushFileBuffers(void)
{
	u_int i;

	for (i = 0; i < pfs.maxOpen; i++) {
		if (pfsFileSlots[i].buffer.dirty) {
			pfs_file_slot_t *file = &pfsFileSlots[i];
			pfs_unaligned_io_t *buffer = &file->buffer;
			pfs_mount_t *mount = file->inode->pfsMount;

			mount->device->transfer(mount->fd, file->buffer.data, buffer->sub, buffer->sector, 1,
			    ATA_DIR_WRITE);
			/* NOTE: bug: a failed write also clears the dirty flag. */
			pfsFileSlots[i].buffer.dirty = 0;
		}
	}
}

static void pfsFioDevctlCloseAll(void)
{
	u_int i;

	for (i = 0; i < pfs.maxOpen; i++)
		if (pfsFileSlots[i].handle)
			pfsFioCloseFileSlot(&pfsFileSlots[i]);
	for (i = 0; i < pfs.maxMount; i++) {
		pfs_mount_t *mount = SpGet(i);

		if (mount)
			bflushall(mount);
	}
}

static int pfsFioInit(iop_device_t *dev)
{
	struct SemaParam param;

	param.attr = SA_THPRI;
	param.initCount = 1;
	param.maxCount = 1;
	param.option = 0;
	pfsFioSema = CreateSema(&param);
	return 0;
}

static int pfsFioDeinit(iop_device_t *dev)
{
	pfsFioDevctlCloseAll();
	DeleteSema(pfsFioSema);
	return 0;
}

typedef struct {
	u_int zone_size, option, fill;
} pfs_format_args_t;

#define FORMAT_OPTION_FILL (('-' << 8) | 'f') /* "-f": fill is the initial pattern of the zone bitmap */

static int pfsFioFormat(iop_file_t *f, const char *name, const char *path, void *arg, int length)
{
	pfs_format_args_t *params = arg;
	u_int fill = 0;
	pfs_block_device_t *device;
	int fd, result;

	if (length == sizeof(pfs_format_args_t) && params->option == FORMAT_OPTION_FILL)
		fill = params->fill;
	device = DevLookup(path);
	if (!device)
		return -ENXIO;
	WaitSema(pfsFioSema);
	fd = scepfsOpen(path, O_RDWR);
	if (fd < 0) {
		result = fd;
	} else {
		result = SpWrite(device, fd, params->zone_size, fill);
		scepfsClose(fd);
	}
	SignalSema(pfsFioSema);
	return result;
}

static inline int checkAncestor(pfs_cache_t *dir, pfs_cache_t *inode)
{
	int error = 0;
	pfs_cache_t *current = bdup(dir);

	do {
		pfs_cache_t *parent;

		if (current == inode) {
			error = -EINVAL;
			break;
		}
		parent = DirLookup(current, "..", &error);
		bput(current);
		if (parent == current)
			break;
		current = parent;
	} while (current);
	bput(current);
	return error;
}

static inline int renamePath(pfs_mount_t *mount, const char *old_path, const char *new_path)
{
	char old_name[NAME_MAX + 1], new_name[NAME_MAX + 1];
	int error = 0;
	pfs_cache_t *inode = NULL, *new_dir = NULL, *target = NULL;
	pfs_cache_t *removed = NULL, *added = NULL, *parent = NULL, *replaced = NULL;
	pfs_cache_t *old_dir = DirGetLast(mount, NULL, old_path, old_name, &error);
	int directory, same;

	if (!old_dir)
		return error;
	if (old_dir->state.fields.nused != 1) {
		error = -EBUSY;
		goto done;
	}
	inode = DirLookup(old_dir, old_name, &error);
	if (!inode)
		goto done;
	new_dir = DirGetLast(mount, NULL, new_path, new_name, &error);
	if (!new_dir)
		goto done;
	directory = INODE_TYPE(inode) == FIO_S_IFDIR;
	same = old_dir == new_dir;
	if (new_dir->state.fields.nused != 1 && !(same && new_dir->state.fields.nused == 2)) {
		error = -EBUSY;
		goto done;
	}
	target = DirLookup(new_dir, new_name, &error);
	if (target) {
		if (directory && INODE_TYPE(target) != FIO_S_IFDIR)
			error = -ENOTDIR;
		else if (directory && !DirIsEmpty(target))
			error = -ENOTEMPTY;
		else if (!directory && INODE_TYPE(target) == FIO_S_IFDIR)
			error = -EISDIR;
		else if (target->state.fields.nused > 1)
			error = -EBUSY;
		else if (inode == target)
			goto done;
	} else if (error == -ENOENT) {
		error = 0;
	}
	if (error)
		goto done;
	if (directory && !same)
		error = checkAncestor(new_dir, inode);
	if (error)
		goto discard;
	if (!strcmp(old_name, ".") || !strcmp(old_name, "..") || !strcmp(new_name, ".") || !strcmp(new_name, "..")) {
		error = -EINVAL;
	} else {
		error = Permission(old_dir, ACCESS_WRITE | ACCESS_EXEC);
		if (!error)
			error = Permission(new_dir, ACCESS_WRITE | ACCESS_EXEC);
	}
	if (error)
		goto discard;
	if (target) {
		replaced = DirDelEntry(new_dir, new_name);
		if (!replaced)
			error = -ENOENT;
	}
	if (error)
		goto discard;
	removed = DirDelEntry(old_dir, old_name);
	if (!removed) {
		error = -ENOENT;
	} else {
		added = DirAddEntry(new_dir, new_name, &inode->u.inode->self, inode->u.inode->mode, &error);
		if (added && directory && !same)
			parent = DirChangeDotDot(inode, &new_dir->u.inode->self, &error);
	}
	if (!error) {
		if (same) {
			if (removed != added)
				pfsCacheMarkDirty(removed);
		} else {
			DirUpdate(old_dir, removed);
		}
		DirUpdate(new_dir, added);
		if (parent) {
			DirUpdate(inode, parent);
			bput(parent);
		}
		if (target) {
			target->state.fields.flags &= ~PFS_CACHE_FLAG_DIRTY;
			SdZoneFree(target);
		}
		if (mount->flags & SCE_MT_ROBUST)
			bflushall(mount);
		goto release;
	}
discard:
	/* Discard the modified cache blocks so that they are read again from the disk. */
	if (replaced)
		replaced->pfsMount = NULL;
	if (removed)
		removed->pfsMount = NULL;
	if (added)
		added->pfsMount = NULL;
	if (target)
		target->pfsMount = NULL;
	old_dir->pfsMount = NULL;
	new_dir->pfsMount = NULL;
release:
	if (removed)
		bput(removed);
	if (added)
		bput(added);
	if (replaced)
		bput(replaced);
done:
	if (target)
		bput(target);
	bput(inode);
	bput(old_dir);
	bput(new_dir);
	return error;
}

static inline pfs_file_slot_t *getFreeFileSlot(void)
{
	u_int i;

	for (i = 0; i < pfs.maxOpen; i++)
		if (!pfsFileSlots[i].handle)
			return &pfsFileSlots[i];
	printf("pfs: error: there is no free file slot\n");
	return NULL;
}

static int pfsFioOpen(iop_file_t *f, const char *path, int flags, int mode)
{
	int result = 0;
	pfs_mount_t *mount;
	pfs_file_slot_t *file;

	if (!path)
		return -ENOENT;
	mount = pfsFioGetMountedUnit(f->unit);
	if (!mount)
		return -ENODEV;
	file = getFreeFileSlot();
	if (!file) {
		result = -EMFILE;
	} else {
		result = openFile(mount, file, path, f->mode, (mode & MODE_PERMS) | FIO_S_IFREG);
		if (!result) {
			file->handle = f;
			f->privdata = file;
		}
	}
	SignalSema(pfsFioSema);
	return result;
}

static int pfsFioClose(iop_file_t *f)
{
	pfs_file_slot_t *file = f->privdata;
	int result = pfsFioCheckFileSlot(file);

	if (!result) {
		pfsFioCloseFileSlot(file);
		SignalSema(pfsFioSema);
	}
	return result;
}

static int pfsFioRead(iop_file_t *f, void *ptr, int size)
{
	pfs_file_slot_t *file = f->privdata;
	u_int count = size;
	int result = pfsFioCheckFileSlot(file);

	if (!result) {
		u64 end = file->inode->u.inode->size;

		if (file->offset.file + count > end)
			count = end - file->offset.file;
		if (!count)
			result = 0;     /* redundant as written */
		else
			result = fileTransfer(file, ptr, count, ATA_DIR_READ);
		result = pfsFioCheckForLastError(file->inode->pfsMount, result);
		SignalSema(pfsFioSema);
	}
	return result;
}

static int pfsFioWrite(iop_file_t *f, void *ptr, int size)
{
	pfs_file_slot_t *file = f->privdata;
	u_int count = size;
	int result = pfsFioCheckFileSlot(file);

	if (!result) {
		pfs_mount_t *mount = file->inode->pfsMount;

		if (file->offset.file + count < file->offset.file)
			result = -EINVAL;
		else
			result = fileTransfer(file, ptr, count, ATA_DIR_WRITE);
		if (mount->flags & SCE_MT_ROBUST)
			bflushall(mount);
		result = pfsFioCheckForLastError(mount, result);
		SignalSema(pfsFioSema);
	}
	return result;
}

static int pfsFioLseek(iop_file_t *f, int offset, int whence)
{
	pfs_file_slot_t *file = f->privdata;
	int result = pfsFioCheckFileSlot(file);

	if (!result) {
		long long pos = seekFile(file, offset, whence, f->mode);

		result = pos;
		if (result != pos)
			result = -EFBIG;
		SignalSema(pfsFioSema);
	}
	return result;
}

static long long pfsFioLseek64(iop_file_t *f, long long offset, int whence)
{
	pfs_file_slot_t *file = f->privdata;
	long long result = pfsFioCheckFileSlot(file);

	if (!result) {
		result = seekFile(file, offset, whence, f->mode);
		SignalSema(pfsFioSema);
	}
	return result;
}

/* Diagnostic command to write an inode with an invalid checksum. */
static int ioctl2InvalidateInode(pfs_cache_t *inode)
{
	inode->u.inode->checksum++;
	return inode->pfsMount->device->transfer(inode->pfsMount->fd, inode->u.data, inode->sub,
	    inode->block << pfs.sector_shift, 1 << pfs.sector_shift, ATA_DIR_WRITE);
}

static int pfsFioIoctl2(iop_file_t *f, int cmd, void *arg, u_int arglen, void *buf, u_int buflen)
{
	pfs_file_slot_t *file = f->privdata;
	pfs_mount_t *mount;
	int result;

	if ((f->mode & O_DIROPEN) && cmd != PIOCATTRREAD)
		return -EISDIR;
	if (!(f->mode & O_WRONLY) && cmd != PIOCATTRLOOKUP && cmd != PIOCATTRREAD && cmd != PIOCINVINODE)
		return -EACCES;
	result = pfsFioCheckFileSlot(file);
	if (result < 0)
		return result;
	mount = file->inode->pfsMount;
	switch (cmd) {
	case PIOCALLOC:
		result = SdZoneAlloc(file->inode, *(u_int *)arg, EXPAND_PREALLOCATE);
		break;
	case PIOCFREE:
		SdZoneFreeUnused(file->inode);
		break;
	case PIOCATTRADD:
	case PIOCATTRDEL:
	case PIOCATTRLOOKUP:
	case PIOCATTRREAD:
		result = AttrFunc(file->inode, cmd, arg, buf, &file->attr_offset);
		break;
	case PIOCINVINODE:
		result = ioctl2InvalidateInode(file->inode);
		break;
	default:
		result = -EINVAL;
	}
	if (mount->flags & SCE_MT_ROBUST)
		bflushall(mount);
	result = pfsFioCheckForLastError(mount, result);
	SignalSema(pfsFioSema);
	return result;
}

static int pfsFioDread(iop_file_t *f, void *buf)
{
	pfs_file_slot_t *file = f->privdata;
	struct dirent *dirent = buf;
	pfs_blockinfo_t run;
	int error;
	int result = pfsFioCheckFileSlot(file);
	pfs_mount_t *mount;

	if (result < 0)
		return result;
	mount = file->inode->pfsMount;
	if (INODE_TYPE(file->inode) != FIO_S_IFDIR) {
		result = -ENOTDIR;
	} else {
		/* Directory iteration advances only the low word of the file offset. */
		result = DirRead(file->inode, &file->pos, &file->offset.directory, dirent->d_name, &run);
		if (result > 0) {
			pfs_cache_t *inode = SdGetFile(mount, run.sub, run.number, &error);

			if (inode) {
				fioStatFiller(inode, &dirent->d_stat);
				bput(inode);
			}
			if (error)
				result = error;
		}
	}
	result = pfsFioCheckForLastError(mount, result);
	SignalSema(pfsFioSema);
	return result;
}

static int pfsFioRemove(iop_file_t *f, const char *path)
{
	pfs_mount_t *mount = pfsFioGetMountedUnit(f->unit);
	int result;

	if (!mount)
		return -ENODEV;
	result = removePath(mount, path, 0);
	SignalSema(pfsFioSema);
	return result;
}

static int pfsFioRmdir(iop_file_t *f, const char *path)
{
	pfs_mount_t *mount;
	int result;

	/* NOTE: bug: tests the terminator instead of the last character. */
	if (path[strlen(path)] == '.')
		return -EINVAL;
	mount = pfsFioGetMountedUnit(f->unit);
	if (!mount)
		return -ENODEV;
	result = removePath(mount, path, 1);
	SignalSema(pfsFioSema);
	return result;
}

static int pfsFioMkdir(iop_file_t *f, const char *path, int mode)
{
	pfs_mount_t *mount;
	int result;

	mode = (mode & MODE_PERMS) | FIO_S_IFDIR | CREATE_ONLY;
	mount = pfsFioGetMountedUnit(f->unit);
	if (!mount)
		return -ENODEV;
	result = openFile(mount, NULL, path, O_CREAT | O_WRONLY, mode);
	SignalSema(pfsFioSema);
	return result;
}

static int pfsFioGetstat(iop_file_t *f, const char *path, void *stat)
{
	int error = 0;
	pfs_mount_t *mount = pfsFioGetMountedUnit(f->unit);
	pfs_cache_t *inode;

	if (!mount)
		return -ENODEV;
	inode = name2desc(mount, NULL, path, &error);
	if (inode) {
		fioStatFiller(inode, stat);
		bput(inode);
	}
	SignalSema(pfsFioSema);
	return pfsFioCheckForLastError(mount, error);
}

static int pfsFioChstat(iop_file_t *f, const char *path, void *buf, u_int mask)
{
	struct stat *stat = buf;
	u_int changes = mask;
	int error = 0;
	pfs_mount_t *mount = pfsFioGetMountedUnit(f->unit);
	pfs_cache_t *inode;

	if (!mount)
		return -ENODEV;
	inode = name2desc(mount, NULL, path, &error);
	if (inode) {
		error = Permission(inode, ACCESS_WRITE);
		if (!error) {
			pfsCacheMarkDirty(inode);
			if ((changes & FIO_CST_MODE) && INODE_TYPE(inode) != FIO_S_IFLNK)
				inode->u.inode->mode = (stat->st_mode & MODE_PERMS) | INODE_TYPE(inode);
			if (changes & FIO_CST_ATTR)
				inode->u.inode->attr =
				    (inode->u.inode->attr & ATTR_PROTECTED) | (stat->st_attr & ~ATTR_PROTECTED);
			if (changes & FIO_CST_SIZE)
				error = -EACCES;
			if (changes & FIO_CST_CT)
				memcpy(&inode->u.inode->ctime, stat->st_ctime, sizeof(pfs_datetime_t));
			if (changes & FIO_CST_AT)
				memcpy(&inode->u.inode->atime, stat->st_atime, sizeof(pfs_datetime_t));
			if (changes & FIO_CST_MT)
				memcpy(&inode->u.inode->mtime, stat->st_mtime, sizeof(pfs_datetime_t));
			if (changes & FIO_CST_PRVT) {
				inode->u.inode->uid = stat->st_private[0];
				inode->u.inode->gid = stat->st_private[1];
			}
			if (mount->flags & SCE_MT_ROBUST)
				bflushall(mount);
		}
		bput(inode);
	}
	SignalSema(pfsFioSema);
	return pfsFioCheckForLastError(mount, error);
}

static int pfsFioRename(iop_file_t *f, const char *old_path, const char *new_path)
{
	pfs_mount_t *mount = pfsFioGetMountedUnit(f->unit);
	int result;

	if (!mount)
		return -ENODEV;
	result = renamePath(mount, old_path, new_path);
	SignalSema(pfsFioSema);
	return pfsFioCheckForLastError(mount, result);
}

static int pfsFioChdir(iop_file_t *f, const char *path)
{
	int error = 0;
	pfs_mount_t *mount = pfsFioGetMountedUnit(f->unit);
	pfs_cache_t *inode;

	if (!mount)
		return -ENODEV;
	inode = name2desc(mount, NULL, path, &error);
	if (inode) {
		if (INODE_TYPE(inode) != FIO_S_IFDIR) {
			error = -ENOTDIR;
		} else {
			error = Permission(inode, ACCESS_EXEC);
			if (!error)
				mount->current = inode->u.inode->self;
		}
		bput(inode);
	}
	SignalSema(pfsFioSema);
	return pfsFioCheckForLastError(mount, error);
}

static int pfsFioSync(iop_file_t *f, const char *dev, int flag)
{
	pfs_mount_t *mount = pfsFioGetMountedUnit(f->unit);

	if (!mount)
		return -ENODEV;
	flushFileBuffers();
	bflushall(mount);
	SignalSema(pfsFioSema);
	return pfsFioCheckForLastError(mount, 0);
}

static int pfsFioMount(iop_file_t *f, const char *name, const char *path, int flags, void *arg, int arglen)
{
	pfs_block_device_t *device = DevLookup(path);
	int fd, result;

	if (!device)
		return -ENXIO;
	WaitSema(pfsFioSema);
	fd = scepfsOpen(path, flags & SCE_MT_RDONLY ? O_RDONLY : O_RDWR);
	if (fd < 0) {
		result = fd;
	} else {
		result = SpAlloc(device, fd, f->unit, flags);
		if (result < 0)
			scepfsClose(fd);
	}
	SignalSema(pfsFioSema);
	return result;
}

static inline int mountBusy(pfs_mount_t *mount)
{
	u_int i;

	for (i = 0; i < pfs.maxOpen; i++)
		if (pfsFileSlots[i].inode && pfsFileSlots[i].inode->pfsMount == mount)
			return 1;
	return 0;
}

static int pfsFioUmount(iop_file_t *f, const char *name)
{
	int result = 0;
	pfs_mount_t *mount = pfsFioGetMountedUnit(f->unit);

	if (!mount)
		return -ENODEV;
	if (mountBusy(mount)) {
		result = -EBUSY;
	} else {
		binvalidateall(mount);
		scepfsClose(mount->fd);
		SpFree(mount);
	}
	SignalSema(pfsFioSema);
	return result;
}

static int devctlFsckStat(pfs_mount_t *mount, int operation)
{
	int error;
	pfs_cache_t *entry = btmp(&error);

	if (entry) {
		error = SpFlagOperation(mount, entry->u.data, PFS_FSCK_STAT_ERRORS_FIXED, operation);
		bput(entry);
	}
	return error;
}

static int pfsFioDevctl(iop_file_t *f, const char *name, int cmd, void *arg, u_int arglen, void *buf, u_int buflen)
{
	int result = 0;
	pfs_mount_t *mount = pfsFioGetMountedUnit(f->unit);

	if (!mount)
		return -ENODEV;
	switch (cmd) {
	case PDIOC_ZONESZ:
		result = mount->zone_size;
		break;
	case PDIOC_ZONEFREE:
		result = mount->free_zones;
		break;
	case PDIOC_CLOSEALL:
		pfsFioDevctlCloseAll();
		break;
	case PDIOC_GETFSCKSTAT:
		result = devctlFsckStat(mount, PFS_MODE_CHECK_FLAG);
		break;
	case PDIOC_CLRFSCKSTAT:
		result = devctlFsckStat(mount, PFS_MODE_REMOVE_FLAG);
		break;
	case PDIOC_SETUID:
		mount->uid = *(u_short *)arg;
		break;
	case PDIOC_SETGID:
		mount->gid = *(u_short *)arg;
		break;
	case PDIOC_SHOWBITMAP:
		zshow(mount);
		break;
	default:
		result = -EINVAL;
	}
	SignalSema(pfsFioSema);
	return result;
}

static int pfsFioSymlink(iop_file_t *f, const char *target, const char *path)
{
	int mode = CREATE_ONLY | FIO_S_IFLNK | 0777;
	pfs_mount_t *mount;
	int result;

	if (!target || !path)
		return -ENOENT;
	mount = pfsFioGetMountedUnit(f->unit);
	if (!mount)
		return -ENODEV;
	result = openFile(mount, (pfs_file_slot_t *)target, path, O_CREAT | O_WRONLY, mode);
	SignalSema(pfsFioSema);
	return result;
}

static int pfsFioReadlink(iop_file_t *f, const char *path, char *buf, u_int buflen)
{
	int result = 0;
	pfs_mount_t *mount;
	pfs_cache_t *inode;

	if ((int)buflen < 0)
		return -EINVAL;
	mount = pfsFioGetMountedUnit(f->unit);
	if (!mount)
		return -ENODEV;
	inode = name2desc(mount, NULL, path, &result);
	if (inode) {
		if (INODE_TYPE(inode) != FIO_S_IFLNK) {
			result = -EINVAL;
		} else {
			result = strlen(LINK_PATH(inode));
			if ((int)buflen < result)
				result = buflen;
			memcpy(buf, LINK_PATH(inode), result);
		}
		bput(inode);
	}
	SignalSema(pfsFioSema);
	return pfsFioCheckForLastError(mount, result);
}

static int pfsFioIoctl(iop_file_t *f, int cmd, void *arg)
{
	return -1;
}

static iop_device_ops_t pfsOps = {
	pfsFioInit,
	pfsFioDeinit,
	pfsFioFormat,
	pfsFioOpen,
	pfsFioClose,
	pfsFioRead,
	pfsFioWrite,
	pfsFioLseek,
	pfsFioIoctl,
	pfsFioRemove,
	pfsFioMkdir,
	pfsFioRmdir,
	(void *)pfsFioOpen,    /* dopen */
	pfsFioClose,           /* dclose */
	pfsFioDread,
	pfsFioGetstat,
	pfsFioChstat,
	pfsFioRename,
	pfsFioChdir,
	pfsFioSync,
	pfsFioMount,
	pfsFioUmount,
	pfsFioLseek64,
	pfsFioDevctl,
	pfsFioSymlink,
	pfsFioReadlink,
	pfsFioIoctl2,
};

static iop_device_t pfsFioDev = { "pfs", IOP_DT_FS | IOP_DT_FSEXT, 1, "PFS", &pfsOps };
static char *pfsFilename;

static int printPfsArgError(void)
{
	printf("pfs: error: Usage: %s [-m <maxmount>] [-o <maxopen>] [-n <maxbuf>]\n", pfsFilename);
	return NO_RESIDENT_END;
}

void pfsStartupHook(void)
{}

static inline int allocateFileSlots(void)
{
	u_int size = pfs.maxOpen * sizeof(pfs_file_slot_t);

	pfsFileSlots = Malloc(size);
	if (!pfsFileSlots)
		return -ENOMEM;
	memset(pfsFileSlots, 0, size);
	return 0;
}

#define MIN_BUFFERS 8 /* the default and smallest cache; the warning asks for two more per open file */
#define MAX_SLOTS 32  /* the most mounts and the most open files */

int pfs_main(int argc, char **argv)
{
	u_int cacheBuffers;
	char *slash;

	cacheBuffers = MIN_BUFFERS;
	pfsFilename = (slash = strrchr(*argv, '/')) != NULL ? slash + 1 : *argv;
	/* NOTE: bug: -o and -n consume a value without checking or decrementing argc. */
	for (argc--, argv++; argc > 0 && **argv == '-'; argc--, argv++) {
		u_int value;

		if (!strcmp("-m", *argv)) {
			argc--;
			argv++;
			if (argc <= 0)
				return printPfsArgError();
			value = strtol(*argv, NULL, 10);
			pfs.maxMount = (value < 1 || value > MAX_SLOTS) ? pfs.maxMount : value;
		} else if (!strcmp("-o", *argv)) {
			value = strtol(*++argv, NULL, 10);
			pfs.maxOpen = (value < 1 || value > MAX_SLOTS) ? pfs.maxOpen : value;
		} else if (!strcmp("-n", *argv)) {
			value = strtol(*++argv, NULL, 10);
			if (value > cacheBuffers)
				cacheBuffers = value;
			if (cacheBuffers > MAX_BUFFERS) {
				printf("pfs: error: number of buffers larger than 127.\n");
				return -EINVAL;
			}
		} else {
			return printPfsArgError();
		}
	}
	if (cacheBuffers < 2 * pfs.maxOpen + MIN_BUFFERS)
		printf("pfs: warning: you may need %d buffers, but I have only %d.\n", 2 * pfs.maxOpen + MIN_BUFFERS,
		    cacheBuffers);
	if (sizeof(pfs_inode_t) != BLOCK_SIZE)
		printf("pfs: error: invalied desc size, %d\n", sizeof(pfs_inode_t));
	if (SpInit(pfs.maxMount) < 0)
		return NO_RESIDENT_END;
	if (allocateFileSlots() < 0)
		return NO_RESIDENT_END;
	if (binit(cacheBuffers, pfs.block_size) < 0)
		return NO_RESIDENT_END;
	DelDrv("pfs");
	if (AddDrv(&pfsFioDev))
		return NO_RESIDENT_END;
	return RESIDENT_END;
}
