/*
 * Opening, reading and locking the movie file, on the host filesystem or through the PFS client.
 */

#include "movie_data.h"
#include "libmovie.h"
#include "lib/scepfsd.h"
#include "memcard/scemc.h"
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

#define PS2S_MAGIC 0x53325350 /* "PS2S" */
#define PS2S_HEADER_SIZE 16

/* The size of one read call */
#define STREAM_READ_UNIT 65536
#define SECTOR_SIZE 2048

/* Closes the descriptor of f. */
static int closeFile(StrFile *f)
{
	int result = f->pfs ? scepfsClose(f->fd) : close(f->fd);

	f->fd = -1;
	return result;
}

/* lseek and read, on either file system; they leave the state of f alone. */
long long strFileSeek(StrFile *f, long long pos, int whence)
{
	if (f->pfs)
		return scepfsLseek64(f->fd, pos, whence);
	return lseek(f->fd, pos, whence);
}

int strFileReadData(StrFile *f, void *buf, int size)
{
	if (f->pfs)
		return scepfsRead(f->fd, buf, size);
	return read(f->fd, buf, size);
}

/* Sets the size of the header to skip: the third word of a "PS2S" header, 0 without one. Returns -1 on error. */
static int readHeaderSize(StrFile *f)
{
	unsigned header[PS2S_HEADER_SIZE / sizeof(unsigned)];
	int n;

	if (strFileSeek(f, 0, SEEK_SET) < 0)
		return -1;
	n = strFileReadData(f, header, PS2S_HEADER_SIZE);
	if (n < 0)
		return -1;
	f->headerSize = n == PS2S_HEADER_SIZE && header[0] == PS2S_MAGIC ? header[2] : 0;
	return 0;
}

/* Sets f up for the file name; -1 for an unknown extension. */
int strFileInitStrFile(StrFile *f, const char *name)
{
	strcpy(f->name, name);
	getFileExtension(f->extension, name);
	if (!strcasecmp(f->extension, ".pss") || !strcasecmp(f->extension, ".psm") || !strcasecmp(f->extension, ".mpg")
	    || !strcasecmp(f->extension, ".mpeg"))
		f->type = STRFILE_PSS;
	else if (!strcasecmp(f->extension, ".gigapo"))
		f->type = STRFILE_GIGAPO;
	else
		return -1;
	f->pfs = f->type == STRFILE_PSS && MOVIE_NAME_IS_PFS(name);
	f->unit = f->type == STRFILE_PSS ? STREAM_READ_UNIT : SECTOR_SIZE;
	f->busy = 0;
	pthread_mutex_init(&f->access, 0);
	pthread_mutex_init(&f->wait, 0);
	pthread_cond_init(&f->available, 0);
	f->fd = -1;
	f->size = 0;
	f->headerSize = 0;
	f->reverse = 0;
	f->start = 0;
	f->remaining = 0;
	f->readBytes = 0;
	return 0;
}

/* Opens the file, and sets the range to read: all of it after the header. */
int strFileOpenAndGetFileSize(StrFile *f)
{
	if (f->type != STRFILE_PSS)
		return 0;
	f->fd = f->pfs ? scepfsOpen(f->name, SCE_RDONLY) : open(f->name, O_RDONLY);
	if (f->fd < 0) {
		movieSetMovieErr(MOVIE_ERR_OPEN);
		f->fd = -1;
		return -1;
	}
	f->size = strFileSeek(f, 0, SEEK_END);
	if (f->size < 0 || readHeaderSize(f) < 0 || f->headerSize > f->size) { /* or cut in the header */
		movieSetMovieErr(MOVIE_ERR_SEEK);
		closeFile(f);
		return -1;
	}
	f->start = f->headerSize;
	f->remaining = f->size - f->headerSize;
	strFileSeek(f, 0, SEEK_SET);
	return 0;
}

int strFileClose(StrFile *f)
{
	if (f->type == STRFILE_PSS && f->fd >= 0 && closeFile(f)) {
		movieSetMovieErr(MOVIE_ERR_CLOSE);
		return -1;
	}
	return 0;
}

int strFileRead(StrFile *f, void *buf, int size)
{
	int result = strFileReadData(f, buf, size);

	if (result < 0) {
		movieSetMovieErr(MOVIE_ERR_READ);
		return -1;
	}
	f->remaining -= result;
	f->readBytes += result;
	return result;
}

/* Waits until no other thread holds the file, and holds it. */
void strFileWaitAndLockAccess(StrFile *f)
{
	int locked = 0;

	for (;;) {
		pthread_mutex_lock(&f->access);
		if (!f->busy) {
			f->busy = 1;
			locked = 1;
		}
		pthread_mutex_unlock(&f->access);
		if (locked == 1)
			break;
		pthread_mutex_lock(&f->wait);
		pthread_cond_wait(&f->available, &f->wait);
		pthread_mutex_unlock(&f->wait);
	}
}

void strFileUnlockAccess(StrFile *f)
{
	pthread_mutex_lock(&f->access);
	f->busy = 0;
	pthread_mutex_unlock(&f->access);
	pthread_mutex_lock(&f->wait);
	pthread_cond_signal(&f->available);
	pthread_mutex_unlock(&f->wait);
}

/* Copies the extension of the file name, from its last '.' on, into ext; "" if it has none. */
void getFileExtension(char *ext, const char *name)
{
	const char *base = strrchr(name, '/');
	const char *dot = strrchr(base ? base : name, '.');

	strcpy(ext, dot ? dot : "");
}
