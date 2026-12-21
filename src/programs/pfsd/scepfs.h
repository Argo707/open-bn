/*
 * File and partition operations exported by the Linux port of the IOP drivers.
 */

#ifndef SCEPFS_H
#define SCEPFS_H

int scepfsInit(void);
void scepfsExit(void);
int scepfsOpen(const char *path, int flags, ...);
int scepfsClose(int fd);
long scepfsLseek(int fd, long offset, int whence);
long long scepfsLseek64(int fd, long long offset, int whence);
int scepfsRead(int fd, void *buf, unsigned int size);
int scepfsWrite(int fd, const void *buf, unsigned int size);
int scepfsIoctl(int fd, int cmd, int arg);
int scepfsIoctl2(int fd, int cmd, void *arg, int arglen, void *buf, int buflen);
int scepfsDopen(const char *path);
int scepfsDread(int fd, void *buf);
int scepfsDclose(int fd);
int scepfsRemove(const char *path);
int scepfsMkdir(const char *path, int mode);
int scepfsRmdir(const char *path);
int scepfsGetstat(const char *path, void *stat);
int scepfsChstat(const char *path, void *stat, unsigned int mask);
int scepfsFormat(const char *dev, const char *blockdev, void *arg, unsigned int arglen);
int scepfsRename(const char *from, const char *to);
int scepfsSymlink(const char *target, const char *path);
int scepfsChdir(const char *path);
int scepfsSync(const char *path, int flag);
int scepfsMount(const char *fs, const char *dev, int flags, void *data, unsigned int len);
int scepfsUmount(const char *fs);
int scepfsDevctl(const char *path, int cmd, void *arg, unsigned int arglen, void *buf, unsigned int buflen);
int scepfsReadlink(const char *path, char *buf, int size);
int scepfsSetReadAhead(int value);
int scepfsGetReadAhead(void);

#endif
