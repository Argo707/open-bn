/*
 * Linux block device backing the IOP disk interface.
 */

#ifndef DISK_H
#define DISK_H

/* the direction of DiskAccess() */
#define DISK_READ 0
#define DISK_WRITE 1

int DiskAccess(int unit, void *buf, unsigned int sector, unsigned int count, int dir);
unsigned int DiskGetNumberOfSectors(int unit);
int DiskSync(int unit);

#endif
