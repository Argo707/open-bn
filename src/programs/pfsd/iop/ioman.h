/*
 * IOP device callbacks, file descriptors and directory records.
 */

#ifndef IOP_IOMAN_H
#define IOP_IOMAN_H

#include <sys/types.h>
#include "iop.h"
#include "scepfs.h"

struct _iop_device;

/* an open file of a device */
typedef struct _iop_file {
	int mode;
	int unit;
	struct _iop_device *device;
	void *privdata;
} iop_file_t;

typedef struct _iop_device {
	const char *name;
	u_int type;             /* IOP_DT_* */
	u_int version;
	const char *desc;
	struct _iop_device_ops *ops;
} iop_device_t;

/* the operations of a device, in the order the calls index them */
typedef struct _iop_device_ops {
	int (*init)(iop_device_t *dev);
	int (*deinit)(iop_device_t *dev);
	int (*format)(iop_file_t *f, const char *dev, const char *blockdev, void *arg, int arglen);
	int (*open)(iop_file_t *f, const char *name, int flags, int mode);
	int (*close)(iop_file_t *f);
	int (*read)(iop_file_t *f, void *ptr, int size);
	int (*write)(iop_file_t *f, void *ptr, int size);
	int (*lseek)(iop_file_t *f, int offset, int whence);
	int (*ioctl)(iop_file_t *f, int cmd, void *param);
	int (*remove)(iop_file_t *f, const char *name);
	int (*mkdir)(iop_file_t *f, const char *path, int mode);
	int (*rmdir)(iop_file_t *f, const char *path);
	int (*dopen)(iop_file_t *f, const char *path);
	int (*dclose)(iop_file_t *f);
	int (*dread)(iop_file_t *f, void *buf);
	int (*getstat)(iop_file_t *f, const char *name, void *stat);
	int (*chstat)(iop_file_t *f, const char *name, void *stat, u_int mask);
	int (*rename)(iop_file_t *f, const char *old, const char *new);
	int (*chdir)(iop_file_t *f, const char *name);
	int (*sync)(iop_file_t *f, const char *dev, int flag);
	int (*mount)(iop_file_t *f, const char *fsname, const char *devname, int flag, void *arg, int arglen);
	int (*umount)(iop_file_t *f, const char *fsname);
	long long (*lseek64)(iop_file_t *f, long long offset, int whence);
	int (*devctl)(iop_file_t *f, const char *name, int cmd, void *arg, u_int arglen, void *buf, u_int buflen);
	int (*symlink)(iop_file_t *f, const char *old, const char *new);
	int (*readlink)(iop_file_t *f, const char *path, char *buf, u_int buflen);
	int (*ioctl2)(iop_file_t *f, int cmd, void *arg, u_int arglen, void *buf, u_int buflen);
} iop_device_ops_t;

/* iop_device_t type */
#define IOP_DT_CHAR         0x00000001  /* a character device: a console, a terminal */
#define IOP_DT_FS           0x00000010
#define IOP_DT_FSEXT        0x10000000  /* the operations past chstat are there */

int AddDrv(iop_device_t *device);
int DelDrv(const char *name);

/* the flags of open() */
#define O_RDONLY            0x0001
#define O_WRONLY            0x0002
#define O_RDWR              0x0003
#define O_DIROPEN           0x0008      /* the call is dopen() */
#define O_APPEND            0x0100
#define O_CREAT             0x0200
#define O_TRUNC             0x0400
#define O_EXCL              0x0800

/* what getstat() and dread() return */
struct stat {
	u_int st_mode;
	u_int st_attr;
	u_int st_size;
	u_char st_ctime[8];
	u_char st_atime[8];
	u_char st_mtime[8];
	u_int st_hisize;
	u_int st_private[6];
};

/* st_mode */
#define FIO_S_IFMT          0xf000      /* the type of the file */
#define FIO_S_IFDIR         0x1000
#define FIO_S_IFREG         0x2000
#define FIO_S_IFLNK         0x4000
#define FIO_S_IRUSR         0x0100
#define FIO_S_IXUSR         0x0040
#define FIO_S_IRGRP         0x0020
#define FIO_S_IXGRP         0x0008
#define FIO_S_IROTH         0x0004
#define FIO_S_IXOTH         0x0001

/* the mask of chstat(): what of the stat it sets */
#define FIO_CST_MODE        0x0001
#define FIO_CST_ATTR        0x0002
#define FIO_CST_SIZE        0x0004
#define FIO_CST_CT          0x0008
#define FIO_CST_AT          0x0010
#define FIO_CST_MT          0x0020
#define FIO_CST_PRVT        0x0040

struct dirent {
	struct stat d_stat;
	char d_name[256];
	void *d_private;
};

/* mount() flag */
#define SCE_MT_RDWR         0x00
#define SCE_MT_RDONLY       0x01
#define SCE_MT_ROBUST       0x02        /* every change written through at once */
#define SCE_MT_ERRCHECK     0x04        /* refuse a file system marked with an error */

int GetDevType(int fd);

#endif
