/*
 * HDD clock, memory allocation, drive identification and partition table checks.
 */

#include <stdio.h>
#include <string.h>
#include "hdd.h"

#define BCD2DEC(x)          (((x) >> 4) * 10 + ((x) & 0xf))

/* the last date read from the clock; until then, 2000-03-04 05:06:07 */
static apa_time_t lastDate = { 0, 7, 6, 5, 4, 3, 2000 };

int hdd_SetDate(apa_time_t *date)
{
	sceCdCLOCK clock;

	if (sceCdReadClock(&clock) && !clock.stat) {
		lastDate.sec = BCD2DEC(clock.second);
		lastDate.min = BCD2DEC(clock.minute);
		lastDate.hour = BCD2DEC(clock.hour);
		lastDate.day = BCD2DEC(clock.day);
		lastDate.month = BCD2DEC(clock.month);
		lastDate.year = BCD2DEC(clock.year) + 2000;  /* the clock keeps two digits */
	}
	*date = lastDate;
	return 0;
}

/* Pads the console i.LINK ID to the length of an ATA password. */
int apaGetIlinkID(char *idbuf)
{
	u_int stat = 0;

	memset(idbuf, 0, ATA_PASSWORD_SIZE);
	if (_sceCdRI((u_char *)idbuf, &stat) == 0 || stat) {
		printf("hdd: error: cannot get ilink id\n");
		return -EIO;
	}
	return 0;
}

int UnLock(int device)
{
	char id[ATA_PASSWORD_SIZE];
	int rv;

	if ((rv = apaGetIlinkID(id)) == 0) {
		rv = sceAtaSecurityUnLock(device, id);
	}
	return rv;
}

void *hdd_Malloc(int size)
{
	int intrstat;
	void *mem;

	CpuSuspendIntr(&intrstat);
	if ((mem = AllocSysMemory(ALLOC_FIRST, size, NULL)) == NULL) {
		printf("hdd: error: out of memory\n");
	}
	CpuResumeIntr(intrstat);
	return mem;
}

/* Sums the header words after the checksum itself. */
u_int CalcSum(apa_header_t *header)
{
	u_int *ptr = (u_int *)header;
	u_int sum = 0;
	u_int i;

	for (i = 1; i < sizeof(apa_header_t) / sizeof(u_int); i++) {
		sum += ptr[i];
	}
	return sum;
}

int ReadPartition(int device, apa_header_t *header, u_int lba)
{
	if (apaAtaIO(device, header, lba, APA_HEADER_NSECTOR, ATA_DIR_READ)) {
		return -EIO;
	}
	if (header->magic != APA_MAGIC) {
		return -EIO;
	}
	if (header->sum != CalcSum(header)) {
		return -EIO;
	}
	if (lba == APA_SECTOR_MBR && strncmp(header->mbr.magic, APA_MBR_MAGIC, sizeof(header->mbr.magic))) {
		printf("hdd: error: invalid partition table or version newer than I know.\n");
		return -EIO;
	}
	return 0;
}

int WritePartition(int device, apa_header_t *header, u_int lba)
{
	return apaAtaIO(device, header, lba, APA_HEADER_NSECTOR, ATA_DIR_WRITE);
}

/* Accepts a valid partition table with at most one sector number in each error record. */
int IsFormatted(int device, int *format)
{
	apa_cache_t *clink;
	u_int *ptr;
	u_int i;
	int rv;

	clink = hdd_btmp();
	*format = 0;
	if ((rv = ReadPartition(device, clink->header, APA_SECTOR_MBR)) == 0) {
		*format = clink->header->mbr.version;
		/* both error records, sector and partition */
		rv = apaAtaIO(device, clink->header, APA_SECTOR_SECTOR_ERROR, 2, ATA_DIR_READ);
		if (rv == 0) {
			ptr = (u_int *)clink->header;
			for (i = 0; i < sizeof(apa_header_t) / sizeof(u_int); i++) {
				if (i % (APA_SECTOR_SIZE / sizeof(u_int)) != 0 && ptr[i]) {
					rv = 1;
				}
			}
		}
	}
	hdd_bput(clink);
	return rv == 0;
}

/* Stores a sector number in the first word of an otherwise empty error record. */
void ErrSet(int device, void *buf, u_int lba, u_int sector)
{
	memset(buf, 0, APA_SECTOR_SIZE);
	*(u_int *)buf = sector;
	sceAtaDmaTransfer(device, buf, lba, 1, ATA_DIR_WRITE);
	sceAtaFlushCache(device);
}

/* Rounds one sixty-fourth of the disk up to a power of two. */
u_int GetMaxSector(u_int totalLBA)
{
	int i;

	for (i = 31; i != 0; i--) {
		if ((1 << i) & (totalLBA >> 6)) {
			break;
		}
	}
	if ((1 << i) < (totalLBA >> 6)) {
		i++;
	}
	return 1 << i;
}
