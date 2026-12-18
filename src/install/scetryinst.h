/*
 * sceTRYInst*: the C interface of the title installer (scetryinst.cpp).
 */

#ifndef SCETRYINST_H
#define SCETRYINST_H

/* License message (260 bytes), copied by value by GetLicMessage. */
struct sceTRYInstLicMessage {
	int data[0x104 / 4];
};

/* Installation progress, updated by SetStatus and read by GetStatus. */
struct sceTRYInstStatus {
	/* 0x00 */ int state;  // 1 ready, 2 installing, 3 done, 4 failed (SetStatus 1)
	/* 0x04 */ int result;  // progress step or error code (SetStatus 2)
	/* 0x08 */ int totalCount;
	/* 0x0C */ int currentCount;  // partitions done so far
	/* 0x10 */ int unk_10;  // SetStatus 7
	/* 0x14 */ int pad_14;
	/* 0x18 */ long long bytesTotal;  // SetStatus 5: added while m_state is 100
	/* 0x20 */ long long accum2;  // SetStatus 4, and 6 while m_state is 100
	/* 0x28 */ long long trailerTotal;  // set by LoadInstInfo
	/* 0x30 */ long long trailer;  // SetStatus 6 while m_state is 101
}; /* size = 0x38 */

/* The package sceTRYInstVerCheck checks. */
enum {
	TRYINST_PKG_BIN = 1, /* the program, ".BINPKG.VER" */
	TRYINST_PKG_DATA = 2 /* the data, ".DATAPKG.VER" */
};

/* Results of sceTRYInstVerCheck, besides the errors. */
enum {
	TRYINST_VER_INSTALL = 0, /* not installed, an older version is, or the same version of a "plus" package */
	TRYINST_VER_SAME = 1, /* the same version of a package that is not "plus", or a package without a version */
	TRYINST_VER_NEWER = 2 /* a newer version is installed */
};

/* Errors of the checks before an installation. */
enum {
	TRYINST_ERR_CONTENTS_MOUNT = -27701, /* __contents, where the download goes, cannot be mounted */
	TRYINST_ERR_CONTENT_OPEN = -27702, /* the download, content.dat, cannot be opened */
	TRYINST_ERR_CONTENT_READ = -27703, /* the header of the download cannot be read */
	TRYINST_ERR_CONTENTS_SPACE = -27704, /* the free space of __contents cannot be read */
	TRYINST_ERR_NO_ROOM_DOWNLOAD = -27705, /* no room in __contents for the download */
	TRYINST_ERR_COUNT_UNUSED = -27706, /* the space after the last partition cannot be counted */
	TRYINST_ERR_COUNT_EMPTY = -27707, /* the free partitions cannot be counted */
	TRYINST_ERR_NO_ROOM_PARTITION = -27708, /* no room on the disk for the partition of the title */
	TRYINST_ERR_NO_ROOM_INSTALL = -27709, /* no room in the partition for the installation */
	TRYINST_ERR_PARTITION_MOUNT = -27710, /* the partition of the title exists but cannot be mounted */
	TRYINST_ERR_PARTITION_SPACE = -27711, /* the free space of the partition cannot be read */
	TRYINST_ERR_CONTENT_VERSION = -27712, /* the download is neither of version "1.00" nor "1.01" */
	TRYINST_ERR_TAG_VERSION = -27713 /* the download tag is not of version "1.00" */
};

extern "C" {
int sceTRYLibVersionCheck(void *tag);
int sceTRYInstVerCheck(const char *devPath, char *titleSubId, int pkgType);
int sceTRYInstPreCheck();
int sceTRYInstSizeCheck(const char *dlSize, const char *patName, const char *patSizeMB, const char *instSize);
int sceTRYInstInit();
int sceTRYInstStart();
int sceTRYInstExit();
int sceTRYInstGetLicMessage(sceTRYInstLicMessage *out);
int sceTRYInstGetStatus(sceTRYInstStatus *out);
int sceTRYInstGetDNASDatapath(char *outBuf);
}

#endif
