/*
 * The APA journal stores pending headers and their destination sectors.
 * The driver replays interrupted updates when it starts.
 */

#include <stdio.h>
#include <string.h>
#include "hdd.h"

#define APA_JOURNAL_MAGIC       0x4150414c  /* "LAPA" */

typedef struct {
	u_int magic;                    /* APA_JOURNAL_MAGIC */
	int count;                      /* the number of headers */
	u_int sectors[APA_SECTOR_SIZE / sizeof(u_int) - 2];     /* where each header goes */
} apa_journal_t;

static apa_journal_t journalBuf;

/* Flushes the pending headers before committing their destination list. */
int hdd_LogWrite(int device)
{
	if (sceAtaFlushCache(device) || apaAtaIO(device, &journalBuf, APA_SECTOR_JOURNAL, 1, ATA_DIR_WRITE)
	    || sceAtaFlushCache(device)) {
		return -EIO;
	}
	return 0;
}

int hdd_LogClear(int device)
{
	memset(&journalBuf, 0, sizeof(journalBuf));
	journalBuf.magic = APA_JOURNAL_MAGIC;
	return hdd_LogWrite(device);
}

/* Appends a header to the journal and records its destination sector. */
int hdd_LogAdd(apa_cache_t *clink)
{
	clink->header->sum = CalcSum(clink->header);
	if (apaAtaIO(clink->device, clink->header, APA_SECTOR_JOURNAL_DATA + journalBuf.count * APA_HEADER_NSECTOR,
	        APA_HEADER_NSECTOR, ATA_DIR_WRITE)) {
		return -EIO;
	}
	journalBuf.sectors[journalBuf.count++] = clink->sector;
	return 0;
}

/* Replays the headers still listed in the journal. */
int hdd_LogCheck(int unit)
{
	int device = unit;
	apa_cache_t *clink;
	int i;

	if (apaAtaIO(device, &journalBuf, APA_SECTOR_JOURNAL, 1, ATA_DIR_READ) == 0
	    && journalBuf.magic == APA_JOURNAL_MAGIC) {
		if (journalBuf.count == 0) {
			return 0;
		}
		clink = hdd_btmp();
		for (i = 0; i < journalBuf.count; i++) {
			if (apaAtaIO(device, clink->header, APA_SECTOR_JOURNAL_DATA + i * APA_HEADER_NSECTOR,
			        APA_HEADER_NSECTOR, ATA_DIR_READ)) {
				break;
			}
			if (apaAtaIO(device, clink->header, journalBuf.sectors[i], APA_HEADER_NSECTOR, ATA_DIR_WRITE)) {
				break;
			}
		}
		hdd_bput(clink);
	}
	/* NOTE: bug: a failed replay also discards the journal. */
	return hdd_LogClear(device);
}
