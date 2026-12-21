/*
 * Each log record names the home sector and the offset of its copy in the log.
 */

#include <stdio.h>
#include <string.h>
#include "pfs.h"

#define LOG_SECTOR(m) ((m)->log.number << (m)->sector_shift)
#define SECTORS_PER_BLOCK (BLOCK_SIZE / SECTOR_SIZE)

typedef struct {
	u_int sector;
	u_short sub;
	u_short offset; /* the sector of the copy, from the start of the log */
} pfs_journal_entry_t;

/* the header in the first block of the log, followed by the copies */
typedef struct {
	u_int magic;
	u_short count, checksum;
	pfs_journal_entry_t entries[MAX_BUFFERS];
} pfs_journal_t;

static pfs_journal_t pfsJournalBuf;

/* The sum covers the entries, not the magic or the word that holds count and checksum. */
static u_short pfsJournalChecksum(pfs_journal_t *log)
{
	u_int *words = (u_int *)log;
	u_int i, sum = 0;

	for (i = 2; i < sizeof(pfs_journal_t) / sizeof(*words); i++)
		sum += words[i];
	return sum;
}

static int pfsJournalFlush(pfs_mount_t *mount)
{
	int result;

	mount->device->flush(mount->fd);
	pfsJournalBuf.checksum = pfsJournalChecksum(&pfsJournalBuf);
	result =
	    mount->device->transfer(mount->fd, &pfsJournalBuf, 0, LOG_SECTOR(mount), SECTORS_PER_BLOCK, ATA_DIR_WRITE);
	mount->device->flush(mount->fd);
	return result;
}

int LogClear(pfs_mount_t *mount)
{
	int result;

	memset(&pfsJournalBuf, 0, sizeof(pfsJournalBuf));
	pfsJournalBuf.magic = PFS_JOURNAL_MAGIC;
	mount->device->flush(mount->fd);
	result =
	    mount->device->transfer(mount->fd, &pfsJournalBuf, 0, LOG_SECTOR(mount), SECTORS_PER_BLOCK, ATA_DIR_WRITE);
	mount->device->flush(mount->fd);
	return result;
}

int LogAdd(pfs_mount_t *mount, pfs_cache_t *entries, u_int count)
{
	u_int i;
	int result;

	for (i = 0; i < count; i++) {
		pfs_cache_t *entry = &entries[i];

		if ((entry->state.fields.flags & PFS_CACHE_FLAG_DIRTY) && entry->pfsMount == mount) {
			if (entry->state.word & (PFS_CACHE_FLAG_SEGD | PFS_CACHE_FLAG_SEGI))
				entry->u.descriptor->checksum = SdCalcSum(entry->u.words);
			pfsJournalBuf.entries[pfsJournalBuf.count].sector = entry->block << pfs.sector_shift;
			pfsJournalBuf.entries[pfsJournalBuf.count].sub = entry->sub;
			pfsJournalBuf.entries[pfsJournalBuf.count].offset = (i + 1) * SECTORS_PER_BLOCK;
			pfsJournalBuf.count++;
		}
	}
	/* The data area is a single copy of the cache, including the clean blocks. */
	result = mount->device->transfer(mount->fd, entries->u.data, 0, LOG_SECTOR(mount) + SECTORS_PER_BLOCK,
	    count * SECTORS_PER_BLOCK, ATA_DIR_WRITE);
	if (result < 0)
		return result;
	return pfsJournalFlush(mount);
}

int LogCheck(pfs_mount_t *mount)
{
	int error;
	pfs_cache_t *entry;
	u_int i;

	if (mount->device->transfer(mount->fd, &pfsJournalBuf, 0, LOG_SECTOR(mount), SECTORS_PER_BLOCK, ATA_DIR_READ)
	    || pfsJournalBuf.magic != PFS_JOURNAL_MAGIC
	    || pfsJournalBuf.checksum != pfsJournalChecksum(&pfsJournalBuf)) {
		/* no valid journal: nothing to replay */
	} else if (pfsJournalBuf.count) {
		entry = btmp(&error);
		if (!entry)
			return error;
		/* NOTE: bug: count is outside the checksum and is never checked against MAX_BUFFERS. */
		for (i = 0; i < pfsJournalBuf.count; i++) {
			if (!mount->device->transfer(mount->fd, entry->u.data, 0,
			        LOG_SECTOR(mount) + pfsJournalBuf.entries[i].offset, SECTORS_PER_BLOCK, ATA_DIR_READ))
				mount->device->transfer(mount->fd, entry->u.data, pfsJournalBuf.entries[i].sub,
				    pfsJournalBuf.entries[i].sector, SECTORS_PER_BLOCK, ATA_DIR_WRITE);
		}
		bput(entry);
	}
	/* NOTE: bug: the journal is cleared even when replay fails. */
	return LogClear(mount);
}

int LogMake(pfs_block_device_t *device, int fd, u_int sector)
{
	memset(&pfsJournalBuf, 0, sizeof(pfsJournalBuf));
	pfsJournalBuf.magic = PFS_JOURNAL_MAGIC;
	return device->transfer(fd, &pfsJournalBuf, 0, sector, SECTORS_PER_BLOCK, ATA_DIR_WRITE);
}
