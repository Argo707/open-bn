/*
 * The scan buffer and the pick buffer (movie_scanbuf.h). The scanner splits the video data into
 * pictures at the picture start codes; a picture ends at the next picture, sequence or GOP start
 * code. Read backwards, the bytes of a unit up to the end of its first start code are kept, to be
 * scanned again behind the unit read next.
 */

#include "movie_data.h"
#include "movie_scanbuf.h"
#include "movie_callbacks.h"
#include "movie_debug.h"
#include <string.h>

void scanBufCreate(ScanBuf *b, volatile TimeStamp *ts, int count)
{
	int i;

	b->count = 0;
	b->total = 0;
	b->processed = 0;
	b->size = SCAN_BYTES;
	b->hasData = 0;
	b->scanned = 0;
	b->current = 0;
	b->num = 0;
	memset((void *)b->pictures, 0, sizeof(b->pictures));
	b->keepSize = 0;
	pthread_mutex_init(&b->lock, 0);
	b->timestamps = ts;
	b->tsSize = count;
	b->tsCount = 0;
	b->tsPut = 0;
	for (i = 0; i < b->tsSize; i++) {
		b->timestamps[i].pts = -1;
		b->timestamps[i].dts = -1;
		b->timestamps[i].pos = 0;
		b->timestamps[i].len = 0;
		b->timestamps[i].filePos = -1;
		b->timestamps[i].index = 0;
		b->timestamps[i].packetSize = 0;
		b->timestamps[i].firstIndex = 0;
	}
	for (i = 0; i < SCAN_TIMESTAMPS; i++) {
		b->saved[i].pts = -1;
		b->saved[i].dts = -1;
		b->saved[i].pos = 0;
		b->saved[i].len = 0;
		b->saved[i].filePos = -1;
		b->saved[i].index = 0;
		b->saved[i].packetSize = 0;
		b->saved[i].firstIndex = 0;
	}
	b->savedCount = 0;
	b->last.pts = -1;
	b->last.dts = -1;
	b->last.pos = 0;
	b->last.len = 0;
	b->last.filePos = -1;
	b->last.index = 0;
	b->last.packetSize = 0;
	b->last.firstIndex = 0;
}

void scanBufDelete(ScanBuf *b)
{
	pthread_mutex_destroy(&b->lock);
}

int scanBufBeginPut(ScanBuf *b, unsigned char **p)
{
	int size;

	pthread_mutex_lock(&b->lock);
	size = b->size - b->count;
	if (size)
		*p = b->data + b->count;
	pthread_mutex_unlock(&b->lock);
	return size;
}

int scanBufEndPut(ScanBuf *b, int size)
{
	pthread_mutex_lock(&b->lock);
	b->count += size;
	b->total += size;
	if (b->count >= b->size) {
		pthread_mutex_unlock(&b->lock);
		return 0;
	}
	if (size > 0)
		b->hasData = 1;
	pthread_mutex_unlock(&b->lock);
	return size;
}

int scanBufHasData(ScanBuf *b)
{
	return b->hasData;
}

/*
 * Finds the pictures in the data of the buffer, with the time stamp of the packet each starts
 * in. Returns the bytes of the I-pictures, which are the ones sent on.
 */
int scanBufScanPicture(ScanBuf *b)
{
	int i, active, start, type, first;
	unsigned char *p;

	pthread_mutex_lock(&b->lock);
	if (!b->hasData || b->scanned) {
		pthread_mutex_unlock(&b->lock);
		return 0;
	}
	/* Backwards, the head kept from the newer unit read before continues this one */
	if ((g_movieStatus.state == MOVIE_STATE_FAST_REVERSE || g_stepBackStatus == STEPBACK_SCAN) && b->keepSize > 0) {
		for (i = 0; i < b->savedCount; i++) {
			b->timestamps[b->tsPut].pts = b->saved[i].pts;
			b->timestamps[b->tsPut].dts = b->saved[i].dts;
			b->timestamps[b->tsPut].pos = b->count + b->saved[i].pos - b->saved[0].pos;
			b->timestamps[b->tsPut].len = b->saved[i].len;
			b->timestamps[b->tsPut].filePos = b->saved[i].filePos;
			b->timestamps[b->tsPut].index = b->saved[i].index;
			b->timestamps[b->tsPut].packetSize = b->saved[i].packetSize;
			b->timestamps[b->tsPut].firstIndex = b->saved[i].firstIndex;
			b->tsPut++;
			b->tsCount++;
		}
		memcpy(b->data + b->count, b->temp, b->keepSize);
		b->count += b->keepSize;
	}
	b->current = 0;
	b->num = 0;
	memset((void *)b->pictures, 0, sizeof(b->pictures));
	active = 0;
	start = 0;
	type = -1;
	b->keepSize = 0;
	first = -1;
	p = b->data;
	while (p <= b->data + b->count - START_CODE_SIZE) {
		int code;
		if (!p[0] && !p[1] && p[2] == 1) {
			code = p[3];
			if (active
			    && (code == CODE_PICTURE || code == CODE_SEQUENCE_HEADER || code == CODE_SEQUENCE_END
			        || code == CODE_GROUP)) {
				int end = p - b->data;
				int size = end - start;
				if (size > 0) {
					int k = -1;
					/* The time stamp whose bytes hold the end */
					for (i = 0; i < b->tsCount; i++) {
						int off = end + b->size - b->timestamps[i].pos;
						int len = b->timestamps[i].len;
						if (off % b->size < len) {
							k = i;
							break;
						}
					}
					if (k < 0)
						for (i = 0; i < b->tsCount; i++)
							DPRINTF(
							    ("%d %d\n", b->timestamps[i].pos, b->timestamps[i].len));
					b->pictures[b->num].type = type;
					b->pictures[b->num].offset = start;
					b->pictures[b->num].size = size;
					((ScanPicture *)b->pictures)[b->num].ts = *(TimeStamp *)&b->last;
					b->pictures[b->num].packetOffset = start - b->last.pos;
					if (type == I_TYPE)
						b->pictures[b->num].selected = 1;
					else if (type == P_TYPE)
						b->pictures[b->num].selected = 0;
					else if (type == B_TYPE)
						b->pictures[b->num].selected = 0;
					else if (type == D_TYPE)
						b->pictures[b->num].selected = 0;
					else
						b->pictures[b->num].selected = 0;
					/*
					 * NOTE: bug: here and at the picture start, k is -1 when no time stamp
					 * covers the offset
					 */
					b->pictures[b->num].lastPos = b->timestamps[k].filePos;
					b->pictures[b->num].lastSize = b->timestamps[k].packetSize;
					b->pictures[b->num].lastLength = end - b->timestamps[k].pos;
					if (b->pictures[b->num].selected == 1)
						b->current += b->pictures[b->num].size;
					b->num++;
					if (b->num >= SCAN_PICTURES)
						break;
				}
				active = 0;
			}
			if (first == -1
			    && (code == CODE_PICTURE || code == CODE_SEQUENCE_HEADER || code == CODE_SEQUENCE_END
			        || code == CODE_GROUP))
				first = p - b->data + START_CODE_SIZE;
			if (code == CODE_PICTURE) {
				int k, index;
				start = p - b->data;
				k = -1;
				type = (p[5] >> 3) & 7; /* picture_coding_type */
				for (i = 0; i < b->tsCount; i++) {
					int off = start + b->size - b->timestamps[i].pos;
					int len = b->timestamps[i].len;
					if (off % b->size < len) {
						k = i;
						break;
					}
				}
				p += START_CODE_SIZE;
				if (k < 0)
					for (i = 0; i < b->tsCount; i++)
						DPRINTF(("%d %d\n", b->timestamps[i].pos, b->timestamps[i].len));
				if (b->timestamps[k].filePos == b->last.filePos)
					index = b->last.index + 1;
				else
					index = 0;
				*(TimeStamp *)&b->last = ((TimeStamp *)b->timestamps)[k];
				b->last.index = index;
				if (type == I_TYPE)
					active = 1;
				else if (type != P_TYPE) {
					if (type != B_TYPE) {
						if (type == D_TYPE)
							active = 0;
					} else
						active = 1;
				} else
					active = 1;
			} else
				p += START_CODE_SIZE;
		} else
			p++;
	}
	if (active == 1)
		b->last.index--;
	b->keepStart = 0;
	b->keepSize = 0;
	b->savedCount = 0;
	if (g_movieStatus.state == MOVIE_STATE_FAST_REVERSE || g_stepBackStatus == STEPBACK_SCAN) {
		b->keepStart = 0;
		b->keepSize = first;
	} else if (active) {
		b->keepStart = start;
		b->keepSize = b->count - b->keepStart;
	}
	b->scanned = 1;
	pthread_mutex_unlock(&b->lock);
	return b->current;
}

/*
 * Drops the data that has been scanned and sent, but the bytes the next scan starts with: forward
 * the unfinished last picture, backwards the bytes up to the end of the first start code, with
 * their time stamps.
 */
static void advanceScan(ScanBuf *b)
{
	pthread_mutex_lock(&b->lock);
	if (b->keepSize > 0) {
		if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD) {
			int i, j, first;
			memcpy(b->temp, b->data + b->keepStart, b->keepSize);
			memcpy(b->data, b->temp, b->keepSize);
			first = -1;
			for (i = 0; i < b->tsCount; i++) {
				int off = b->keepStart + b->size - b->timestamps[i].pos;
				int len = b->timestamps[i].len;
				if (off % b->size < len) {
					first = i;
					break;
				}
			}
			/* NOTE: bug: first is -1 when no time stamp covers the kept bytes */
			for (i = first, j = 0; i < b->tsCount; j++, i++) {
				b->timestamps[j].pts = b->timestamps[i].pts;
				b->timestamps[j].dts = b->timestamps[i].dts;
				if (i == first) {
					b->timestamps[j].pos = 0;
					b->timestamps[j].len =
					    b->timestamps[i].len - (b->keepStart - b->timestamps[i].pos);
				} else {
					b->timestamps[j].pos = b->timestamps[i].pos - b->keepStart;
					b->timestamps[j].len = b->timestamps[i].len;
				}
				b->timestamps[j].filePos = b->timestamps[i].filePos;
				b->timestamps[j].index = b->timestamps[i].index;
				b->timestamps[j].packetSize = b->timestamps[i].packetSize;
				b->timestamps[j].firstIndex = b->timestamps[i].firstIndex;
			}
			b->tsCount = j;
			b->tsPut = j;
			b->count = b->keepSize;
		} else {
			if (g_movieStatus.state == MOVIE_STATE_FAST_REVERSE || g_stepBackStatus == STEPBACK_SCAN) {
				int i, first;
				memcpy(b->temp, b->data, b->keepSize);
				first = -1;
				for (i = 0; i < b->tsCount; i++) {
					volatile TimeStamp *stamp = &b->timestamps[i];
					int end = b->keepSize - 1;
					int start = b->timestamps[i].pos;
					int size = b->size;
					int off = end + size - start;
					int len = stamp->len;
					if (off % b->size < len) {
						first = i;
						break;
					}
				}
				if (first < 0)
					for (i = 0; i < b->tsCount; i++)
						DPRINTF(("%d %d\n", b->timestamps[i].pos, b->timestamps[i].len));
				b->savedCount = 0;
				for (i = 0; i <= first; i++) {
					((TimeStamp *)b->saved)[b->savedCount] = ((TimeStamp *)b->timestamps)[i];
					if (i == first)
						b->saved[b->savedCount].len = b->keepSize - b->timestamps[i].pos;
					b->savedCount++;
				}
			}
			b->count = 0;
			b->tsCount = 0;
			b->tsPut = 0;
		}
	} else {
		b->count = 0;
		b->tsCount = 0;
		b->tsPut = 0;
	}
	b->hasData = 0;
	b->scanned = 0;
	pthread_mutex_unlock(&b->lock);
}

/*
 * Sends the selected pictures to the video ring, after the saved sequence header the first time,
 * newest first in the fast reverse. Returns the bytes sent.
 */
int scanBufSendDataToViBuf(ScanBuf *b)
{
	unsigned char *p0, *p1, *src;
	int n0, n1, len, sent, i, bytes = 0;

	pthread_mutex_lock(&b->lock);
	if (!b->hasData || !b->scanned) {
		pthread_mutex_unlock(&b->lock);
		return 0;
	}
	videoDecBeginPut(&videoDec, &p0, &n0, &p1, &n1);
	if (n0 + n1 >= g_firstSeqHeadSize + b->current && b->current) {
		if (b->num > 0 && b->processed == 0) {
			src = g_firstSeqHead;
			len = g_firstSeqHeadSize;
			videoDecBeginPut(&videoDec, &p0, &n0, &p1, &n1);
			sent = copy2area(p0, n0, p1, n1, src, len, 0, 0);
			videoDecEndPut(&videoDec, sent);
		}
		for (i = 0; i < b->num; i++) {
			int k = i;
			if (g_movieStatus.state == MOVIE_STATE_FAST_REVERSE)
				k = b->num - 1 - i;
			if (b->pictures[k].selected) {
				src = b->data + b->pictures[k].offset;
				len = b->pictures[k].size;
				videoDecBeginPut(&videoDec, &p0, &n0, &p1, &n1);
				b->pictures[k].ts.pos = p0 - videoDec.vibuf.data;
				b->pictures[k].ts.len = len;
				viBufPutTs(&videoDec.vibuf, &b->pictures[k].ts);
				sent = copy2area(p0, n0, p1, n1, src, len, 0, 0);
				videoDecEndPut(&videoDec, sent);
				bytes += sent;
			}
		}
		b->processed += bytes;
		if (bytes != b->current) {
			DPRINTF(("%d of %d bytes sent\n", bytes, b->current));
		}
	}
	pthread_mutex_unlock(&b->lock);
	advanceScan(b);
	return bytes;
}

int scanBufPutTs(ScanBuf *b, long long pts, long long dts, unsigned char *ptr, int len, long long filePos,
    int packetSize, int firstIndex)
{
	volatile TimeStamp ts;
	int result;

	ts.pos = ptr - b->data;
	ts.len = len;
	ts.pts = pts;
	ts.dts = dts;
	ts.filePos = filePos;
	ts.index = 0;
	ts.packetSize = packetSize;
	ts.firstIndex = firstIndex;
	pthread_mutex_lock(&b->lock);
	if (b->tsPut < b->tsSize) {
		((TimeStamp *)b->timestamps)[b->tsPut] = *(TimeStamp *)&ts;
		b->tsCount++;
		b->tsPut++;
		result = 1;
	} else
		result = 0;
	pthread_mutex_unlock(&b->lock);
	return result;
}

void pickBufClear(PickBuf *b)
{
	int i;

	b->size = SCAN_PICTURES;
	b->num = 0;
	b->start = SCAN_PICTURES;
	b->end = SCAN_PICTURES;
	for (i = 0; i < b->size; i++) {
		b->entries[i].type = -1;
		b->entries[i].filePos = -1;
		b->entries[i].index = 0;
		b->entries[i].packetOffset = -1;
		b->entries[i].size = -1;
		b->entries[i].lastPos = -1;
		b->entries[i].lastSize = -1;
		b->entries[i].lastLength = -1;
		b->entries[i].order = PICK_NOT_DECODED;
	}
	b->countI = 0;
	b->countP = 0;
	b->countB = 0;
}

/*
 * Adds the pictures scanned before the oldest one shown, newest first, until an I-picture with
 * another reference picture after it (STEPBACK_FOUND). Returns -1 when nothing is scanned or the
 * buffer is full.
 */
int pickBufAddResersely(PickBuf *b, ScanBuf *scan)
{
	int result = 0;
	int i, n = scan->num;
	volatile ScanPicture *pics = scan->pictures;

	if (!scan->hasData || !scan->scanned)
		return -1;
	for (i = n - 1; i >= 0; i--) {
		if (!b->start) {
			result = -1;
			break;
		}
		if (pics[i].ts.filePos > g_prevDispPacketFilePos)
			continue;
		if (pics[i].ts.filePos == g_prevDispPacketFilePos && pics[i].ts.index >= g_prevDispPictureCount)
			continue;
		b->num++;
		b->start--;
		b->entries[b->start].type = pics[i].type;
		b->entries[b->start].filePos = pics[i].ts.filePos;
		b->entries[b->start].index = pics[i].ts.index;
		b->entries[b->start].packetOffset = pics[i].packetOffset;
		b->entries[b->start].size = pics[i].size;
		b->entries[b->start].lastPos = pics[i].lastPos;
		b->entries[b->start].lastSize = pics[i].lastSize;
		b->entries[b->start].lastLength = pics[i].lastLength;
		if (b->entries[b->start].type == I_TYPE)
			b->countI++;
		else if (b->entries[b->start].type == P_TYPE)
			b->countP++;
		else if (b->entries[b->start].type == B_TYPE)
			b->countB++;
		if (b->entries[b->start].type == I_TYPE && b->countI + b->countP >= 2) {
			g_stepBackStatus = STEPBACK_FOUND;
			break;
		}
	}
	advanceScan(scan);
	return result;
}

/*
 * Numbers the pictures of the buffer in the order they are to be decoded (order), and moves
 * g_prevDisp* to the oldest of them, which the next round searches before. The B-pictures at the
 * start of the buffer, whose reference picture is not in it, are not decoded; nor, when the picture
 * shown before them is a B-picture, are the newest reference picture and the pictures after it
 * (PICK_NO_REFERENCE). Returns 1 when there is a picture to decode.
 */
int pickBufOrderResersely(PickBuf *b, int *haveRef)
{
	int i, last, pending = -1, order, ret;
	volatile PickEntry *p = b->entries;

	for (i = 0; i < b->size; i++)
		p[i].order = PICK_NOT_DECODED;
	i = b->end - 1;
	if (!*haveRef) {
		if (g_prevDispPictureType == I_TYPE || g_prevDispPictureType == P_TYPE) {
			*haveRef = 1;
			last = b->end - 1;
		} else {
			last = -1;
			for (; i >= b->start; i--) {
				if (p[i].type == I_TYPE || p[i].type == P_TYPE) {
					*haveRef = 1;
					last = i - 1;
					break;
				}
			}
			for (i = b->end - 1; i > last; i--)
				p[i].order = PICK_NO_REFERENCE;
		}
	} else
		last = i;
	for (i = last, order = 0; i >= b->start;) {
		if (p[i].type == I_TYPE || p[i].type == P_TYPE) {
			if (pending == -1)
				p[i].order = order++;
			else {
				p[i].order = pending;
				pending = -1;
			}
			i--;
		} else if (p[i].type == B_TYPE || p[i].type == D_TYPE) {
			if (pending == -1)
				pending = order++;
			p[i].order = order++;
			i--;
		}
	}
	for (i = b->start + 1; i < b->end; i++) {
		if (p[i].type == I_TYPE || p[i].type == P_TYPE)
			break;
		p[i - 1].order = PICK_NOT_DECODED;
		p[i].order = PICK_NOT_DECODED;
	}
	ret = 0;
	for (i = b->start; i < b->end; i++) {
		if (p[i].order >= 0 || p[i].order == PICK_NO_REFERENCE) {
			g_prevDispPacketFilePos = p[i].filePos;
			g_prevDispPictureCount = p[i].index;
			g_prevDispPictureType = p[i].type;
			if (p[i].order >= 0)
				ret = 1;
			break;
		}
	}
	return ret;
}

/* Sets range to the bytes from the first I-picture of the buffer to entry index; -1 when there is none before it. */
int pickBufGetFileRangeForOneTargetPicture(PickBuf *b, FileRange *range, int index)
{
	int i, start = -1;

	for (i = b->start; i < b->end; i++) {
		if (b->entries[i].type == I_TYPE) {
			start = i;
			break;
		}
	}
	if (start < 0 || index < start)
		return -1;
	range->start = b->entries[start].filePos;
	range->last = b->entries[index].lastPos;
	range->end = b->entries[index].lastPos + b->entries[index].lastSize;
	range->firstOffset = b->entries[start].packetOffset;
	range->lastLength = b->entries[index].lastLength;
	range->firstIndex = b->entries[start].index;
	return 0;
}

/* Lists the entries to decode in their decode order. */
void pickBufMakeTargetIndexList(PickBuf *b)
{
	int i, j;

	for (i = 0; i < SCAN_PICTURES; i++)
		b->targets[i] = -1;
	b->numTargets = 0;
	for (i = b->end - 1; i >= b->start; i--) {
		if (b->entries[i].order < 0)
			continue;
		for (j = b->numTargets - 1; j >= 0; j--) {
			if (b->entries[i].order < b->entries[b->targets[j]].order)
				b->targets[j + 1] = b->targets[j];
			else {
				b->targets[j + 1] = i;
				b->numTargets++;
				break;
			}
		}
		if (j == -1) {
			b->targets[0] = i;
			b->numTargets++;
		}
	}
}

/* Drops the queued pictures already displayed and queues the targets. */
void pickBufUpdateDecodeTarget(PickBuf *b)
{
	int i, n, j;

	pthread_mutex_lock(&b->lock);
	n = b->dispPos;
	for (i = n, j = 0; i < b->queued; i++, j++)
		b->queue[j] = b->queue[i];
	b->queued -= n;
	b->decodePos -= n;
	b->dispPos -= n;
	for (j = b->queued, i = 0; i < b->numTargets; i++, j++) {
		int k = b->targets[i];
		b->queue[j].filePos = b->entries[k].filePos;
		b->queue[j].index = b->entries[k].index;
	}
	b->queued += b->numTargets;
	pthread_mutex_unlock(&b->lock);
}

void pickBufIncreaseDecodePos(PickBuf *b)
{
	pthread_mutex_lock(&b->lock);
	b->decodePos++;
	pthread_mutex_unlock(&b->lock);
}

void pickBufIncreaseDispPos(PickBuf *b)
{
	pthread_mutex_lock(&b->lock);
	b->dispPos++;
	pthread_mutex_unlock(&b->lock);
}

void pickBufGetDecodePicture(PickBuf *b, PickPicture *pic)
{
	pthread_mutex_lock(&b->lock);
	*pic = b->queue[b->decodePos];
	pthread_mutex_unlock(&b->lock);
}

void pickBufGetDispPicture(PickBuf *b, PickPicture *pic)
{
	pthread_mutex_lock(&b->lock);
	*pic = b->queue[b->dispPos];
	pthread_mutex_unlock(&b->lock);
}
