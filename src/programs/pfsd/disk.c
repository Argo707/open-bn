/*
 * Sector I/O on the two Linux IDE disks. An even-numbered sector at the
 * end of a write is held back to pair it with the following odd sector.
 */

#define _LARGEFILE64_SOURCE
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/file.h>
#include "disk.h"
#include "iop.h"
#include "scepfs.h"

#define NUM_DISKS 2
#define SECTOR_SIZE 512

extern int errno;

/* The command lines of the drivers: -o open files, -n cached partition headers or blocks, -m mounts. */
static int hddArgc = 5;
static int pfsArgc = 7;
static char *hddArgv[] = { "", "-o", "32", "-n", "8", "" };
static char *pfsArgv[] = { "", "-m", "32", "-n", "72", "-o", "32", "" };
static char diskName[] = "/dev/hda";
static int diskFd[NUM_DISKS]; /* -1 for a disk that could not be opened or locked */
static int pending = 0; /* nonzero while a sector is held back in pendingData */
static unsigned char pendingData[SECTOR_SIZE];
static int pendingUnit;
static unsigned int pendingSector;

static void flushPending(void);

/* Returns -1 if no disk could be opened, -2 or -3 if the HDD or the PFS driver fails to start. */
int scepfsInit(void)
{
	int i, opened = 0;

	for (i = 0; i < NUM_DISKS; i++) {
		diskName[sizeof(diskName) - 2] = 'a' + i; /* hda, hdb */
		diskFd[i] = open(diskName, O_RDWR | O_LARGEFILE);
		if (diskFd[i] < 0) {
			diskFd[i] = -1;
			continue;
		}
		if (flock(diskFd[i], LOCK_EX) != 0) {
			close(diskFd[i]);
			diskFd[i] = -1;
		} else
			opened++;
	}
	if (!opened)
		return -1;
	if (hdd_main(hddArgc, hddArgv))
		return -2;
	if (pfs_main(pfsArgc, pfsArgv))
		return -3;
	return 0;
}

void scepfsExit(void)
{
	int i;

	flushPending();
	for (i = 0; i < NUM_DISKS; i++) {
		if (diskFd[i] >= 0) {
			flock(diskFd[i], LOCK_UN);
			close(diskFd[i]);
		}
	}
}

static int transfer(int unit, void *buf, unsigned int sector, unsigned int count, int dir)
{
	if (lseek64(diskFd[unit], (off64_t)sector * SECTOR_SIZE, SEEK_SET) < 0)
		return -1;
	if (dir == DISK_READ) {
		if (read(diskFd[unit], buf, count * SECTOR_SIZE) != count * SECTOR_SIZE)
			return -1;
	} else {
		if (write(diskFd[unit], buf, count * SECTOR_SIZE) != count * SECTOR_SIZE)
			return -1;
	}
	return 0;
}

static void flushPending(void)
{
	if (pending) {
		pending = 0;
		/* NOTE: bug: a failed flush drops the pending sector. */
		transfer(pendingUnit, pendingData, pendingSector, 1, DISK_WRITE);
	}
}

int DiskAccess(int unit, void *buf, unsigned int sector, unsigned int count, int dir)
{
	unsigned char pair[SECTOR_SIZE * 2];

	if (pending == 1) {
		if (dir == DISK_READ)
			flushPending();
		else if (unit == pendingUnit && pendingSector + 1 == sector) {
			memcpy(pair, pendingData, SECTOR_SIZE);
			memcpy(pair + SECTOR_SIZE, buf, SECTOR_SIZE);
			/* NOTE: bug: errors writing the pair are ignored. */
			transfer(unit, pair, pendingSector, 2, DISK_WRITE);
			pending = 0;
			sector++;
			buf = (unsigned char *)buf + SECTOR_SIZE;
			count--;
			if (!count)
				return 0;
		} else
			flushPending();
	}
	if (dir == DISK_WRITE && !((sector + count - 1) & 1)) {
		pendingSector = sector + count - 1;
		pendingUnit = unit;
		memcpy(pendingData, (unsigned char *)buf + (count - 1) * SECTOR_SIZE, SECTOR_SIZE);
		pending = 1;
		count--;
		if (!count)
			return 0;
	}
	return transfer(unit, buf, sector, count, dir);
}

unsigned int DiskGetNumberOfSectors(int unit)
{
	unsigned long sectors;

	if (diskFd[unit] < 0)
		return 0;
	ioctl(diskFd[unit], BLKGETSIZE, &sectors);
	return sectors;
}

int DiskSync(int unit)
{
	flushPending();
	return fsync(diskFd[unit]);
}

int scepfsSetReadAhead(int value)
{
	int current, result;

	scepfsGetReadAhead();
	result = ioctl(diskFd[0], BLKRASET, value);
	if (result) {
		printf("BLKRASET failed. errno%d\n", errno);
	} else {
		ioctl(diskFd[0], BLKRAGET, &current);
		printf("read ahead setting set to %d\n", current);
	}
	return result;
}

int scepfsGetReadAhead(void)
{
	int current;

	ioctl(diskFd[0], BLKRAGET, &current);
	printf("current read ahead setting = %d\n", current);
	return current;
}
