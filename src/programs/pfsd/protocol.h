/*
 * Requests on the pfsd socket, shared by the daemon and its client in bn
 * (lib/scepfsd.c). Buffer pointers indicate whether the client supplied a
 * buffer. The bytes themselves travel through shared memory.
 */

#ifndef PFSD_PROTOCOL_H
#define PFSD_PROTOCOL_H

#include "programs/pfsd/hdd/hddio.h"

#define FSD_KEY 0x7c724e1d /* SysV key of the lock semaphore and the shared memory */
#define FSD_SOCKET "/tmp/pfsd"
#define FSD_SHM_SIZE (128 * 1024) /* the largest buffer of one request */

enum {
	FSD_OPEN,
	FSD_LSEEK,
	FSD_LSEEK64,
	FSD_READ,
	FSD_WRITE,
	FSD_CLOSE,
	FSD_DOPEN,
	FSD_DREAD,
	FSD_DCLOSE,
	FSD_CHSTAT,
	FSD_GETSTAT,
	FSD_MKDIR,
	FSD_RMDIR,
	FSD_CHDIR,
	FSD_REMOVE,
	FSD_RENAME,
	FSD_IOCTL,
	FSD_IOCTL2,
	FSD_SYMLINK,
	FSD_READLINK,
	FSD_SYNC,
	FSD_FORMAT,
	FSD_MOUNT,
	FSD_UMOUNT,
	FSD_DEVCTL,
	FSD_SET_READ_AHEAD,
	FSD_GET_READ_AHEAD,
	FSD_GET_MOUNT_POINT,
	FSD_XFER
};

typedef char Path[1024];

typedef struct {
	Path path;
	int flags;
	int mode;
} OpenRequest;

typedef struct {
	int fd;
	long offset;
	int whence;
} SeekRequest;

typedef struct {
	int fd;
	long long offset;
	int whence;
} Seek64Request;

typedef struct {
	int fd;
	void *buf;
	unsigned int size;
} IoRequest;

typedef struct {
	int fd;
	void *dirent;
} DreadRequest;

typedef struct {
	Path path;
	void *stat;
	unsigned int mask;
} StatRequest;

typedef struct {
	Path path;
	int mode;
} MkdirRequest;

typedef struct {
	Path from, to;
} LinkRequest;

typedef struct {
	int fd, cmd, arg;
} IoctlRequest;

typedef struct {
	int fd, cmd;
	void *arg;
	int arglen;
	void *buf;
	int buflen;
} Ioctl2Request;

typedef struct {
	Path path;
	char *buf;
	int size;
} ReadlinkRequest;

typedef struct {
	Path path;
	int flag;
} SyncRequest;

typedef struct {
	Path dev, blockdev;
	void *arg;
	unsigned int len;
} FormatRequest;

typedef struct {
	Path fs;
	Path partition;
	int flags;
	void *data;
	unsigned int len;
} MountRequest;

typedef struct {
	Path path;
	int cmd;
	void *arg;
	unsigned int arglen;
	void *buf;
	unsigned int buflen;
} DevctlRequest;

typedef struct {
	int fd;
	struct hdd_xfer transfer;
} XferRequest;

typedef struct {
	int reserved; /* unused, but part of the layout */
	int command;
	union {
		int fd;
		int readAhead;
		Path path;
		OpenRequest open;
		SeekRequest seek;
		Seek64Request seek64;
		IoRequest io;
		DreadRequest dread;
		StatRequest stat;
		MkdirRequest mkdir;
		LinkRequest link;
		IoctlRequest ioctl;
		Ioctl2Request ioctl2;
		ReadlinkRequest readlink;
		SyncRequest sync;
		FormatRequest format;
		MountRequest mount;
		DevctlRequest devctl;
		XferRequest xfer;
	} args;
} Request;

#endif
