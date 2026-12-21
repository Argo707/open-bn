/*
 * Directory records share a sector. The last record owns any unused space.
 */

#include <stdio.h>
#include <string.h>
#include "pfs.h"

typedef struct {
	u_int number;    /* the first zone of the inode, 0 in an unused record */
	u_char sub, len; /* the partition of the inode, the length of the name */
	u_short alloc;   /* file type in the upper four bits, record size in the lower twelve */
	char name[0];    /* not terminated */
} pfs_dentry_t;

/* what pfsGetDentry looks for */
#define DIR_FIND_NAME 0
#define DIR_FIND_SPACE 1
#define DIR_FIND_CHILD 2 /* any entry other than "." and ".." */
#define DIR_LENGTH_MASK 0x0fff
#define DIR_LENGTH(e) ((e)->alloc & DIR_LENGTH_MASK)
#define DIR_USED(n) RECORD_SIZE(sizeof(pfs_dentry_t) + (n))
/* the word after the zone number of a directory record, without the partition */
#define DIR_HEADER(len, size) (((FIO_S_IFDIR | (size)) << 16) | ((len) << 8))

static int pfsSymlinkDepth = 0;

static inline int isChildEntry(pfs_dentry_t *entry)
{
	if (entry->len && strcmp(entry->name, ".") && strcmp(entry->name, ".."))
		return 1;
	return 0;
}

static inline int sameName(pfs_dentry_t *entry, const char *name, u_int len)
{
	if (len != entry->len)
		return 0;
	return !memcmp(name, entry->name, entry->len);
}

static pfs_cache_t *pfsGetDentry(pfs_cache_t *dir, const char *name, pfs_dentry_t **out, u_int *offset, int operation)
{
	pfs_blockpos_t pos;
	int result;
	pfs_cache_t *data;
	pfs_dentry_t *entry;
	u_char *end;
	u_int len = 0, needed = 0;

	if (name) {
		len = strlen(name);
		needed = DIR_USED(len);
	}
	*offset = 0;
	pos.entry = bdup(dir);
	pos.segment = FIRST_DATA_SEGMENT;
	pos.zone = 0;
	pos.offset = 0;
	data = pos2blk(&pos, &result);
	if (!data) {
		bput(pos.entry);
		return NULL;
	}
	entry = data->u.data;
	end = (u_char *)entry;
	while (*offset < dir->u.inode->size) {
		if (end >= data->u.bytes + pfs.block_size) {
			if (PosAdvance(&pos, pfs.block_size, dir->u.inode->segments))
				break;
			bput(data);
			data = pos2blk(&pos, &result);
			if (!data)
				break;
			entry = data->u.data;
		}
		end = (u_char *)entry + SECTOR_SIZE;
		while ((u_char *)entry < end) {
			u_int length = DIR_LENGTH(entry);
			u_int used;

			if (length & RECORD_ALIGN_MASK) {
				printf("pfs: error: dentry allocated length/4 != 0\n");
				goto done;
			}
			used = DIR_USED(entry->len);
			if (length < used) {
				printf("pfs: error: dentry is too small\n");
				goto done;
			}
			if ((u_char *)entry + length > end) {
				printf("pfs: error: dentry across sectors\n");
				goto done;
			}
			switch (operation) {
			case DIR_FIND_NAME:
				result = sameName(entry, name, len);
				break;
			case DIR_FIND_SPACE:
				result = (!entry->number && length >= needed) || length - used >= needed;
				break;
			case DIR_FIND_CHILD:
				result = isChildEntry(entry);
				break;
			default:
				goto done;
			}
			if (result) {
				*out = entry;
				bput(pos.entry);
				return data;
			}
			entry = (pfs_dentry_t *)((u_char *)entry + length);
			*offset += length;
		}
	}
done:
	bput(data);
	bput(pos.entry);
	return NULL;
}

/* Fills the first block of a new directory with "." and ".."; the ".." record spans the rest of the first sector. */
void DirDotEntry(pfs_cache_t *entry, pfs_blockinfo_t *self, pfs_blockinfo_t *parent)
{
	u_int *words = entry->u.words;

	memset(words, 0, pfs.block_size);
	words[0] = self->number;
	words[1] = self->sub | DIR_HEADER(1, DIR_USED(1));
	words[2] = '.';
	words[3] = parent->number;
	words[4] = parent->sub | DIR_HEADER(2, SECTOR_SIZE - DIR_USED(1));
	words[5] = '.' | ('.' << 8);
}

void DirUpdate(pfs_cache_t *dir, pfs_cache_t *data)
{
	SdModified(dir);
	pfsCacheMarkDirty(data);
}

pfs_cache_t *DirChangeDotDot(pfs_cache_t *dir, pfs_blockinfo_t *parent, int *error)
{
	u_int offset;
	pfs_cache_t *data = fp2blk(dir, 0, &offset, error);

	if (!data)
		return NULL;
	{
		pfs_dentry_t *entry = (pfs_dentry_t *)(data->u.bytes + DIR_USED(1));

		entry->number = parent->number;
		entry->sub = parent->sub;
	}
	return data;
}

static pfs_cache_t *pfsFillDentry(pfs_cache_t *data, pfs_dentry_t *entry, const char *name, pfs_blockinfo_t *run,
    u_int size, u_int mode)
{
	entry->number = run->number;
	entry->sub = run->sub;
	entry->len = strlen(name);
	entry->alloc = size | (mode & FIO_S_IFMT);
	memcpy(entry->name, name, entry->len);
	return data;
}

pfs_cache_t *DirAddEntry(pfs_cache_t *dir, const char *name, pfs_blockinfo_t *run, u_short mode, int *error)
{
	pfs_dentry_t *entry;
	u_int offset, within;
	pfs_cache_t *data = pfsGetDentry(dir, name, &entry, &offset, DIR_FIND_SPACE);

	if (data) {
		u_int length = DIR_LENGTH(entry);
		u_int space = length;

		if (entry->len)
			space -= DIR_USED(entry->len);
		entry->alloc = (entry->alloc & FIO_S_IFMT) | (length - space);
		length = DIR_LENGTH(entry);
		entry = (pfs_dentry_t *)((u_char *)entry + length);
		return pfsFillDentry(data, entry, name, run, space, mode);
	}
	*error = SdZoneAlloc(dir, SECTOR_SIZE, EXPAND_IF_NEEDED);
	if (*error >= 0) {
		data = fp2blk(dir, dir->u.inode->size, &within, error);
		if (data) {
			dir->u.inode->size += SECTOR_SIZE;
			entry = (pfs_dentry_t *)(data->u.bytes + within);
			return pfsFillDentry(data, entry, name, run, SECTOR_SIZE, mode);
		}
	}
	return NULL;
}

pfs_cache_t *DirDelEntry(pfs_cache_t *dir, const char *name)
{
	pfs_dentry_t *entry;
	u_int offset;
	int walked = 0;
	pfs_dentry_t *prev = NULL;
	pfs_cache_t *data = pfsGetDentry(dir, name, &entry, &offset, DIR_FIND_NAME);

	if (data) {
		int sector = ((u_char *)entry - data->u.bytes) / SECTOR_SIZE;
		pfs_dentry_t *record = (pfs_dentry_t *)(data->u.bytes + sector * SECTOR_SIZE);

		while (walked < SECTOR_SIZE) {
			u_int length = DIR_LENGTH(record);

			if (record == entry) {
				if (prev) {
					prev->alloc =
					    (prev->alloc & FIO_S_IFMT) | (DIR_LENGTH(prev) + DIR_LENGTH(record));
				} else {
					record->number = 0;
					record->len = 0;
					if (dir->u.inode->size && offset + length >= dir->u.inode->size)
						dir->u.inode->size -= length;
				}
				return data;
			}
			walked += length;
			prev = record;
			record = (pfs_dentry_t *)((u_char *)record + length);
		}
	}
	return NULL;
}

static inline pfs_cache_t *findChildEntry(pfs_cache_t *dir, pfs_dentry_t **entry, u_int *offset)
{
	return pfsGetDentry(dir, NULL, entry, offset, DIR_FIND_CHILD);
}

int DirIsEmpty(pfs_cache_t *dir)
{
	pfs_dentry_t *entry;
	u_int offset;
	pfs_cache_t *data = findChildEntry(dir, &entry, &offset);

	if (data) {
		bput(data);
		return 0;
	}
	return 1;
}

pfs_cache_t *DirLookup(pfs_cache_t *dir, const char *name, int *error)
{
	pfs_dentry_t *entry;
	u_int offset;
	pfs_cache_t *data, *inode;
	pfs_mount_t *mount;

	if (!*name)
		return bdup(dir);
	mount = dir->pfsMount;
	if (dir->block == (mount->root.number << mount->block_shift) && dir->sub == mount->root.sub
	    && !strcmp(name, ".."))
		return bdup(dir);
	*error = Permission(dir, ACCESS_EXEC);
	if (*error >= 0) {
		data = pfsGetDentry(dir, name, &entry, &offset, DIR_FIND_NAME);
		if (data) {
			/* The record is read after release, before the next cache allocation. */
			bput(data);
			inode = SdGetFile(dir->pfsMount, entry->sub, entry->number, error);
			if (inode)
				return inode;
		} else {
			*error = -ENOENT;
		}
	}
	return NULL;
}

static const char *pfsSplitPath(const char *path, char *name, int *error)
{
	int i = 0, len = 0;

	while (path[i] == '/')
		i++;
	while (i < PATH_MAX && path[i] != '/' && path[i]) {
		if (len < NAME_MAX)
			name[len++] = path[i];
		i++;
	}
	if (len <= NAME_MAX)
		name[len] = 0;
	while (path[i] == '/' && i < PATH_MAX)
		i++;
	if (i >= PATH_MAX) {
		*error = -ENAMETOOLONG;
		return NULL;
	}
	return path + i;
}

/* Resolves a relative target from the containing directory, transferring its reference to name2desc. */
static inline pfs_cache_t *followLink(pfs_mount_t *mount, pfs_cache_t *base, pfs_cache_t *link, int *error)
{
	pfs_cache_t *target;

	pfsSymlinkDepth++;
	target = name2desc(mount, base, LINK_PATH(link), error);
	pfsSymlinkDepth--;
	return target;
}

pfs_cache_t *DirGetLast(pfs_mount_t *mount, pfs_cache_t *base, const char *path, char *name, int *error)
{
	pfs_cache_t *next, *parent;

	if (!*path) {
		*error = -ENOENT;
		if (base)
			bput(base);
		return NULL;
	}
	if (*path == '/') {
		if (base)
			bput(base);
		base = SdGetFile(mount, mount->root.sub, mount->root.number, error);
	} else if (!base) {
		base = SdGetFile(mount, mount->current.sub, mount->current.number, error);
	}

	if (!base)
		return NULL;
	do {
		path = pfsSplitPath(path, name, error);
		if (!path) {
			/* NOTE: bug: a path length error leaks the reference to base. */
			parent = NULL;
		} else if (!*path) {
			if (INODE_TYPE(base) == FIO_S_IFDIR) {
				parent = base;
			} else {
				bput(base);
				*error = -ENOTDIR;
				parent = NULL;
			}
		} else {
			next = DirLookup(base, name, error);
			if (next && INODE_TYPE(next) == FIO_S_IFLNK) {
				pfs_cache_t *target;

				if (pfsSymlinkDepth < MAX_LINKS)
					goto follow;
				*error = -ELOOP;
				bput(base);
failed_link:
				bput(next);
				return NULL;

follow:
				target = followLink(mount, base, next, error);
				if (!target)
					goto failed_link;
				/* The common release below now applies to the link itself. */
				base = next;
				next = target;
			}
			bput(base);
			base = next;
			continue;
		}
		return parent;
	} while (base);
	return NULL;
}

pfs_cache_t *name2desc(pfs_mount_t *mount, pfs_cache_t *base, const char *path, int *error)
{
	char name[NAME_MAX + 1];
	pfs_cache_t *parent = DirGetLast(mount, base, path, name, error);
	pfs_cache_t *inode;

	if (!parent)
		return NULL;
	inode = DirLookup(parent, name, error);
	bput(parent);
	return inode;
}

int DirRead(pfs_cache_t *dir, pfs_blockpos_t *pos, u_int *offset, char *name, pfs_blockinfo_t *run)
{
	int error;
	int len = 0;
	pfs_cache_t *data;
	pfs_dentry_t *entry;

	do {
		if (len || *offset >= dir->u.inode->size)
			break;
		data = pos2blk(pos, &error);
		if (!data)
			break;
		entry = (pfs_dentry_t *)(data->u.bytes + pos->offset % pfs.block_size);
		len = entry->len;
		memcpy(name, entry->name, len);
		name[len] = 0;
		run->sub = entry->sub;
		run->number = entry->number;
		bput(data);
		*offset += DIR_LENGTH(entry);
	} while (!PosAdvance(pos, DIR_LENGTH(entry), dir->u.inode->segments));
	return len;
}
