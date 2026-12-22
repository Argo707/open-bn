/*
 * The duration of a movie: the PTS of the last video packet of its file.
 */

#include "movie_strfile.h"
#include "libmovie.h"
#include "movie_videodec.h"
#include "lib/scepfsd.h"
#include <unistd.h>

#define SEARCH_SIZE 65536
#define SEARCH_OVERLAP 32 /* so that a header across two blocks is seen whole */
#define PES_PTS_END 11 /* from the stream id to the end of the PTS */

static int readData(StrFile *f, unsigned char *p, int size)
{
	if (!f->pfs)
		return read(f->fd, p, size);
	return scepfsRead(f->fd, p, size);
}

static long long seekData(StrFile *f, long long pos)
{
	if (f->pfs)
		return scepfsLseek64(f->fd, pos, SEEK_SET);
	return lseek(f->fd, pos, SEEK_SET);
}

/*
 * Reads the PTS of the PES header that follows in the file, from its packet length on; valid is 0
 * when the header has none. getPts does the same in memory.
 */
static int readPts(StrFile *f, long long *pts, int *valid)
{
	unsigned char buf[SEARCH_SIZE], part[5];
	int size;
	unsigned char mode;

	*valid = 1;
	size = readData(f, buf, SEARCH_SIZE);
	mode = buf[5] >> 4; /* '0010': PTS, '0011': PTS and DTS */
	part[0] = (buf[5] & 14) >> 1;
	part[1] = buf[6];
	part[2] = buf[7] >> 1;
	part[3] = buf[8];
	part[4] = buf[9] >> 1;
	/* NOTE: bug: computed in int: from 2^31 ticks (6.6 hours) on, bit 32 is lost and bit 31 becomes the sign */
	*pts = (part[0] << 30) + (part[1] << 22) + (part[2] << 15) + (part[3] << 7) + part[4];
	if (mode != 2 && mode != 3)
		*valid = 0;
	if (!(buf[5] & 1) || !(buf[7] & 1) || !(buf[9] & 1)) /* the marker bits */
		*valid = 0;
	return size;
}

static int getPts(unsigned char *buf, long long *pts, int *valid)
{
	unsigned char part[5];
	unsigned char mode;

	*valid = 1;
	mode = buf[5] >> 4;
	part[0] = (buf[5] & 14) >> 1;
	part[1] = buf[6];
	part[2] = buf[7] >> 1;
	part[3] = buf[8];
	part[4] = buf[9] >> 1;
	/* NOTE: bug: computed in int: from 2^31 ticks (6.6 hours) on, bit 32 is lost and bit 31 becomes the sign */
	*pts = (part[0] << 30) + (part[1] << 22) + (part[2] << 15) + (part[3] << 7) + part[4];
	if (mode != 2 && mode != 3)
		*valid = 0;
	if (!(buf[5] & 1) || !(buf[7] & 1) || !(buf[9] & 1))
		*valid = 0;
	return 0;
}

/*
 * Returns the PTS of the last video packet of the file, searching it backwards a block at a time;
 * 0 when there is none or the file cannot be read.
 */
long long movieGetMovieAlltime(const char *name)
{
	StrFile file;
	unsigned char data[SEARCH_SIZE];
	long long pts;
	int valid;
	long long last = 0;
	long long pos;

	if (strFileInitStrFile(&file, name, STRFILE_READ) < 0)
		return 0;
	if (strFileOpenAndGetFileSize(&file) < 0)
		return 0;
	pos = file.size;
	while (pos > 0) {
		int i, zeros, ones, found = 0;
		int size = pos - SEARCH_SIZE > 0 ? SEARCH_SIZE : pos;
		int overlap = pos == file.size ? 0 : SEARCH_OVERLAP;
		pos -= size - overlap;
		seekData(&file, pos);
		if (!readData(&file, data, size))
			break;
		zeros = 0;
		ones = 0;
		for (i = 0; i < size; i++) {
			int code = data[i];
			if (code == 0)
				zeros++;
			else if (code == 1) {
				if (zeros == 2)
					ones++;
				else {
					zeros = 0;
					ones = 0;
				}
			} else {
				if (zeros == 2 && ones == 1) {
					zeros = 0;
					ones = 0;
					if (data[i] >= VIDEO_STREAM && data[i] <= VIDEO_STREAM_LAST) {
						if (i + PES_PTS_END >= SEARCH_SIZE) {
							seekData(&file, pos + i + 1);
							readPts(&file, &pts, &valid);
						} else
							getPts(data + (i + 1), &pts, &valid);
						if (valid == 1) {
							last = pts;
							found = 1;
						}
					}
				} else {
					zeros = 0;
					ones = 0;
				}
			}
		}
		if (found == 1)
			break;
	}
	if (strFileClose(&file) < 0)
		return 0;
	return last;
}
