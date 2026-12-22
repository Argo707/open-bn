/*
 * The duration of a movie: the PTS of the last video packet of its file.
 */

#include "movie_strfile.h"
#include "libmovie.h"
#include "movie_videodec.h"
#include <unistd.h>

#define SEARCH_SIZE 65536
#define SEARCH_OVERLAP 32 /* so that a header across two blocks is seen whole */

/*
 * A PES header, from its packet length on, holds at PES_PTS a PTS of 33 bits in three parts: 3 bits
 * in a byte, after a prefix, then 15 bits in each of two halfwords. Each part ends with a marker bit.
 */
#define PES_PTS 5
#define PTS_SIZE 5
#define PES_PTS_END (1 + PES_PTS + PTS_SIZE) /* from the stream id */
#define PTS_PREFIX_SHIFT 4
#define PTS_PREFIX_ALONE 2
#define PTS_PREFIX_WITH_DTS 3
#define PTS_HIGH_MASK 7
#define PTS_PART_BITS 15
#define PTS_MARKER 1 /* always set */

/* Reads the PTS of the PES header at header, from its packet length on; returns 0 when it has none. */
static int getPts(const unsigned char *header, long long *pts)
{
	const unsigned char *field = header + PES_PTS;
	int prefix = field[0] >> PTS_PREFIX_SHIFT;
	int high = field[0], middle = (field[1] << 8) | field[2], low = (field[3] << 8) | field[4];

	if (prefix != PTS_PREFIX_ALONE && prefix != PTS_PREFIX_WITH_DTS)
		return 0;
	if (!(high & middle & low & PTS_MARKER))
		return 0;
	*pts = (high >> 1) & PTS_HIGH_MASK;
	*pts = (*pts << PTS_PART_BITS) | (middle >> 1);
	*pts = (*pts << PTS_PART_BITS) | (low >> 1);
	return 1;
}

/*
 * Returns the PTS of the last video packet of the file, searching it backwards a block at a time;
 * 0 when there is none or the file cannot be read.
 */
long long movieReadDuration(const char *name)
{
	StrFile file;
	unsigned char data[SEARCH_SIZE];
	long long pts;
	long long last = 0;
	long long pos;

	if (strFileInitStrFile(&file, name) < 0)
		return 0;
	if (strFileOpenAndGetFileSize(&file) < 0)
		return 0;
	pos = file.size;
	while (pos > 0) {
		int i, zeros, ones, found = 0;
		long long end = pos + SEARCH_OVERLAP < file.size ? pos + SEARCH_OVERLAP : file.size;
		int size = end < SEARCH_SIZE ? end : SEARCH_SIZE;
		pos = end - size;
		strFileSeek(&file, pos, SEEK_SET);
		size = strFileReadData(&file, data, size);
		if (size <= 0)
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
					/* A header cut by the end of the block was whole in the block searched before */
					if (code >= VIDEO_STREAM && code <= VIDEO_STREAM_LAST && i + PES_PTS_END <= size
					    && getPts(data + i + 1, &pts)) {
						last = pts;
						found = 1;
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
