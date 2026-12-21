/*
 * Linux implementations of the kernel, ATA and clock calls used by the IOP drivers.
 * Device commands with no Linux counterpart report success.
 */

#include <stdlib.h>
#include <time.h>
#include <semaphore.h>
#include "iop.h"
#include "disk.h"

/* A semaphore id is the address of a POSIX semaphore. */
int CreateSema(SemaParam *param)
{
	sem_t *sem = malloc(sizeof(sem_t));

	sem_init(sem, 0, param->initCount);
	return (int)sem;
}

int DeleteSema(int id)
{
	free((void *)id);
	return 0;
}

int SignalSema(int id)
{
	sem_post((sem_t *)id);
	return 0;
}

int WaitSema(int id)
{
	sem_wait((sem_t *)id);
	return 0;
}

int sceAtaDmaTransfer(int unit, void *buf, unsigned int lba, unsigned int count, int dir)
{
	return DiskAccess(unit, buf, lba, count, dir != ATA_DIR_READ);
}

int sceAtaIdle(int unit, int period)
{
	return 0;
}

void Dev9CardStop(void)
{}

int sceAtaSmartSaveAttr(int unit)
{
	return 0;
}

int sceAtaSmartReturnStatus(int unit)
{
	return 0;
}

#define TO_BCD(n) ((((n) / 10) << 4) + (n) % 10)
#define JST_OFFSET (9 * 60 * 60) /* UTC+9, in seconds */

/* The console clock uses Japan Standard Time and packed decimal fields. */
int sceCdReadClock(sceCdCLOCK *clock)
{
	time_t now = time(NULL) + JST_OFFSET;
	struct tm *tm = gmtime(&now);

	clock->stat = 0;
	clock->second = TO_BCD(tm->tm_sec);
	clock->minute = TO_BCD(tm->tm_min);
	clock->hour = TO_BCD(tm->tm_hour);
	clock->pad = 0;
	clock->day = TO_BCD(tm->tm_mday);
	clock->month = TO_BCD(tm->tm_mon + 1);
	clock->year = TO_BCD(tm->tm_year - 100); /* years since 2000 */
	return 1;
}

/* Reports a successful i.Link ID read without changing the ID. */
int _sceCdRI(unsigned char *id, unsigned int *status)
{
	*status = 0;
	return 1;
}

int sceAtaSecurityUnLock(int unit, void *password)
{
	return 0;
}

int sceAtaFlushCache(int unit)
{
	DiskSync(unit);
	return 0;
}

int sceAtaIdleImmediate(int unit)
{
	return 0;
}

int sceAtaStandbyImmediate(int unit)
{
	return 0;
}

int sceAtaSleep(int unit)
{
	return 0;
}

/* NOTE: bug: the caller passes the unwritten state to CpuResumeIntr. */
int CpuSuspendIntr(int *state)
{
	return 0;
}

int CpuResumeIntr(int state)
{
	return 0;
}

void *AllocSysMemory(int mode, int size, void *addr)
{
	return malloc(size);
}

int FreeSysMemory(void *ptr)
{
	free(ptr);
	return 0;
}

ata_devinfo_t *sceAtaInit(int unit)
{
	static ata_devinfo_t info = { 0 };

	info.total_sectors = DiskGetNumberOfSectors(unit);
	if (!info.total_sectors)
		info.exists = 0;
	else
		info.exists = 1;
	return &info;
}

int sceAtaGetSceId(int unit, void *id)
{
	return 0;
}
