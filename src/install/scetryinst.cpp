/*
 * sceTRYInst*: C layer over TRYInstManager and TRYInstaller; most functions
 * forward to a method of the static TRYInstManager singleton g_manager.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include "tryinstmanager.h"
#include "tryinsthistory.h"
#include "trycreatefs.h"
#include "trypfsproxy.h"
#include "lib/scepfsd.h"
#include "dnas/dnas2cdl.h"

extern "C" {

static TRYInstManager *g_manager = 0;
static int g_managerFlag = 0;
static int g_plusPkg = 0;

/* Checks that tag, a download tag (DNAS2DLTag), is of version "1.00". */
int sceTRYLibVersionCheck(void *tag)
{
	return strcmp(((DNAS2DLTag *)tag)->ver, "1.00") == 0 ? 0 : TRYINST_ERR_TAG_VERSION;
}

/* Checks the version of package pkgType (TRYINST_PKG_*) of titleSubId against the history in the partition devPath of
   "hdd0": returns a TRYINST_VER_* result, TRYINST_VER_INSTALL if the partition does not exist, or a negative error.
   Sets g_plusPkg if either package of titleSubId is a "plus" one. */
int sceTRYInstVerCheck(const char *devPath, char *titleSubId, int pkgType)
{
	TRYAbstFS *fs;
	int ret;
	TRYInstPkg binPkg, dataPkg;
	char *historyFile = 0;
	TRYInstPkg *pkg = 0;

	fs = TRYCreateFS(1);

	ret = fs->Mount(0, 0, 0, "hdd0", devPath);

	if (ret == TRYPFS_ERR_BASE - ENOENT) {  /* the partition does not exist */
		delete fs;
		return TRYINST_VER_INSTALL;
	}

	if (ret < 0) {
		ret = TRYINST_ERR_PARTITION_MOUNT;
		goto closeNoUmount;
	}

	ret = try_parseTitleSubID(titleSubId, &binPkg, &dataPkg);
	if (ret < 0)
		goto closeWithUmount;

	switch (pkgType) {
	case TRYINST_PKG_BIN:
		historyFile = ".BINPKG.VER";
		pkg = &binPkg;
		break;
	case TRYINST_PKG_DATA:
		historyFile = ".DATAPKG.VER";
		pkg = &dataPkg;
		break;
	}

	ret = try_checkInstHistory(fs, historyFile, pkg);
	if (ret < 0)
		goto closeWithUmount;

	fs->UMount();
	delete fs;

	if (binPkg.isPlus == 1 || dataPkg.isPlus == 1)
		g_plusPkg = 1;
	return ret;

closeWithUmount:
	fs->UMount();
closeNoUmount:
	delete fs;
	return ret;
}

/* Creates the singleton on first use, then MountContentsPat ->
   SetInstPkgFS_HDD -> PreInstCheck. */
int sceTRYInstPreCheck()
{
	int r;

	if (g_manager == 0)
		g_manager = new TRYInstManager;
	if (g_manager->MountContentsPat() < 0)
		return TRYINST_ERR_CONTENTS_MOUNT;
	g_manager->SetInstPkgFS_HDD();
	r = g_manager->PreInstCheck();
	if (r < 0)
		return r;
	return 0;
}

/* Sizes in sceTRYInstSizeCheck. */
#define CONTENTS_RESERVE (128 * 1024 * 1024) /* bytes kept free on __contents besides the download */
#define MIN_PART_MB (APA_MIN_PART_SECTORS / APA_SECTORS_PER_MB) /* the smallest partition, in MB */
#define INST_UNIT (128 * 1024) /* bytes: the installation and the new partition are compared in these */

/* Number of zones of zoneSize bytes that size bytes take. */
static unsigned int zones_for(unsigned int size, unsigned int zoneSize)
{
	return (size + zoneSize - 1) / zoneSize;
}

/* Checks that the disk has room to download and install a title: dlSize is the size of the download in bytes,
   patName the partition of the title, patSizeMB the size of that partition in MB, instSize the size of the installation
   in bytes (decimal strings). The download goes to __contents, which must keep 128 MB free besides it. If the
   partition does not exist yet, the 128 MB partitions that fit after the last partition and those in the free
   partitions, together, must cover its size, and its size must hold the installation. If it exists, its free space
   must hold the installation; this is not checked when sceTRYInstVerCheck found a "plus" package (g_plusPkg).
   Returns 0 or a TRYINST_ERR_* error. */
int sceTRYInstSizeCheck(const char *dlSize, const char *patName, const char *patSizeMB, const char *instSize)
{
	char path[128];
	int contentsMounted = 0;
	int patMounted = 0;
	int r;
	int zoneSize;
	int freeZones;

	sprintf(path, "%s:%s", "hdd0", "__contents");
	if (scepfsMount("pfs10:", path, SCE_MT_RDONLY, 0, 0) < 0) {
		r = TRYINST_ERR_CONTENTS_MOUNT;
		goto out;
	}
	contentsMounted = 1;
	/* a download left over by an interrupted download or installation: its space is free again */
	scepfsRemove("pfs10:/dlcontents/dnas_no_key/content.dat");

	zoneSize = scepfsDevctl("pfs10:", PDIOC_ZONESZ, 0, 0, 0, 0);
	freeZones = scepfsDevctl("pfs10:", PDIOC_ZONEFREE, 0, 0, 0, 0);
	if (zoneSize < 0 || freeZones < 0) {
		r = TRYINST_ERR_CONTENTS_SPACE;
		goto out;
	}
	if ((unsigned int)freeZones < zones_for(atoi(dlSize), zoneSize) + zones_for(CONTENTS_RESERVE, zoneSize)) {
		r = TRYINST_ERR_NO_ROOM_DOWNLOAD;
		goto out;
	}

	sprintf(path, "%s:%s", "hdd0", patName);
	r = scepfsMount("pfs11:", path, SCE_MT_RDONLY, 0, 0);
	if (r == 0)
		patMounted = 1;
	else if (r < 0 && r != -ENOENT) {
		r = TRYINST_ERR_PARTITION_MOUNT;
		goto out;
	}
	/* NOTE: bug: a mount that returns 1 is taken as a partition that does not exist */
	if (r == -ENOENT || r == 1) {
		/* the partition does not exist yet */
		int unused;
		int empty;
		int partUnits;
		int instUnits;

		unused = try_GetUnusedPartitionCount("hdd0:");
		if (unused < 0) {
			r = TRYINST_ERR_COUNT_UNUSED;
			goto out;
		}
		empty = try_GetEmptyPartitionCount("hdd0:");
		if (empty < 0) {
			r = TRYINST_ERR_COUNT_EMPTY;
			goto out;
		}
		if (unused + empty < atoi(patSizeMB) / MIN_PART_MB) {
			r = TRYINST_ERR_NO_ROOM_PARTITION;
			goto out;
		}
		/* the installation must fit in the whole 128 MB partitions of the new one */
		partUnits = (unsigned int)atoi(patSizeMB) / MIN_PART_MB * (MIN_PART_MB * 1024 * 1024 / INST_UNIT);
		instUnits = (unsigned int)atoi(instSize) / INST_UNIT;
		if (partUnits < instUnits) {
			r = TRYINST_ERR_NO_ROOM_INSTALL;
			goto out;
		}
	} else if (g_plusPkg == 0) {
		/* the partition exists: its free space */
		zoneSize = scepfsDevctl("pfs11:", PDIOC_ZONESZ, 0, 0, 0, 0);
		freeZones = scepfsDevctl("pfs11:", PDIOC_ZONEFREE, 0, 0, 0, 0);
		if (zoneSize < 0 || freeZones < 0) {
			r = TRYINST_ERR_PARTITION_SPACE;
			goto out;
		}
		/* NOTE: bug: rounded down, so an installation up to one zone larger than the free space passes */
		if ((unsigned int)freeZones < (unsigned int)atoi(instSize) / zoneSize) {
			r = TRYINST_ERR_NO_ROOM_INSTALL;
			goto out;
		}
	}
	r = 0;

out:
	g_plusPkg = 0;
	if (contentsMounted)
		scepfsUmount("pfs10:");
	if (patMounted)
		scepfsUmount("pfs11:");
	return r;
}

/* Initialises the manager (once, via g_managerFlag), then loads info,
   DNAS archive and def in sequence. */
int sceTRYInstInit()
{
	int r;

	if (g_managerFlag != 0)
		return -27751;

	r = g_manager->LoadInstInfo();
	if (r < 0)
		return -27754;

	r = g_manager->Initdnas_ar();
	if (r < 0)
		return -27752;

	r = g_manager->LoadInstDef();
	if (r < 0)
		return -27753;

	g_managerFlag = 1;
	return 0;
}

int sceTRYInstStart()
{
	return g_manager->StartInstThread();
}

/* Stops the thread, frees the resources, deletes the manager if it still
   exists, then clears g_manager and g_managerFlag. */
int sceTRYInstExit()
{
	if (g_manager != 0) {
		int r = g_manager->StopInstThread();
		if (r < 0)
			return -27852;
		g_manager->FreeResource();
		delete g_manager;
	}
	g_manager = 0;
	g_managerFlag = 0;
	return 0;
}

int sceTRYInstGetLicMessage(sceTRYInstLicMessage *out)
{
	return g_manager->GetLicMessage(out);
}

int sceTRYInstGetStatus(sceTRYInstStatus *out)
{
	return g_manager->GetStatus(out);
}

/* Before initialisation: outBuf[0] = 0 and returns -27953. */
int sceTRYInstGetDNASDatapath(char *outBuf)
{
	if (g_manager != 0)
		return g_manager->GetDNASDatapath(outBuf);
	outBuf[0] = 0;
	return -27953;
}

} /* extern "C" */
