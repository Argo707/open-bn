/*
 * PFS socket server. Each connection owns a set of file descriptors and
 * mount aliases. Several connections can share a mounted partition.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <poll.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
/* The kernel headers define the wait flags again. */
#undef WNOHANG
#undef WUNTRACED
#include <linux/capability.h>
#include "protocol.h"
#include "scepfs.h"

extern int capget(cap_user_header_t header, cap_user_data_t data);

#define MAX_CLIENTS 32
#define MAX_MOUNTS 32
#define MAX_FILES 32

typedef struct {
	int fd;
	int client;
	int mount; /* index in mounts, MAX_MOUNTS for a path outside the aliases */
} OpenFile;

/* A mount alias of one client. */
typedef struct {
	int client;      /* zero for a free slot */
	char *alias;     /* the device name the client mounted, "pfs0:" */
	char *device;    /* the PFS unit that holds the partition */
	char *partition; /* "hdd0:name", without options */
} Mount;

static int semId;
static int shmId;
static void *sharedMem; /* the buffers of the requests */
/* The client number in the logs is the socket descriptor. */
static struct pollfd clients[MAX_CLIENTS + 1];
static int listener;
static OpenFile files[MAX_FILES];
static Mount mounts[MAX_MOUNTS];
static int clientCount = 0;
static int fileCount = 0;
static int verbose = 0;

static void doClose(int *fd, int client);
static void doUmount(char *alias, int client);

static inline void reply(int client, int result)
{
	write(client, &result, sizeof(result));
}

static inline void reply64(int client, long long result)
{
	write(client, &result, sizeof(result));
}

static void initIpc(void)
{
	semId = semget(FSD_KEY, 1, IPC_CREAT | 0666);
	if (semId < 0) {
		perror("Can't create semaphore");
		exit(1);
	}
	if (semctl(semId, 0, SETVAL, 1) < 0) { /* starts unlocked */
		perror("semctl");
		exit(1);
	}
	shmId = shmget(FSD_KEY, FSD_SHM_SIZE, IPC_CREAT | 0666);
	if (shmId < 0) {
		perror("Can't create shared memory");
		exit(1);
	}
	sharedMem = shmat(shmId, NULL, 0);
	/* NOTE: bug: the pointer comparison misses the (void *)-1 error return. */
	if (sharedMem < 0) {
		perror("shmat");
		exit(1);
	}
}

static void removeIpc(void)
{
	semctl(semId, 0, IPC_RMID, 0);
	shmdt(sharedMem);
	shmctl(shmId, IPC_RMID, NULL);
	unlink(FSD_SOCKET);
}

static int freeMountSlot(void)
{
	int i;

	for (i = 0; i < MAX_MOUNTS; i++)
		if (!mounts[i].client)
			break;
	return i;
}

static void releaseMount(int index)
{
	mounts[index].client = 0;
	free(mounts[index].alias);
	free(mounts[index].device);
	free(mounts[index].partition);
}

static void showStatus(void)
{
	int i, mounted = 0;

	printf("MountList:");
	for (i = 0; i < MAX_MOUNTS; i++) {
		if (mounts[i].client) {
			if (!mounted)
				printf("\n");
			printf(" pid%2d %s(%s) --> %s\n", mounts[i].client, mounts[i].alias, mounts[i].device,
			    mounts[i].partition);
			mounted++;
		}
	}
	if (!mounted)
		printf(" No partition mounted.\n");
	if (!fileCount) {
		printf("OpenFile: No file inuse.\n");
		return;
	}
	printf("OpenFile:\n");
	for (i = 0; i < fileCount; i++) {
		int slot = files[i].mount;

		printf(" pid%2d fd%2d ", files[i].client, files[i].fd);
		if (slot < MAX_MOUNTS && mounts[slot].client)
			printf("(%s,%s)\n", mounts[slot].alias, mounts[slot].partition);
		else
			printf(": Invalid MountPoint???\n");
	}
}

/* Replaces the client prefix in place and rejects direct access to other clients' units. */
static char *resolvePath(char *path, int client)
{
	int i;

	for (i = 0; i < MAX_MOUNTS; i++) {
		if (mounts[i].client == client && !strncmp(path, mounts[i].alias, strlen(mounts[i].alias))) {
			int aliasLen = strlen(mounts[i].alias);
			int deviceLen = strlen(mounts[i].device);

			memmove(path + deviceLen, path + aliasLen, strlen(path) + 1 - aliasLen);
			memcpy(path, mounts[i].device, deviceLen);
			break;
		}
	}
	if (i == MAX_MOUNTS) {
		for (i = 0; i < MAX_MOUNTS; i++) {
			if (mounts[i].client && !strncmp(path, mounts[i].device, strlen(mounts[i].device))) {
				printf("pid%d requesting invalid filename '%s'\n", client, path);
				*path = 0;
			}
		}
	}
	return path;
}

/* Uses the untranslated path to keep the mount alias busy until close. */
static void recordFile(int fd, int client, char *path)
{
	int i = 0;

	do {
		if (mounts[i].client == client && !strncmp(path, mounts[i].alias, strlen(mounts[i].alias)))
			break;
	} while (++i < MAX_MOUNTS);
	if (i == MAX_MOUNTS && strncmp(path, "hdd", 3))
		printf("Invalid filename '%s', fd%d pid%d.\n", path, fd, client);
	files[fileCount].fd = fd;
	files[fileCount].client = client;
	files[fileCount].mount = i;
	fileCount++;
}

static void forgetFile(int fd, int client)
{
	int i;

	for (i = 0; i < fileCount; i++)
		if (files[i].fd == fd && files[i].client == client)
			break;
	for (; i < fileCount - 1; i++)
		files[i] = files[i + 1];
	fileCount--;
}

static int checkFd(int fd, int client)
{
	int i;

	for (i = 0; i < fileCount; i++)
		if (files[i].fd == fd && files[i].client == client)
			return fd;
	printf("pid%d requesting invalid fd%d access!\n", client, fd);
	return -1;
}

static int listenSocket(void)
{
	struct sockaddr_un addr;
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);

	if (fd < 0) {
		perror("socket");
		return -1;
	}
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	strcpy(addr.sun_path, FSD_SOCKET);
	unlink(FSD_SOCKET);
	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr.sun_family) + sizeof(FSD_SOCKET)) < 0) {
		perror("bind");
		return -1;
	}
	chmod(FSD_SOCKET, 0777);
	if (listen(fd, 5) < 0) {
		perror("listen");
		return -1;
	}
	signal(SIGPIPE, SIG_IGN);
	return fd;
}

static int peerPid(int fd)
{
	struct ucred cred;
	socklen_t len = sizeof(cred);

	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len)) {
		perror("getsockopt SO_PEERCRED");
		return -1;
	}
	return cred.pid;
}

static void acceptClient(void)
{
	struct sockaddr_un addr;
	struct __user_cap_header_struct header;
	struct __user_cap_data_struct caps;
	socklen_t len; /* NOTE: bug: accept expects the size of addr on entry. */
	int fd = accept(listener, (struct sockaddr *)&addr, &len);

	if (fd < 0) {
		perror("accept");
		return;
	}
	if (clientCount >= MAX_CLIENTS) {
		printf("Too many clients.\n");
		close(fd);
		return;
	}
	header.version = _LINUX_CAPABILITY_VERSION;
	header.pid = peerPid(fd);
	if (header.pid == -1 || capget(&header, &caps)) {
		perror("capget");
		close(fd);
		return;
	}
	if (!(caps.effective & (1 << CAP_SYS_RAWIO))) {
		printf("Client does not have capability. disconnecting.\n");
		close(fd);
		return;
	}
	/* The listening socket always follows the last client. */
	clients[clientCount].fd = fd;
	clients[clientCount].events = POLLIN;
	clientCount++;
	clients[clientCount].fd = listener;
	clients[clientCount].events = POLLIN;
}

/* Closing a file compacts the file table. Unmounting leaves a free slot. */
static void disconnectClient(int index)
{
	Path path;
	int fd;
	int i, first = 1;
	int client = clients[index].fd;

	for (i = 0; i < fileCount; i++) {
		if (files[i].client == client) {
			fd = files[i].fd;
			if (first) {
				first = 0;
				printf("%d terminated abnormally.\n", client);
			}
			printf("Cleanup: Close %d\n", files[i].fd);
			doClose(&fd, client);
			i--;
		}
	}
	for (i = 0; i < MAX_MOUNTS; i++) {
		if (mounts[i].client == client) {
			strcpy(path, mounts[i].alias);
			if (first) {
				first = 0;
				printf("%d terminated abnormally.\n", client);
			}
			printf("Cleanup: Unmount %s\n", path);
			doUmount(path, client);
		}
	}
	if (!first && verbose)
		showStatus();
	close(clients[index].fd);
	for (; index < clientCount; index++)
		clients[index] = clients[index + 1];
	clientCount--;
}

/* Partition options after the comma do not form part of the name. */
static inline void trimOptions(char *partition)
{
	char *comma = strchr(partition, ',');

	if (comma)
		*comma = 0;
}

#define RECORD_MOUNT(owner, request, mountedAs) { \
	int slot = freeMountSlot(); \
	mounts[slot].client = (owner); \
	mounts[slot].alias = strdup((request)->fs); \
	mounts[slot].device = strdup(mountedAs); \
	mounts[slot].partition = strdup((request)->partition); \
}

/* Maps a client's device name to the PFS unit that owns the partition. */
static void doMount(MountRequest *req, int client)
{
	char device[16];
	int result, i;

	trimOptions(req->partition);
	if (freeMountSlot() >= MAX_MOUNTS) {
		result = -EMFILE;
		goto done;
	}
	for (i = 0; i < MAX_MOUNTS; i++) {
		if (mounts[i].client == client && !strcmp(mounts[i].alias, req->fs)) {
			result = -EBUSY;
			goto done;
		}
	}
	result = scepfsMount(req->fs, req->partition, req->flags, req->data ? sharedMem : NULL, req->len);
	if (!result) {
		RECORD_MOUNT(client, req, req->fs);
	} else if (result == -EBUSY) {
		/* Reuse the partition if mounted, otherwise try the other units. */
		for (i = 0; i < MAX_MOUNTS; i++) {
			if (mounts[i].client && !strcmp(mounts[i].partition, req->partition)) {
				RECORD_MOUNT(client, req, mounts[i].device);
				result = 0;
				break;
			}
		}
		if (i == MAX_MOUNTS) {
			for (i = 0; i < MAX_MOUNTS; i++) {
				sprintf(device, "pfs%d:", i);
				result = scepfsMount(device, req->partition, req->flags, req->data ? sharedMem : NULL,
				    req->len);
				if (!result) {
					RECORD_MOUNT(client, req, device);
				}
				if (result != -EBUSY)
					break;
			}
		}
	}
done:
	reply(client, result);
}

#undef RECORD_MOUNT

/* Only the last client to release a unit unmounts the partition. */
static void doUmount(char *alias, int client)
{
	int slot, i, result;

	for (slot = 0; slot < MAX_MOUNTS; slot++)
		if (mounts[slot].client == client && !strcmp(alias, mounts[slot].alias))
			break;
	if (slot == MAX_MOUNTS) {
		printf("pid%d %s Unmount requested but not mounted.\n", client, alias);
		reply(client, -ENODEV);
		return;
	}
	for (i = 0; i < fileCount; i++) {
		if (files[i].mount == slot) {
			printf("pid%d %s %s Umount requested but there are still opened files.\n", client, alias,
			    mounts[slot].partition);
			showStatus();
			reply(client, -EBUSY);
			return;
		}
	}
	for (i = 0; i < MAX_MOUNTS; i++) {
		if (slot != i && mounts[i].client && !strcmp(mounts[slot].device, mounts[i].device)) {
			if (verbose)
				printf("pid%d %s %s Unmount requested but another process is using.\n", client, alias,
				    mounts[slot].partition);
			reply(client, 0);
			releaseMount(slot);
			if (verbose)
				showStatus();
			return;
		}
	}
	result = scepfsUmount(mounts[slot].device);
	reply(client, result);
	if (!result)
		releaseMount(slot);
}

static void doOpen(OpenRequest *req, int client)
{
	Path path;
	int fd;

	strcpy(path, req->path);
	fd = scepfsOpen(resolvePath(path, client), req->flags, req->mode);
	reply(client, fd);
	if (fd >= 0)
		recordFile(fd, client, req->path);
}

static void doDopen(char *name, int client)
{
	Path path;
	int fd;

	strcpy(path, name);
	fd = scepfsDopen(resolvePath(path, client));
	reply(client, fd);
	if (fd >= 0)
		recordFile(fd, client, name);
}

static void doClose(int *fd, int client)
{
	int result = scepfsClose(checkFd(*fd, client));

	if (!result)
		forgetFile(*fd, client);
	reply(client, result);
}

static void doDclose(int *fd, int client)
{
	int result = scepfsDclose(checkFd(*fd, client));

	if (!result)
		forgetFile(*fd, client);
	reply(client, result);
}

static void getMountPoint(char *partition, int client)
{
	char *buf = sharedMem;
	int i;

	trimOptions(partition);
	for (i = 0; i < MAX_MOUNTS; i++)
		if (mounts[i].client == client && !strcmp(partition, mounts[i].partition))
			break;
	if (i == MAX_MOUNTS) {
		*buf = 0;
		reply(client, -ENODEV);
		return;
	}
	strcpy(buf, mounts[i].alias);
	reply(client, 0);
}

/* The client holds the SysV semaphore until it has read the reply. */
static void dispatch(int index)
{
	Request req;
	int client;

	/* NOTE: bug: a short read can leave part of the request uninitialized. */
	if (read(clients[index].fd, &req, sizeof(req)) < 0) {
		perror("read");
		return;
	}
	client = clients[index].fd;
	switch (req.command) {
	case FSD_OPEN:
		doOpen(&req.args.open, client);
		break;
	case FSD_LSEEK:
		reply(client,
		    scepfsLseek(checkFd(req.args.seek.fd, client), req.args.seek.offset, req.args.seek.whence));
		break;
	case FSD_LSEEK64:
		reply64(client,
		    scepfsLseek64(checkFd(req.args.seek64.fd, client), req.args.seek64.offset, req.args.seek64.whence));
		break;
	case FSD_READ:
		reply(client,
		    scepfsRead(checkFd(req.args.io.fd, client), req.args.io.buf ? sharedMem : NULL, req.args.io.size));
		break;
	case FSD_WRITE:
		reply(client,
		    scepfsWrite(checkFd(req.args.io.fd, client), req.args.io.buf ? sharedMem : NULL, req.args.io.size));
		break;
	case FSD_CLOSE:
		doClose(&req.args.fd, client);
		break;
	case FSD_DOPEN:
		doDopen(req.args.path, client);
		break;
	case FSD_DREAD:
		reply(client,
		    scepfsDread(checkFd(req.args.dread.fd, client), req.args.dread.dirent ? sharedMem : NULL));
		break;
	case FSD_DCLOSE:
		doDclose(&req.args.fd, client);
		break;
	case FSD_CHSTAT:
		reply(client,
		    scepfsChstat(resolvePath(req.args.stat.path, client), req.args.stat.stat ? sharedMem : NULL,
		        req.args.stat.mask));
		break;
	case FSD_GETSTAT:
		reply(client,
		    scepfsGetstat(resolvePath(req.args.stat.path, client), req.args.stat.stat ? sharedMem : NULL));
		break;
	case FSD_MKDIR:
		reply(client, scepfsMkdir(resolvePath(req.args.mkdir.path, client), req.args.mkdir.mode));
		break;
	case FSD_RMDIR:
		reply(client, scepfsRmdir(resolvePath(req.args.path, client)));
		break;
	case FSD_CHDIR:
		reply(client, scepfsChdir(resolvePath(req.args.path, client)));
		break;
	case FSD_REMOVE:
		reply(client, scepfsRemove(resolvePath(req.args.path, client)));
		break;
	case FSD_RENAME:
		reply(client,
		    scepfsRename(resolvePath(req.args.link.from, client), resolvePath(req.args.link.to, client)));
		break;
	case FSD_IOCTL:
		reply(client, scepfsIoctl(checkFd(req.args.ioctl.fd, client), req.args.ioctl.cmd, req.args.ioctl.arg));
		break;
	case FSD_IOCTL2:
		reply(client,
		    scepfsIoctl2(checkFd(req.args.ioctl2.fd, client), req.args.ioctl2.cmd,
		        req.args.ioctl2.arg ? sharedMem : NULL, req.args.ioctl2.arglen,
		        req.args.ioctl2.buf ? sharedMem : NULL, req.args.ioctl2.buflen));
		break;
	case FSD_SYMLINK:
		reply(client,
		    scepfsSymlink(resolvePath(req.args.link.from, client), resolvePath(req.args.link.to, client)));
		break;
	case FSD_READLINK:
		reply(client,
		    scepfsReadlink(resolvePath(req.args.readlink.path, client),
		        req.args.readlink.buf ? sharedMem : NULL, req.args.readlink.size));
		break;
	case FSD_SYNC:
		reply(client, scepfsSync(resolvePath(req.args.sync.path, client), req.args.sync.flag));
		break;
	case FSD_FORMAT: {
		char *partition = req.args.format.blockdev;

		trimOptions(partition);
		reply(client,
		    scepfsFormat(req.args.format.dev, partition, req.args.format.arg ? sharedMem : NULL,
		        req.args.format.len));
		break;
	}
	case FSD_MOUNT:
		doMount(&req.args.mount, client);
		break;
	case FSD_UMOUNT:
		doUmount(req.args.path, client);
		break;
	case FSD_DEVCTL:
		reply(client,
		    scepfsDevctl(resolvePath(req.args.devctl.path, client), req.args.devctl.cmd,
		        req.args.devctl.arg ? sharedMem : NULL, req.args.devctl.arglen,
		        req.args.devctl.buf ? sharedMem : NULL, req.args.devctl.buflen));
		break;
	case FSD_SET_READ_AHEAD:
		reply(client, scepfsSetReadAhead(req.args.readAhead));
		break;
	case FSD_GET_READ_AHEAD:
		reply(client, scepfsGetReadAhead());
		break;
	case FSD_GET_MOUNT_POINT:
		getMountPoint(req.args.path, client);
		break;
	case FSD_XFER:
		req.args.xfer.transfer.buf = sharedMem;
		reply(client,
		    scepfsIoctl2(checkFd(req.args.xfer.fd, client), HIOCXFER, &req.args.xfer.transfer,
		        sizeof(struct hdd_xfer), NULL, 0));
		break;
	default:
		printf("Not supported function %d.\n", req.command);
	}
}

int main(int argc, char **argv)
{
	int i;

	if (argc > 1)
		verbose = 1;
	if (scepfsInit() < 0) {
		printf("PFSlib initialize failed.\n");
		return 1;
	}
	initIpc();
	listener = listenSocket();
	if (listener < 0)
		return 1;
	clients[clientCount].fd = listener;
	clients[clientCount].events = POLLIN;
	for (;;) {
		if (poll(clients, clientCount + 1, -1) < 0) {
			if (errno == EINTR) {
				if (verbose)
					break;
				continue;
			}
			perror("poll");
			exit(1);
		}
		if (clients[clientCount].revents & POLLIN) {
			acceptClient();
			continue;
		}
		for (i = 0; i < clientCount; i++) {
			if (clients[i].revents & POLLHUP) {
				disconnectClient(i);
				break;
			}
			if (clients[i].revents & POLLIN)
				dispatch(i);
		}
	}
	showStatus();
	removeIpc();
	return 0;
}
