/*
 * The movie file: a stream file on the host filesystem or on a PFS partition, read by the read
 * thread and shared under a lock.
 */

#ifndef MOVIE_STRFILE_H
#define MOVIE_STRFILE_H

#include <pthread.h>
#include "movie_spec.h"

/* StrFile.type, from the extension */
enum {
	STRFILE_PSS, /* ".pss", ".psm", ".mpg", ".mpeg": an MPEG program stream */
	STRFILE_MPEG, /* never assigned */
	STRFILE_GIGAPO /* ".gigapo": never opened */
};

/* StrFile.mode */
enum {
	STRFILE_READ,
	STRFILE_WRITE,
	STRFILE_UPDATE
};

typedef struct {
	char name[MOVIE_PATH_SIZE], extension[MOVIE_PATH_SIZE];
	int pfs; /* the file is on a PFS partition: the scepfs* calls */
	int type; /* STRFILE_* */
	int unit; /* the size of one read call */
	int busy; /* a thread holds the file (strFileWaitAndLockAccess) */
	pthread_mutex_t access, wait;
	pthread_cond_t available;
	int mode, fd;
	long long size;
	unsigned headerSize; /* the bytes before the stream, from a "PS2S" header */
	int reverse; /* read the file backwards, one read unit at a time */
	long long start; /* where the read starts */
	long long remaining, readBytes, written;
} StrFile;

void GetFileExtention(char *ext, const char *name);
void GetFileExtention2(char *path, char *ext, char *base, const char *name);
int strFileInitStrFile(StrFile *f, const char *name, int mode);
int strFileTerm(StrFile *f);
int strFileOpenAndGetFileSize(StrFile *f);
int strFileClose(StrFile *f);
int strFileRead(StrFile *f, void *buf, int size);
int strFileWrite(StrFile *f, const void *buf, int size);
void strFileWaitAndLockAccess(StrFile *f);
void strFileUnlockAccess(StrFile *f);

#endif
