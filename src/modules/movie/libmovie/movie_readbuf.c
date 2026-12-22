/*
 * The read ring (movie_readbuf.h). Forwards the units go one after the other; backwards each one
 * goes in front of the data already there, which stays in file order, and the demuxer takes the
 * units in the order they were read.
 */

#include "movie_data.h"

void readBufCreate(ReadBuf *b)
{
	b->size = sizeof(b->data);
	pthread_mutex_init(&b->lock, 0);
	readBufClear(b);
}

void readBufClear(ReadBuf *b)
{
	b->total = 0;
	b->filePos = 0;
	b->put = 0;
	b->count = 0;
	b->eof = 0;
}

void readBufDelete(ReadBuf *b)
{
	pthread_mutex_destroy(&b->lock);
}

/* Sets p to room for size bytes and returns the free room, 0 (and p 0) when it is less than size. */
int readBufBeginPut(ReadBuf *b, unsigned char **p, int size)
{
	int free;

	pthread_mutex_lock(&b->lock);
	free = b->size - b->count;
	if (g_movieStatus.state == MOVIE_STATE_FAST_REVERSE || g_stepBackStatus == STEPBACK_SCAN) {
		if (free >= size)
			*p = b->data + (b->put - b->count - size + b->size) % b->size;
		else {
			free = 0;
			*p = 0;
		}
	} else {
		if (free >= size)
			*p = b->data + b->put;
		else {
			free = 0;
			*p = 0;
		}
	}
	pthread_mutex_unlock(&b->lock);
	return free;
}

int readBufEndPut(ReadBuf *b, int size, long long pos, int eof)
{
	pthread_mutex_lock(&b->lock);
	b->filePos = pos;
	if (g_movieStatus.state != MOVIE_STATE_FAST_REVERSE && g_stepBackStatus != STEPBACK_SCAN)
		b->put = (b->put + size) % b->size;
	b->count += size;
	b->total += size;
	b->eof = eof;
	pthread_mutex_unlock(&b->lock);
	return size;
}

/*
 * Sets p to the data to demux and returns its size, 0 until a unit is there (or the end of the
 * file). Under two units it is all the data; otherwise in the fast forward the first unit, and
 * backwards the end of the data from the unit boundary before it: the unit read first. In the
 * other states it is always all the data.
 */
int readBufBeginGet(ReadBuf *b, unsigned char **p)
{
	int size = 0;

	pthread_mutex_lock(&b->lock);
	*p = 0;
	if (g_movieStatus.state == MOVIE_STATE_FAST_REVERSE || g_stepBackStatus == STEPBACK_SCAN) {
		if (b->count < READ_UNIT) {
			if (b->eof) {
				size = b->count;
				*p = b->data + (b->put - size + b->size) % b->size;
			} else
				*p = 0;
		} else if (b->count < 2 * READ_UNIT) {
			size = b->count;
			*p = b->data + (b->put - size + b->size) % b->size;
		} else {
			int start = (b->put - READ_UNIT + b->size) % b->size;
			start = start / READ_UNIT * READ_UNIT;
			size = (b->put - start + b->size) % b->size;
			*p = b->data + (b->put - size + b->size) % b->size;
		}
	} else if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD) {
		if (b->count < READ_UNIT) {
			if (b->eof) {
				size = b->count;
				*p = b->data + (b->put - b->count + b->size) % b->size;
			} else
				*p = 0;
		} else if (b->count < 2 * READ_UNIT) {
			size = b->count;
			*p = b->data + (b->put - b->count + b->size) % b->size;
		} else {
			size = READ_UNIT;
			*p = b->data + (b->put - b->count + b->size) % b->size;
		}
	} else {
		if (b->count < READ_UNIT && !b->eof)
			*p = 0;
		else {
			size = b->count;
			if (b->count)
				*p = b->data + (b->put - b->count + b->size) % b->size;
		}
	}
	pthread_mutex_unlock(&b->lock);
	return size;
}

int readBufEndGet(ReadBuf *b, int size)
{
	pthread_mutex_lock(&b->lock);
	if (g_movieStatus.state == MOVIE_STATE_FAST_REVERSE || g_stepBackStatus == STEPBACK_SCAN)
		b->put = (b->put - size + b->size) % b->size;
	b->count -= size;
	pthread_mutex_unlock(&b->lock);
	return size;
}

/* Returns the file position of the byte at offset index in the ring. */
long long readBufGetFilePos(ReadBuf *b, int index)
{
	int first = (b->put - b->count + b->size) % b->size;
	int last = b->put % b->size;
	int offset;

	if (g_movieStatus.state == MOVIE_STATE_FAST_REVERSE || g_stepBackStatus == STEPBACK_SCAN) {
		offset = (index - first + b->size) % b->size;
		return b->filePos + offset;
	}
	offset = (last - index + b->size) % b->size;
	if (!offset)
		offset = b->size;
	return b->filePos - offset;
}

/* Splits the size bytes at p into the part up to the end of the ring and the part from its start. */
void readBufBeginDevideRing(ReadBuf *b, unsigned char **p0, int *n0, unsigned char **p1, int *n1, unsigned char *p,
    int size)
{
	int left = b->data + b->size - p;

	if (left >= size) {
		*p0 = p;
		*n0 = size;
		*p1 = 0;
		*n1 = 0;
	} else {
		*p0 = p;
		*n0 = left;
		*p1 = b->data;
		*n1 = size - left;
	}
}
