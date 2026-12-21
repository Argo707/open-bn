/*
 * IOP file descriptors and device dispatch. Path operations borrow a free
 * descriptor for the duration of a call. Opening a file keeps it until close.
 */

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "sysclib.h"
#include "ioperrno.h"
#include "ioman.h"
#include "iopctype.h"

#define MAX_DEVICES 16
#define MAX_FILES 32
#define RESERVED ((iop_device_t *)-20) /* allocated, waiting for a device */
#define BAD_PATH ((const char *)-1)
#define DT_OPS_MASK 0xf0000000 /* the top bits of a device type: which set of operations it has */
#define EXTENDED(dev) (((dev)->type & DT_OPS_MASK) == IOP_DT_FSEXT)

/* The calls that share one routine. dirOp() needs an extended device for those with EXT_OP; linkOp() always needs one. */
enum {
	CHANGE_STAT = 1,
	GET_STAT = 2,
	EXT_OP = 0x100,
	CHANGE_DIR = EXT_OP | 3,
	MAKE_DIR = 4,
	REMOVE_DIR = 5,
	SYNC = EXT_OP | 6,
	RENAME = 7,
	SYMLINK = 8
};

static char seekError[] = "invalid lseek arg\r\n";
static char unsupported[] = "io request for unsupported operation\r\n"; /* unused, but part of the layout */
static int maxDevices = MAX_DEVICES;
static int devicesChanged = 1;
static iop_device_t *devices[MAX_DEVICES];
static iop_file_t files[MAX_FILES];

static iop_file_t *allocFile(void);
static iop_file_t *getFile(int fd);
static const char *parsePath(const char *path, iop_device_t **device, int *unit);
static void showDevices(void);
static int dirOp(int op, const char *path, int arg);

#define IO_ERROR(err) (errno = (err), -(err))

static inline int ioResult(int result)
{
	if (result < 0)
		errno = -result;
	return result;
}

static inline int releaseFile(iop_file_t *file, int error)
{
	errno = error;
	file->device = NULL;
	return -error;
}

/* A successful path operation returns zero and releases its temporary descriptor. */
static inline int finishOp(iop_file_t *file, int result)
{
	file->mode = 0;
	file->device = NULL;
	if (result >= 0)
		return 0;
	errno = -result;
	return result;
}

int scepfsOpen(const char *path, int flags, ...)
{
	iop_file_t *file;
	const char *localPath;
	iop_device_t *device;
	int unit, mode, result;
	va_list ap;

	va_start(ap, flags);
	mode = va_arg(ap, int);
	va_end(ap);
	file = allocFile();
	if (!file)
		return IO_ERROR(EMFILE);
	localPath = parsePath(path, &device, &unit);
	if (localPath == BAD_PATH)
		return releaseFile(file, ENODEV);
	file->unit = unit;
	file->mode = flags;
	file->device = device;
	result = device->ops->open(file, localPath, flags, mode);
	if (result < 0)
		return releaseFile(file, -result);
	return file - files;
}

long scepfsLseek(int fd, long offset, int whence)
{
	iop_file_t *file = getFile(fd);
	long result;

	if (!file)
		return IO_ERROR(EBADF);
	switch (whence) {
	case SEEK_SET:
	case SEEK_CUR:
	case SEEK_END:
		result = file->device->ops->lseek(file, offset, whence);
		if (result < 0)
			errno = -result;
		break;
	default:
		printf(seekError);
		return IO_ERROR(EINVAL);
	}
	return result;
}

long long scepfsLseek64(int fd, long long offset, int whence)
{
	iop_file_t *file = getFile(fd);
	long long result;

	if (!file)
		return IO_ERROR(EBADF);
	if (!EXTENDED(file->device))
		return IO_ERROR(EUNSUP);
	switch (whence) {
	case SEEK_SET:
	case SEEK_CUR:
	case SEEK_END:
		result = file->device->ops->lseek64(file, offset, whence);
		if (result < 0)
			errno = -result;
		break;
	default:
		printf(seekError);
		return IO_ERROR(EINVAL);
	}
	return result;
}

int scepfsRead(int fd, void *buf, unsigned int size)
{
	iop_file_t *file = getFile(fd);

	if (!file || !(file->mode & O_RDONLY))
		return IO_ERROR(EBADF);
	return ioResult(file->device->ops->read(file, buf, size));
}

int scepfsWrite(int fd, const void *buf, unsigned int size)
{
	iop_file_t *file = getFile(fd);

	if (!file || !(file->mode & O_WRONLY))
		return IO_ERROR(EBADF);
	return ioResult(file->device->ops->write(file, (void *)buf, size));
}

int scepfsClose(int fd)
{
	iop_file_t *file = getFile(fd);
	int result;

	if (!file)
		return IO_ERROR(EBADF);
	if (!(file->mode & O_DIROPEN))
		result = file->device->ops->close(file);
	else
		result = file->device->ops->dclose(file);
	file->mode = 0;
	file->device = NULL;
	return ioResult(result);
}

int scepfsDclose(int fd)
{
	return scepfsClose(fd);
}

int scepfsIoctl(int fd, int cmd, int arg)
{
	iop_file_t *file = getFile(fd);

	if (!file)
		return IO_ERROR(EBADF);
	return ioResult(file->device->ops->ioctl(file, cmd, (void *)arg));
}

int scepfsIoctl2(int fd, int cmd, void *arg, int arglen, void *buf, int buflen)
{
	iop_file_t *file = getFile(fd);

	if (!file)
		return IO_ERROR(EBADF);
	if (!EXTENDED(file->device))
		return IO_ERROR(EUNSUP);
	return ioResult(file->device->ops->ioctl2(file, cmd, arg, arglen, buf, buflen));
}

int scepfsDopen(const char *path)
{
	iop_file_t *file = allocFile();
	const char *localPath;
	iop_device_t *device;
	int unit, result;

	if (!file)
		return IO_ERROR(EMFILE);
	localPath = parsePath(path, &device, &unit);
	if (localPath == BAD_PATH)
		return releaseFile(file, ENODEV);
	file->unit = unit;
	file->mode = O_DIROPEN;
	file->device = device;
	result = device->ops->dopen(file, localPath);
	if (result < 0)
		return releaseFile(file, -result);
	return file - files;
}

int scepfsDread(int fd, void *buf)
{
	iop_file_t *file = getFile(fd);

	if (!file || !(file->mode & O_DIROPEN))
		return IO_ERROR(EBADF);
	return ioResult(file->device->ops->dread(file, buf));
}

int scepfsRemove(const char *path)
{
	iop_file_t *file = allocFile();
	const char *localPath;
	iop_device_t *device;
	int unit;

	if (!file)
		return IO_ERROR(EMFILE);
	localPath = parsePath(path, &device, &unit);
	if (localPath == BAD_PATH)
		return releaseFile(file, ENODEV);
	file->unit = unit;
	file->device = device;
	return finishOp(file, device->ops->remove(file, localPath));
}

int scepfsMkdir(const char *path, int mode)
{
	return dirOp(MAKE_DIR, path, mode);
}

int scepfsRmdir(const char *path)
{
	return dirOp(REMOVE_DIR, path, 0);
}

static int statOp(int op, const char *path, void *stat, unsigned int mask)
{
	iop_file_t *file = allocFile();
	const char *localPath;
	iop_device_t *device;
	int unit, result;

	if (!file)
		return IO_ERROR(EMFILE);
	localPath = parsePath(path, &device, &unit);
	if (localPath == BAD_PATH)
		return releaseFile(file, ENODEV);
	file->unit = unit;
	file->device = device;
	if (op == CHANGE_STAT)
		result = device->ops->chstat(file, localPath, stat, mask);
	else if (op == GET_STAT)
		result = device->ops->getstat(file, localPath, stat);
	else
		result = ENODEV;
	return finishOp(file, result);
}

int scepfsGetstat(const char *path, void *stat)
{
	return statOp(GET_STAT, path, stat, 0);
}

int scepfsChstat(const char *path, void *stat, unsigned int mask)
{
	return statOp(CHANGE_STAT, path, stat, mask);
}

int scepfsFormat(const char *dev, const char *blockdev, void *arg, unsigned int arglen)
{
	iop_file_t *file = allocFile();
	const char *localPath;
	iop_device_t *device;
	int unit;

	if (!file)
		return IO_ERROR(EMFILE);
	localPath = parsePath(dev, &device, &unit);
	if (localPath == BAD_PATH)
		return releaseFile(file, ENODEV);
	file->unit = unit;
	file->device = device;
	return finishOp(file, device->ops->format(file, localPath, blockdev, arg, arglen));
}

/* An unqualified destination belongs to the source device and unit. */
static int linkOp(int op, const char *from, const char *to)
{
	iop_file_t *file = allocFile();
	const char *localPath, *toPath;
	iop_device_t *device, *toDevice;
	int unit, toUnit, result;

	if (!file)
		return IO_ERROR(EMFILE);
	localPath = parsePath(from, &device, &unit);
	if (localPath == BAD_PATH)
		return releaseFile(file, ENODEV);
	if (index(to, ':')) {
		toPath = parsePath(to, &toDevice, &toUnit);
		if (toPath == BAD_PATH || toDevice != device || unit != toUnit)
			return releaseFile(file, EXDEV);
	} else
		toPath = to;
	if (!EXTENDED(device))
		return releaseFile(file, EUNSUP);
	file->unit = unit;
	file->device = device;
	if (op == RENAME)
		result = device->ops->rename(file, localPath, toPath);
	else if (op == SYMLINK)
		result = device->ops->symlink(file, localPath, toPath);
	else
		result = ENODEV;
	return finishOp(file, result);
}

int scepfsRename(const char *from, const char *to)
{
	return linkOp(RENAME, from, to);
}

int scepfsSymlink(const char *target, const char *path)
{
	return linkOp(SYMLINK, target, path);
}

int scepfsChdir(const char *path)
{
	return dirOp(CHANGE_DIR, path, 0);
}

static int dirOp(int op, const char *path, int arg)
{
	iop_file_t *file = allocFile();
	const char *localPath;
	iop_device_t *device;
	int unit, result;

	if (!file)
		return IO_ERROR(EMFILE);
	localPath = parsePath(path, &device, &unit);
	if (localPath == BAD_PATH)
		return releaseFile(file, ENODEV);
	if ((op & EXT_OP) && !EXTENDED(device))
		return releaseFile(file, EUNSUP);
	file->unit = unit;
	file->device = device;
	if (op == CHANGE_DIR)
		result = device->ops->chdir(file, localPath);
	else if (op == MAKE_DIR)
		result = device->ops->mkdir(file, localPath, arg);
	else if (op == REMOVE_DIR)
		result = device->ops->rmdir(file, localPath);
	else if (op == SYNC)
		result = device->ops->sync(file, localPath, arg);
	else
		result = ENODEV;
	return finishOp(file, result);
}

int scepfsSync(const char *path, int flag)
{
	return dirOp(SYNC, path, flag);
}

int scepfsMount(const char *fs, const char *dev, int flags, void *data, unsigned int len)
{
	iop_file_t *file = allocFile();
	const char *localPath;
	iop_device_t *device;
	int unit;

	if (!file)
		return IO_ERROR(EMFILE);
	localPath = parsePath(fs, &device, &unit);
	if (localPath == BAD_PATH)
		return releaseFile(file, ENODEV);
	if (!EXTENDED(device))
		return releaseFile(file, EUNSUP);
	file->unit = unit;
	file->device = device;
	return finishOp(file, device->ops->mount(file, localPath, dev, flags, data, len));
}

int scepfsUmount(const char *fs)
{
	iop_file_t *file = allocFile();
	const char *localPath;
	iop_device_t *device;
	int unit;

	if (!file)
		return IO_ERROR(EMFILE);
	localPath = parsePath(fs, &device, &unit);
	if (localPath == BAD_PATH)
		return releaseFile(file, ENODEV);
	if (!EXTENDED(device))
		return releaseFile(file, EUNSUP);
	file->unit = unit;
	file->device = device;
	return finishOp(file, device->ops->umount(file, localPath));
}

int scepfsDevctl(const char *path, int cmd, void *arg, unsigned int arglen, void *buf, unsigned int buflen)
{
	iop_file_t *file = allocFile();
	const char *localPath;
	iop_device_t *device;
	int unit, result;

	if (!file)
		return IO_ERROR(EMFILE);
	localPath = parsePath(path, &device, &unit);
	if (localPath == BAD_PATH)
		return releaseFile(file, ENODEV);
	if (!EXTENDED(device))
		return releaseFile(file, EUNSUP);
	file->unit = unit;
	file->device = device;
	result = device->ops->devctl(file, localPath, cmd, arg, arglen, buf, buflen);
	file->mode = 0;
	file->device = NULL;
	return ioResult(result);
}

int scepfsReadlink(const char *path, char *buf, int size)
{
	iop_file_t *file = allocFile();
	const char *localPath;
	iop_device_t *device;
	int unit, result;

	if (!file)
		return IO_ERROR(EMFILE);
	localPath = parsePath(path, &device, &unit);
	if (localPath == BAD_PATH)
		return releaseFile(file, ENODEV);
	if (!EXTENDED(device))
		return releaseFile(file, EUNSUP);
	file->unit = unit;
	file->device = device;
	result = device->ops->readlink(file, localPath, buf, size);
	file->mode = 0;
	file->device = NULL;
	return ioResult(result);
}

/* Reports a driver error and leaves the caller to handle it. */
static void ioAbort(const char *message, const char *arg)
{
	printf("ioabort exit:%s %s\n", message, arg);
}

static iop_file_t *allocFile(void)
{
	iop_file_t *file;

	for (file = files; file < files + MAX_FILES; file++) {
		if (!file->device) {
			file->device = RESERVED;
			return file;
		}
	}
	ioAbort("out of file descriptors", "[too many open]");
	return NULL;
}

static iop_file_t *getFile(int fd)
{
	if ((unsigned)fd >= MAX_FILES)
		return NULL;
	if (!files[fd].device)
		return NULL;
	return &files[fd];
}

static iop_device_t *findDevice(const char *name)
{
	int i;

	for (i = 0; i < maxDevices; i++) {
		iop_device_t *device = devices[i];

		if (device && device->name && !strcmp(device->name, name))
			return device;
	}
	printf("Unknown device '%s'\n", name);
	showDevices();
	return NULL;
}

/* Splits a prefix such as "pfs2:" into the driver name and unit number. */
static const char *parsePath(const char *path, iop_device_t **device, int *unit)
{
	char name[32], *end;
	const char *colon;
	int len;

	while (*path == ' ')
		path++;
	colon = index(path, ':');
	if (!colon) {
		printf("Unknown device '%s'\n", path);
		return BAD_PATH;
	}
	*unit = 0;
	len = colon - path;
	/* NOTE: bug: the prefix length is not bounded by the size of name. */
	strncpy(name, path, len);
	end = name + len;
	*end = 0;
	/* NOTE: bug: an empty or all-digit prefix reads before name. */
	if (isdigit(end[-1])) {
		while (isdigit(end[-1]))
			end--;
		*unit = strtol(end, NULL, 10);
	}
	*end = 0;
	*device = findDevice(name);
	if (!*device)
		return BAD_PATH;
	return colon + 1;
}

int AddDrv(iop_device_t *device)
{
	int i;

	for (i = 0; i < maxDevices; i++) {
		if (!devices[i]) {
			devices[i] = device;
			if (device->ops->init(device) < 0) {
				devices[i] = NULL;
				return -1;
			}
			devicesChanged = 1;
			return 0;
		}
	}
	return -1;
}

int DelDrv(const char *name)
{
	int i;

	for (i = 0; i < maxDevices; i++) {
		iop_device_t *device = devices[i];

		if (device && device->name && !strcmp(name, device->name)) {
			device->ops->deinit(device);
			devices[i] = NULL;
			return 0;
		}
	}
	return -1;
}

int GetDevType(int fd)
{
	iop_file_t *file = getFile(fd);

	if (!file)
		return IO_ERROR(EBADF);
	return file->device->type;
}

static void showDevices(void)
{
	int i;

	if (devicesChanged) {
		printf("Known devices are ");
		for (i = 0; i < maxDevices; i++) {
			iop_device_t *device = devices[i];

			if (device && device->name)
				printf(" %s:(%s) ", device->name, device->desc);
		}
		printf("\n");
	}
	devicesChanged = 0;
}
