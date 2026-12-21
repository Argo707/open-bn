/*
 * scepfsd*: client of the PFS (PlayStation File System) daemon pfsd. Each call
 * takes a SysV semaphore lock, sends a command over an AF_UNIX socket, reads
 * the reply and moves bulk data through a SysV shared memory buffer.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stddef.h>
#include <unistd.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <errno.h>
#include "scepfsd.h"
#include "programs/pfsd/protocol.h"

static int fsd_lock(void);
static int fsd_unlock(void);
static int fsd_sendcmd(int cmd, void *arg, int argsize);
static int fsd_reply(void);
static long fsd_reply_seek(void);
static long long fsd_reply_seek64(void);

static int fsd_init_conn(void);
static int fsd_exit_conn(void);

/* Connection state shared by all calls. */
static int g_fsdSemId;      /* SysV semaphore used as the lock */
static int g_fsdShmId;      /* shared memory segment id */
static void *g_fsdShmBuf;   /* shared buffer (shmat) */
static int g_fsdSock;       /* socket to the daemon */
static int g_fsdMaxChunk;   /* largest block moved through the shared buffer */

/* 288-byte address buffer; only its 110-byte sockaddr_un part is cleared. */
struct fsd_sockaddr_un {
	short sun_family;
	char sun_path[286];
};

/* iox_stat_t and iox_dirent_t moved as raw bytes between the caller's buffer
 * and the shared buffer, neither of which is known to be aligned. */
typedef struct {
	unsigned char b[sizeof(iox_stat_t)];
} fsd_stat_bytes;
typedef struct {
	unsigned char b[sizeof(iox_dirent_t)];
} fsd_dirent_bytes;

static int fsd_connect(void)
{
	struct fsd_sockaddr_un sa;

	g_fsdSock = socket(AF_UNIX, SOCK_STREAM, 0);
	if (g_fsdSock < 0) {
		perror("socket");
		return -1;
	}
	memset(&sa, 0, sizeof(struct sockaddr_un));
	sa.sun_family = AF_UNIX;
	if (bind(g_fsdSock, (struct sockaddr *)&sa, 2) < 0) {
		perror("bind");
		return -1;
	}
	memset(&sa, 0, sizeof(struct sockaddr_un));
	sa.sun_family = AF_UNIX;
	memcpy(sa.sun_path, FSD_SOCKET, sizeof(FSD_SOCKET));
	if (connect(g_fsdSock, (struct sockaddr *)&sa, sizeof(sa.sun_family) + sizeof(FSD_SOCKET)) < 0) {
		perror("connect");
		return -1;
	}
	return 0;
}

static int fsd_shm_size(void)
{
	struct shmid_ds ds;

	shmctl(g_fsdShmId, IPC_STAT, &ds);
	return ds.shm_segsz;
}

static int fsd_init_conn(void)
{
	if (fsd_connect() < 0) {
		printf("Can't connect to pfsd.\n");
		return -1;
	}
	g_fsdSemId = semget(FSD_KEY, 1, 0);
	if (g_fsdSemId < 0) {
		perror("semget");
		return -2;
	}
	g_fsdShmId = shmget(FSD_KEY, 0, 0);
	if (g_fsdShmId < 0) {
		perror("shmget");
		return -3;
	}
	g_fsdShmBuf = shmat(g_fsdShmId, 0, 0);
	/* NOTE: bug: shmat returns (void *) -1 on failure and a pointer is never < 0 */
	if (g_fsdShmBuf < 0) {
		perror("shmat");
		return -4;
	}
	g_fsdMaxChunk = fsd_shm_size();
	if (g_fsdMaxChunk <= 0) {
		fprintf(stderr, "GetShmSize error.\n");
		return -5;
	}
	return 0;
}

static int fsd_exit_conn(void)
{
	shmdt(g_fsdShmBuf);
	close(g_fsdSock);
}

static int fsd_lock(void)
{
	struct sembuf sb;

	sb.sem_num = 0;
	sb.sem_op = -1;
	sb.sem_flg = SEM_UNDO;
	if (semop(g_fsdSemId, &sb, 1) < 0)
		perror("semop require lock");
}

static int fsd_unlock(void)
{
	struct sembuf sb;

	sb.sem_num = 0;
	sb.sem_op = 1;
	sb.sem_flg = SEM_UNDO;
	if (semop(g_fsdSemId, &sb, 1) < 0)
		perror("semop release lock");
}

static int fsd_sendcmd(int cmd, void *arg, int argsize)
{
	Request *m;
	int len = offsetof(Request, args) + argsize;

	/* the reserved word keeps whatever malloc left there */
	m = (Request *)malloc(len);
	m->command = cmd;
	memcpy(&m->args, arg, argsize);
	if (write(g_fsdSock, m, len) < 0)
		perror("Send msg failed.\n");
	free(m);
}

static int fsd_reply(void)
{
	int r;

	if (read(g_fsdSock, &r, sizeof(r)) <= 0)
		perror("Receive msg failed.\n");
	return r;
}

static long fsd_reply_seek(void)
{
	long r;

	if (read(g_fsdSock, &r, sizeof(r)) <= 0)
		perror("Receive msg failed.\n");
	return r;
}

static long long fsd_reply_seek64(void)
{
	long long r;

	if (read(g_fsdSock, &r, sizeof(r)) <= 0)
		perror("Receive msg failed.\n");
	return r;
}

int scepfsdInit(void)
{
	return fsd_init_conn();
}

void scepfsdExit(void)
{
	fsd_exit_conn();
}

int scepfsdOpen(const char *path, int flags, ...)
{
	va_list ap;
	int mode;
	OpenRequest req;
	int r;

	va_start(ap, flags);
	mode = va_arg(ap, int);
	va_end(ap);

	strcpy(req.path, path);
	req.flags = flags;
	req.mode = mode;
	fsd_lock();
	fsd_sendcmd(FSD_OPEN, &req, sizeof(req));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

long scepfsdLseek(int fd0, long offset0, int whence0)
{
	SeekRequest req;
	long r;
	req.fd = fd0;
	req.offset = offset0;
	req.whence = whence0;
	fsd_lock();
	fsd_sendcmd(FSD_LSEEK, &req, sizeof(req));
	r = fsd_reply_seek();
	fsd_unlock();
	return r;
}

long long scepfsdLseek64(int fd0, long long offset0, int whence0)
{
	Seek64Request req;
	long long r;
	req.fd = fd0;
	req.offset = offset0;
	req.whence = whence0;
	fsd_lock();
	fsd_sendcmd(FSD_LSEEK64, &req, sizeof(req));
	r = fsd_reply_seek64();
	fsd_unlock();
	return r;
}

int scepfsdRead(int fd, void *buf0, unsigned int size0)
{
	void *buf = buf0;
	unsigned int size = size0;
	int total = 0;
	int n;
	IoRequest req;

	if (g_fsdMaxChunk < size) {
		do {
			n = scepfsdRead(fd, buf, g_fsdMaxChunk);
			if (n < 0)
				return n;
			buf = (char *)buf + n;
			size -= n;
			total += n;
			if (n < g_fsdMaxChunk)
				return total;
		} while (g_fsdMaxChunk < size);
	}

	req.fd = fd;
	req.buf = buf;
	req.size = size;
	fsd_lock();
	fsd_sendcmd(FSD_READ, &req, sizeof(req));
	n = fsd_reply();
	if (buf)
		memcpy(buf, g_fsdShmBuf, size);
	fsd_unlock();
	return n < 0 ? n : total + n;
}

int scepfsdWrite(int fd, const void *buf0, unsigned int size0)
{
	const void *buf = buf0;
	unsigned int size = size0;
	int total = 0;
	int n;
	IoRequest req;

	if (g_fsdMaxChunk < size) {
		do {
			n = scepfsdWrite(fd, buf, g_fsdMaxChunk);
			if (n < 0)
				return n;
			buf = (const char *)buf + n;
			size -= n;
			total += n;
			if (n < g_fsdMaxChunk)
				return total;
		} while (g_fsdMaxChunk < size);
	}

	req.fd = fd;
	req.buf = (void *)buf;
	req.size = size;
	fsd_lock();
	if (buf)
		memcpy(g_fsdShmBuf, buf, size);
	fsd_sendcmd(FSD_WRITE, &req, sizeof(req));
	n = fsd_reply();
	fsd_unlock();
	return n < 0 ? n : total + n;
}

int scepfsdClose(int fd0)
{
	int fd = fd0;
	int r;
	fsd_lock();
	fsd_sendcmd(FSD_CLOSE, &fd, sizeof(fd));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdDopen(const char *path)
{
	Path buf;
	int r;
	strcpy(buf, path);
	fsd_lock();
	fsd_sendcmd(FSD_DOPEN, buf, sizeof(buf));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdDread(int fd0, void *dirent)
{
	int fd = fd0;
	DreadRequest req;
	int r;
	req.fd = fd;
	req.dirent = dirent;
	fsd_lock();
	fsd_sendcmd(FSD_DREAD, &req, sizeof(req));
	r = fsd_reply();
	*(fsd_dirent_bytes *)dirent = *(fsd_dirent_bytes *)g_fsdShmBuf;
	fsd_unlock();
	return r;
}

int scepfsdDclose(int fd0)
{
	int fd = fd0;
	int r;
	fsd_lock();
	fsd_sendcmd(FSD_DCLOSE, &fd, sizeof(fd));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdChstat(const char *path, void *stat0, unsigned int statmask0)
{
	void *stat = stat0;
	unsigned int statmask = statmask0;
	StatRequest req;
	int r;
	strcpy(req.path, path);
	req.stat = stat;
	req.mask = statmask;
	fsd_lock();
	if (stat)
		*(fsd_stat_bytes *)g_fsdShmBuf = *(fsd_stat_bytes *)stat;
	fsd_sendcmd(FSD_CHSTAT, &req, sizeof(req));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdGetstat(const char *path, void *stat0)
{
	void *stat = stat0;
	struct {
		Path path;
		void *stat;
	} req; /* a StatRequest without the mask */
	int r;
	strcpy(req.path, path);
	req.stat = stat;
	fsd_lock();
	fsd_sendcmd(FSD_GETSTAT, &req, sizeof(req));
	r = fsd_reply();
	if (stat)
		*(fsd_stat_bytes *)stat = *(fsd_stat_bytes *)g_fsdShmBuf;
	fsd_unlock();
	return r;
}

int scepfsdMkdir(const char *path, int mode0)
{
	int mode = mode0;
	MkdirRequest req;
	int r;
	strcpy(req.path, path);
	req.mode = mode;
	fsd_lock();
	fsd_sendcmd(FSD_MKDIR, &req, sizeof(req));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdRmdir(const char *path)
{
	Path buf;
	int r;
	strcpy(buf, path);
	fsd_lock();
	fsd_sendcmd(FSD_RMDIR, buf, sizeof(buf));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdChdir(const char *path)
{
	Path buf;
	int r;
	strcpy(buf, path);
	fsd_lock();
	fsd_sendcmd(FSD_CHDIR, buf, sizeof(buf));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdRemove(const char *path)
{
	Path buf;
	int r;
	strcpy(buf, path);
	fsd_lock();
	fsd_sendcmd(FSD_REMOVE, buf, sizeof(buf));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdRename(const char *oldpath, const char *newpath)
{
	LinkRequest req;
	int r;
	strcpy(req.from, oldpath);
	strcpy(req.to, newpath);
	fsd_lock();
	fsd_sendcmd(FSD_RENAME, &req, sizeof(req));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdIoctl(int fd0, int cmd0, int arg0)
{
	IoctlRequest req;
	int r;
	req.fd = fd0;
	req.cmd = cmd0;
	req.arg = arg0;
	fsd_lock();
	fsd_sendcmd(FSD_IOCTL, &req, sizeof(req));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdIoctl2(int fd, int subcmd, void *arg0, int arglen0, void *buf, int buflen)
{
	int arglen = arglen0;
	void *arg = arg0;
	int r;

	if (subcmd != HIOCXFER) {
		Ioctl2Request req;
		req.fd = fd;
		req.cmd = subcmd;
		req.arg = arg;
		req.arglen = arglen;
		req.buf = buf;
		req.buflen = buflen;
		fsd_lock();
		if (arg && arglen)
			memcpy(g_fsdShmBuf, arg, arglen);
		fsd_sendcmd(FSD_IOCTL2, &req, sizeof(req));
		r = fsd_reply();
		if (buf && buflen)
			memcpy(buf, g_fsdShmBuf, buflen);
		fsd_unlock();
		return r;
	} else {
		struct hdd_xfer *p = (struct hdd_xfer *)arg;
		int sectors = p->size;
		void *ptr = p->buf;
		int bytes = sectors * APA_SECTOR_SIZE;
		XferRequest req2;
		int t;

		if (ptr == 0 || FSD_SHM_SIZE < bytes)
			return -EINVAL;

		req2.fd = fd;
		req2.transfer.sub = p->sub;
		req2.transfer.sector = p->sector;
		req2.transfer.size = sectors;
		req2.transfer.mode = p->mode;
		req2.transfer.buf = ptr;

		fsd_lock();
		memcpy(g_fsdShmBuf, ptr, bytes);
		fsd_sendcmd(FSD_XFER, &req2, sizeof(req2));
		t = fsd_reply();
		memcpy(ptr, g_fsdShmBuf, bytes);
		r = t;
		fsd_unlock();
		return r;
	}
}

int scepfsdSymlink(const char *target, const char *linkpath)
{
	LinkRequest req;
	int r;
	strcpy(req.from, target);
	strcpy(req.to, linkpath);
	fsd_lock();
	fsd_sendcmd(FSD_SYMLINK, &req, sizeof(req));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdReadlink(const char *path, char *buf0, int bufsize0)
{
	char *buf = buf0;
	int bufsize = bufsize0;
	ReadlinkRequest req;
	int r;
	strcpy(req.path, path);
	strcpy(req.buf, buf); /* NOTE: bug: meant req.buf = buf: writes through an uninitialized pointer */
	req.size = bufsize;
	fsd_lock();
	fsd_sendcmd(FSD_READLINK, &req, sizeof(req));
	r = fsd_reply();
	if (buf) {
		if (bufsize)
			memcpy(buf, g_fsdShmBuf, bufsize);
	}
	fsd_unlock();
	return r;
}

int scepfsdSync(const char *path, int flag0)
{
	int flag = flag0;
	SyncRequest req;
	int r;
	strcpy(req.path, path);
	req.flag = flag;
	fsd_lock();
	fsd_sendcmd(FSD_SYNC, &req, sizeof(req));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdFormat(const char *dev, const char *blockdev, void *arg0, unsigned int arglen0)
{
	void *arg = arg0;
	unsigned int arglen = arglen0;
	FormatRequest req;
	int r;
	strcpy(req.dev, dev);
	strcpy(req.blockdev, blockdev);
	req.arg = arg;
	req.len = arglen;
	fsd_lock();
	if (arg && arglen)
		memcpy(g_fsdShmBuf, arg, arglen);
	fsd_sendcmd(FSD_FORMAT, &req, sizeof(req));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdMount(const char *fs, const char *partition, int flags0, void *data0, unsigned int datalen0)
{
	int flags = flags0;
	void *data = data0;
	unsigned int datalen = datalen0;
	MountRequest req;
	int r;
	strcpy(req.fs, fs);
	strcpy(req.partition, partition);
	req.flags = flags;
	req.data = data;
	req.len = datalen;
	fsd_lock();
	if (data && datalen)
		memcpy(g_fsdShmBuf, data, datalen);
	fsd_sendcmd(FSD_MOUNT, &req, sizeof(req));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdUmount(const char *fs)
{
	Path buf;
	int r;
	strcpy(buf, fs);
	fsd_lock();
	fsd_sendcmd(FSD_UMOUNT, buf, sizeof(buf));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdDevctl(const char *name, int cmd0, void *args0, unsigned int arglen0, void *buf0, unsigned int buflen0)
{
	int cmd = cmd0;
	void *args = args0;
	unsigned int arglen = arglen0;
	void *buf = buf0;
	unsigned int buflen = buflen0;
	DevctlRequest req;
	int r;
	strcpy(req.path, name);
	req.cmd = cmd;
	req.arg = args;
	req.arglen = arglen;
	req.buf = buf;
	req.buflen = buflen;
	fsd_lock();
	if (args && arglen)
		memcpy(g_fsdShmBuf, args, arglen);
	fsd_sendcmd(FSD_DEVCTL, &req, sizeof(req));
	r = fsd_reply();
	if (buf && buflen)
		memcpy(buf, g_fsdShmBuf, buflen);
	fsd_unlock();
	return r;
}

int scepfsdSetReadAhead(int val0)
{
	int val = val0;
	int r;
	fsd_lock();
	fsd_sendcmd(FSD_SET_READ_AHEAD, &val, sizeof(val));
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdGetReadAhead(void)
{
	int r;
	fsd_lock();
	fsd_sendcmd(FSD_GET_READ_AHEAD, 0, 0);
	r = fsd_reply();
	fsd_unlock();
	return r;
}

int scepfsdGetMountPoint(const char *partition, char *buf0)
{
	char *buf = buf0;
	Path req;
	int r;
	strcpy(req, partition);
	fsd_lock();
	fsd_sendcmd(FSD_GET_MOUNT_POINT, req, sizeof(req));
	r = fsd_reply();
	if (buf)
		strcpy(buf, g_fsdShmBuf);
	fsd_unlock();
	return r;
}

/* The public scepfs* names are weak aliases, so another implementation of the
   scepfs interface can replace this client without touching the callers. */
extern __typeof(scepfsdInit) scepfsInit __attribute__((weak, alias("scepfsdInit")));
extern __typeof(scepfsdExit) scepfsExit __attribute__((weak, alias("scepfsdExit")));
extern __typeof(scepfsdOpen) scepfsOpen __attribute__((weak, alias("scepfsdOpen")));
extern __typeof(scepfsdLseek) scepfsLseek __attribute__((weak, alias("scepfsdLseek")));
extern __typeof(scepfsdLseek64) scepfsLseek64 __attribute__((weak, alias("scepfsdLseek64")));
extern __typeof(scepfsdRead) scepfsRead __attribute__((weak, alias("scepfsdRead")));
extern __typeof(scepfsdWrite) scepfsWrite __attribute__((weak, alias("scepfsdWrite")));
extern __typeof(scepfsdClose) scepfsClose __attribute__((weak, alias("scepfsdClose")));
extern __typeof(scepfsdDopen) scepfsDopen __attribute__((weak, alias("scepfsdDopen")));
extern __typeof(scepfsdDread) scepfsDread __attribute__((weak, alias("scepfsdDread")));
extern __typeof(scepfsdDclose) scepfsDclose __attribute__((weak, alias("scepfsdDclose")));
extern __typeof(scepfsdChstat) scepfsChstat __attribute__((weak, alias("scepfsdChstat")));
extern __typeof(scepfsdGetstat) scepfsGetstat __attribute__((weak, alias("scepfsdGetstat")));
extern __typeof(scepfsdMkdir) scepfsMkdir __attribute__((weak, alias("scepfsdMkdir")));
extern __typeof(scepfsdRmdir) scepfsRmdir __attribute__((weak, alias("scepfsdRmdir")));
extern __typeof(scepfsdChdir) scepfsChdir __attribute__((weak, alias("scepfsdChdir")));
extern __typeof(scepfsdRemove) scepfsRemove __attribute__((weak, alias("scepfsdRemove")));
extern __typeof(scepfsdRename) scepfsRename __attribute__((weak, alias("scepfsdRename")));
extern __typeof(scepfsdIoctl) scepfsIoctl __attribute__((weak, alias("scepfsdIoctl")));
extern __typeof(scepfsdIoctl2) scepfsIoctl2 __attribute__((weak, alias("scepfsdIoctl2")));
extern __typeof(scepfsdSymlink) scepfsSymlink __attribute__((weak, alias("scepfsdSymlink")));
extern __typeof(scepfsdReadlink) scepfsReadlink __attribute__((weak, alias("scepfsdReadlink")));
extern __typeof(scepfsdSync) scepfsSync __attribute__((weak, alias("scepfsdSync")));
extern __typeof(scepfsdFormat) scepfsFormat __attribute__((weak, alias("scepfsdFormat")));
extern __typeof(scepfsdMount) scepfsMount __attribute__((weak, alias("scepfsdMount")));
extern __typeof(scepfsdUmount) scepfsUmount __attribute__((weak, alias("scepfsdUmount")));
extern __typeof(scepfsdDevctl) scepfsDevctl __attribute__((weak, alias("scepfsdDevctl")));
extern __typeof(scepfsdSetReadAhead) scepfsSetReadAhead __attribute__((weak, alias("scepfsdSetReadAhead")));
extern __typeof(scepfsdGetReadAhead) scepfsGetReadAhead __attribute__((weak, alias("scepfsdGetReadAhead")));
extern __typeof(scepfsdGetMountPoint) scepfsGetMountPoint __attribute__((weak, alias("scepfsdGetMountPoint")));
