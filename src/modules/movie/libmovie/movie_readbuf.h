/*
 * The read ring: file data the read thread put for the demuxer.
 */

#ifndef MOVIE_READBUF_H
#define MOVIE_READBUF_H

#include <pthread.h>

#define READ_UNIT 0x20000
#define READ_BUF_UNITS 6

typedef struct {
	unsigned char data[READ_BUF_UNITS * READ_UNIT];
	int size;
	pthread_mutex_t lock;
	volatile int put, count; /* the end of the data (forwards, the write offset), and its bytes */
	long long total; /* bytes ever put */
	long long filePos; /* of the end of the last unit put (backwards: of its start) */
	int eof; /* the last unit of the file has been put */
} ReadBuf;

void readBufCreate(ReadBuf *b);
void readBufClear(ReadBuf *b);
void readBufDelete(ReadBuf *b);
int readBufBeginPut(ReadBuf *b, unsigned char **p, int size);
int readBufEndPut(ReadBuf *b, int size, long long pos, int eof);
int readBufBeginGet(ReadBuf *b, unsigned char **p);
int readBufEndGet(ReadBuf *b, int size);
long long readBufGetFilePos(ReadBuf *b, int index);
void readBufBeginDevideRing(ReadBuf *b, unsigned char **p0, int *n0, unsigned char **p1, int *n1, unsigned char *p,
    int size);

#endif
