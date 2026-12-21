/*
 * Extended attributes occupy the block immediately after the inode.
 */

#include <stdio.h>
#include <string.h>
#include "pfs.h"

#define ATTR_FIELD_SIZE 256 /* one-byte length plus space for a terminator */
/* what getAentry does */
#define ATTR_FIND_KEY 0
#define ATTR_FIND_SPACE 1
#define ATTR_REMOVE_KEY 2

typedef struct {
	char key[ATTR_FIELD_SIZE];
	char value[ATTR_FIELD_SIZE];
} pfs_ioctl2attr_t;

#define ATTR_SIZE(key, value) RECORD_SIZE((key) + (value) + (int)sizeof(pfs_aentry_t))
#define ATTR_USED(a) ATTR_SIZE((a)->key_len, (a)->value_len)
#define ATTR_VALUE(a) ((a)->data + (a)->key_len)

static pfs_aentry_t *getAentry(pfs_cache_t *entry, const char *key, const char *value, int operation)
{
	pfs_aentry_t *attr = entry->u.aentry;
	pfs_aentry_t *prev = NULL;
	int len = strlen(key);
	/* NOTE: bug: lookups and removals pass NULL to strlen here. */
	u_int needed = ATTR_SIZE(len, strlen(value));
	char *end = (char *)attr + BLOCK_SIZE;

	for (; (char *)attr < end; attr = (pfs_aentry_t *)((char *)attr + attr->length)) {
		if (attr->length & RECORD_ALIGN_MASK)
			printf("pfs: error: aentry allocated length/4 != 0\n");
		if (attr->length < ATTR_USED(attr)) {
			printf("pfs: panic: aentry is too small\n");
			return NULL;
		}
		if ((char *)attr + attr->length > end)
			printf("pfs: error: aentry too big\n");

		if (operation == ATTR_FIND_KEY) {
			if (len == attr->key_len && !memcmp(key, attr->data, len))
				return attr;
		} else if (operation == ATTR_FIND_SPACE) {
			if ((!attr->key_len && attr->length >= needed) || attr->length - ATTR_USED(attr) >= (int)needed)
				return attr;
		} else {
			if (len == attr->key_len && !memcmp(key, attr->data, len)) {
				if (prev)
					prev->length += attr->length;
				else
					attr->value_len = attr->key_len = 0;
				return attr;
			}
			prev = attr;
		}
	}
	return NULL;
}

static int ioctl2AttrAdd(pfs_cache_t *entry, const pfs_ioctl2attr_t *pair)
{
	u_int key_len = strlen(pair->key);
	u_int value_len = strlen(pair->value);
	pfs_aentry_t *attr;
	int space;

	if (key_len >= sizeof(pair->key) || value_len >= sizeof(pair->value) || !key_len || !value_len)
		return -EINVAL;
	if (getAentry(entry, pair->key, NULL, ATTR_FIND_KEY))
		return -EEXIST;
	attr = getAentry(entry, pair->key, pair->value, ATTR_FIND_SPACE);
	if (attr) {
		if (!attr->key_len)
			space = attr->length;
		else
			space = attr->length - ATTR_USED(attr);
		attr->length -= space;
		attr = (pfs_aentry_t *)((char *)attr + attr->length);
		attr->key_len = key_len;
		attr->value_len = value_len;
		attr->length = space;
		memcpy(attr->data, pair->key, attr->key_len);
		memcpy(ATTR_VALUE(attr), pair->value, attr->value_len);
		pfsCacheMarkDirty(entry);
		return 0;
	}
	return -ENOSPC;
}

static int ioctl2AttrDelete(pfs_cache_t *entry, const char *key)
{
	if (!getAentry(entry, key, NULL, ATTR_REMOVE_KEY))
		return -ENOENT;
	pfsCacheMarkDirty(entry);
	return 0;
}

static int ioctl2AttrLookUp(pfs_cache_t *entry, const char *key, char *value)
{
	pfs_aentry_t *attr = getAentry(entry, key, NULL, ATTR_FIND_KEY);

	if (attr) {
		memcpy(value, ATTR_VALUE(attr), attr->value_len);
		value[attr->value_len] = 0;
		return attr->value_len;
	}
	return -ENOENT;
}

static int ioctl2AttrRead(pfs_cache_t *entry, pfs_ioctl2attr_t *pair, u_int *offset)
{
	pfs_aentry_t *attr;

	if (*offset >= BLOCK_SIZE)
		return 0;
	do {
		attr = (pfs_aentry_t *)(entry->u.bytes + *offset);
		memcpy(pair->key, attr->data, attr->key_len);
		pair->key[attr->key_len] = 0;
		memcpy(pair->value, ATTR_VALUE(attr), attr->value_len);
		pair->value[attr->value_len] = 0;
		/* NOTE: bug: an empty record of length zero leaves the iterator stuck. */
		*offset += attr->length;
	} while (!attr->key_len && *offset < BLOCK_SIZE);
	return attr->key_len;
}

int AttrFunc(pfs_cache_t *inode, int command, void *arg, void *out, u_int *offset)
{
	int result;
	pfs_cache_t *entry = bget(inode->pfsMount, inode->sub, inode->block + 1, 0, &result);

	if (entry) {
		switch (command) {
		case PIOCATTRADD:
			result = ioctl2AttrAdd(entry, arg);
			break;
		case PIOCATTRDEL:
			result = ioctl2AttrDelete(entry, arg);
			break;
		case PIOCATTRLOOKUP:
			result = ioctl2AttrLookUp(entry, arg, out);
			break;
		case PIOCATTRREAD:
			result = ioctl2AttrRead(entry, out, offset);
			break;
		}
		bput(entry);
	}
	return result;
}
