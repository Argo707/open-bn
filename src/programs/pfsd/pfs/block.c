/*
 * Access to a partition through the HDD driver's ioctl2 interface.
 */

#include <string.h>
#include <stdio.h>
#include "iopctype.h"
#include "pfs.h"

static int pfsHddTransfer(int fd, void *buf, u_int sub, u_int sector, u_int count, int mode)
{
	struct hdd_xfer xfer = { sub, sector, count, mode, buf };

	return scepfsIoctl2(fd, HIOCXFER, &xfer, 0, NULL, 0);
}

static int pfsHddGetSubCount(int fd)
{
	return scepfsIoctl2(fd, HIOCNSUB, NULL, 0, NULL, 0);
}

static u_int pfsHddGetPartSize(int fd, u_int sub)
{
	return scepfsIoctl2(fd, HIOCGETSIZE, &sub, 0, NULL, 0);
}

static int pfsHddSetPartError(int fd)
{
	return scepfsIoctl2(fd, HIOCSETPARTERROR, NULL, 0, NULL, 0);
}

static int pfsHddFlushCache(int fd)
{
	return scepfsIoctl2(fd, HIOCFLUSH, NULL, 0, NULL, 0);
}

static pfs_block_device_t pfsBlockDeviceCallTable[] = {
	{ "hdd", pfsHddTransfer, pfsHddGetSubCount, pfsHddGetPartSize, pfsHddSetPartError, pfsHddFlushCache },
};

pfs_block_device_t *DevLookup(const char *path)
{
	char name[32];
	char *end, *colon;
	int len, i;

	while (*path == ' ')
		path++;
	colon = strchr(path, ':');
	if (!colon) {
		printf("pfs: error: unknown block device '%s'\n", path);
		return NULL;
	}
	/* NOTE: bug: the prefix length is not bounded by the size of name. */
	len = colon - path;
	strncpy(name, path, len);
	end = name + len;
	*end = 0;
	/* NOTE: bug: an empty or all-digit prefix reads before name. */
	while (isdigit(end[-1]))
		end--;
	*end = 0;
	for (i = 0; i < sizeof(pfsBlockDeviceCallTable) / sizeof(*pfsBlockDeviceCallTable); i++)
		if (!strcmp(pfsBlockDeviceCallTable[i].name, name))
			return &pfsBlockDeviceCallTable[i];
	return NULL;
}
