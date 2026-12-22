/*
 * Opening, reading and locking the movie file, on the host filesystem or through the PFS client.
 */

#include "movie_data.h"
#include "libmovie.h"
#include "lib/scepfsd.h"
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

/* The open flags of the IOP file system, for scepfsOpen */
#define SCE_RDONLY 0x0001
#define SCE_WRONLY 0x0002
#define SCE_RDWR 0x0003
#define SCE_CREAT 0x0200
#define SCE_TRUNC 0x0400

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

/* Sets the size of the header to skip: the third word of a "PS2S" header, 0 without one. Returns -1 on error. */
static int readHeaderSize(StrFile *f)
{
	static unsigned header[64];
	long long pos;
	int n;

	if (f->pfs)
		pos = scepfsLseek64(f->fd, 0, SEEK_SET);
	else
		pos = lseek(f->fd, 0, SEEK_SET);
	if (pos < 0)
		return -1;
	if (f->pfs)
		n = scepfsRead(f->fd, header, PS2S_HEADER_SIZE);
	else
		n = read(f->fd, header, PS2S_HEADER_SIZE);
	if (n < 0)
		return -1;
	f->headerSize = n == PS2S_HEADER_SIZE && header[0] == PS2S_MAGIC ? header[2] : 0;
	return 0;
}

/* Sets f up for the file name; -1 for an unknown extension. */
int strFileInitStrFile(StrFile *f, const char *name, int mode)
{
	int pfs;

	strcpy(f->name, name);
	GetFileExtention(f->extension, name);
	if (!strcasecmp(f->extension, ".pss") || !strcasecmp(f->extension, ".psm") || !strcasecmp(f->extension, ".mpg")
	    || !strcasecmp(f->extension, ".mpeg"))
		f->type = STRFILE_PSS;
	else if (!strcasecmp(f->extension, ".gigapo"))
		f->type = STRFILE_GIGAPO;
	else
		return -1;
	if (!strncmp(name, "pfs", 3))
		pfs = 1;
	else
		pfs = 0;
	if (f->type == STRFILE_GIGAPO)
		pfs = 0;
	f->pfs = pfs;
	if (f->type == STRFILE_PSS)
		f->unit = STREAM_READ_UNIT;
	else if (f->type == STRFILE_MPEG)
		f->unit = SECTOR_SIZE;
	else if (f->type == STRFILE_GIGAPO)
		f->unit = SECTOR_SIZE;
	else
		f->unit = SECTOR_SIZE;
	f->busy = 0;
	pthread_mutex_init(&f->access, 0);
	pthread_mutex_init(&f->wait, 0);
	pthread_cond_init(&f->available, 0);
	f->mode = mode;
	f->fd = -1;
	f->size = 0;
	f->headerSize = 0;
	f->reverse = 0;
	f->start = 0;
	f->remaining = 0;
	f->readBytes = 0;
	f->written = 0;
	return 0;
}

int strFileTerm(StrFile *f)
{
	f->busy = 0;
	pthread_mutex_destroy(&f->access);
	pthread_mutex_destroy(&f->wait);
	pthread_cond_destroy(&f->available);
	return 0;
}

/* Opens the file, and sets the range to read: all of it after the header. */
int strFileOpenAndGetFileSize(StrFile *f)
{
	if (f->type != STRFILE_PSS && f->type != STRFILE_MPEG)
		return 0;
	{
		if (f->pfs) {
			if (f->mode == STRFILE_READ)
				f->fd = scepfsOpen(f->name, SCE_RDONLY);
			else if (f->mode == STRFILE_WRITE)
				f->fd = scepfsOpen(f->name, SCE_WRONLY | SCE_CREAT | SCE_TRUNC, 0666);
			else if (f->mode == STRFILE_UPDATE)
				f->fd = scepfsOpen(f->name, SCE_RDWR | SCE_CREAT | SCE_TRUNC, 0666);
		} else {
			if (f->mode == STRFILE_READ)
				f->fd = open(f->name, O_RDONLY);
			else if (f->mode == STRFILE_WRITE)
				f->fd = open(f->name, O_WRONLY | O_CREAT | O_TRUNC, 0666);
			else if (f->mode == STRFILE_UPDATE)
				f->fd = open(f->name, O_RDWR | O_CREAT | O_TRUNC, 0666);
		}
		if (f->fd < 0) {
			movieSetMovieErr(MOVIE_ERR_OPEN);
			f->fd = -1;
			return -1;
		}
		if (f->pfs)
			f->size = scepfsLseek64(f->fd, 0, SEEK_END);
		else
			f->size = lseek(f->fd, 0, SEEK_END);
		if (f->size >= 0 && (readHeaderSize(f) < 0 || f->headerSize > f->size)) /* or cut in the header */
			f->size = -1;
		if (f->size >= 0) {
			f->start = f->headerSize;
			f->remaining = f->size - f->headerSize;
			if (f->pfs)
				scepfsLseek64(f->fd, 0, SEEK_SET);
			else
				lseek(f->fd, 0, SEEK_SET);
		}
		if (f->size < 0) {
			movieSetMovieErr(MOVIE_ERR_SEEK);
			closeFile(f);
			return -1;
		}
	}
	return 0;
}

int strFileClose(StrFile *f)
{
	if ((f->type == STRFILE_PSS || f->type == STRFILE_MPEG) && f->fd >= 0 && closeFile(f)) {
		movieSetMovieErr(MOVIE_ERR_CLOSE);
		return -1;
	}
	return 0;
}

int strFileRead(StrFile *f, void *buf, int size)
{
	int result;

	if (f->mode == STRFILE_WRITE)
		return 0;
	if (f->mode == STRFILE_UPDATE) {
		if (f->pfs)
			result = scepfsLseek64(f->fd, f->size - f->remaining, SEEK_SET);
		else
			result = lseek(f->fd, f->size - f->remaining, SEEK_SET);
		if (result < 0) {
			movieSetMovieErr(MOVIE_ERR_SEEK);
			return -1;
		}
	}
	if (f->pfs)
		result = scepfsRead(f->fd, buf, size);
	else
		result = read(f->fd, buf, size);
	if (result < 0) {
		movieSetMovieErr(MOVIE_ERR_READ);
		return -1;
	}
	f->remaining -= result;
	f->readBytes += result;
	return result;
}

int strFileWrite(StrFile *f, const void *buf, int size)
{
	int result;

	if (f->mode == STRFILE_READ)
		return 0;
	if (f->mode == STRFILE_UPDATE) {
		if (f->pfs)
			result = scepfsLseek64(f->fd, f->written, SEEK_SET);
		else
			result = lseek(f->fd, f->written, SEEK_SET);
		if (result < 0) {
			movieSetMovieErr(MOVIE_ERR_SEEK);
			return -1;
		}
	}
	if (f->pfs)
		result = scepfsWrite(f->fd, buf, size);
	else
		result = write(f->fd, buf, size);
	if (result < 0) {
		movieSetMovieErr(MOVIE_ERR_WRITE);
		return -1;
	}
	f->written += result;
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
void GetFileExtention(char *ext, const char *name)
{
	const char *base = strrchr(name, '/');
	const char *dot = strrchr(base ? base : name, '.');

	strcpy(ext, dot ? dot : "");
}
