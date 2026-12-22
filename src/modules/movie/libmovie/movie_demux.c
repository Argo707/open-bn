/*
 * The demuxer (movie_demux.h). Backwards, it is given each read unit from its first pack header,
 * and must take the unit whole.
 */

#include "movie_data.h"
#include "movie_debug.h"
#include <string.h>

#define PACK_HEADER_SIZE 14 /* without its stuffing bytes */
#define PROGRAM_END_SIZE 4 /* the end code of the stream */

static void demuxData(Demux *d, int limit);

void demuxInit(Demux *d, long long size)
{
	d->busy = 0;
	pthread_mutex_init(&d->lock, 0);
	d->processed = 0;
	d->state = DEMUX_RUNNING;
	d->remaining = size;
	d->packetResult = 0;
}

void demuxTerm(Demux *d)
{
	d->busy = 0;
	pthread_mutex_destroy(&d->lock);
}

/* Demuxes at most limit bytes (all with -1), unless another thread is demuxing. */
void demuxDemux(Demux *d, int limit)
{
	int run = 0;

	if (d->state == DEMUX_FINISHED)
		return;
	pthread_mutex_lock(&d->lock);
	if (!d->busy) {
		d->busy = 1;
		run = 1;
	}
	pthread_mutex_unlock(&d->lock);
	if (run == 1) {
		demuxData(d, limit);
		pthread_mutex_lock(&d->lock);
		d->busy = 0;
		pthread_mutex_unlock(&d->lock);
	}
}

/*
 * Returns 1 when the pack header at offset is an MPEG-2 one followed by a start code, 0 when it is
 * not, -1 when it does not fit in size.
 */
static int checkPack(unsigned char *data, int size, int offset)
{
	int valid = 1, stuffing, next;
	int x = offset + START_CODE_SIZE;

	if ((data[x] >> 6) != 1) /* the '01' of MPEG-2 */
		valid = 0;
	stuffing = data[offset + PACK_HEADER_SIZE - 1] & 7; /* pack_stuffing_length, in the last byte */
	next = offset + PACK_HEADER_SIZE;
	next += stuffing;
	if (data[next] || data[next + 1] || data[next + 2] != 1)
		valid = 0;
	next += 3; /* the 00 00 01 of the next start code */
	if (next > size)
		valid = -1;
	return valid;
}

/* Returns the offset of the first valid pack header, -1 when there is none. */
static int findPack(unsigned char *data, int size)
{
	int result = 0, offset = 0, i;
	unsigned char *p = data;

	for (;;) {
		if (!p[0] && !p[1] && p[2] == 1 && p[3] == CODE_PACK) {
			result = checkPack(data, size, offset);
			if (result == 0) {
				for (i = 0; i < 32; i++)
					DPRINTF(("%02x ", p[i]));
			} else
				break;
		}
		offset++;
		p++;
		if (offset + START_CODE_SIZE > size)
			break;
	}
	return result == 1 ? offset : -1;
}

/* Demuxes the next data of the read ring, and moves the state on at the end of the data. */
static void demuxData(Demux *d, int limit)
{
	unsigned char *data = 0;
	int size, used, consumed;

	if (d->state == DEMUX_FINISHED)
		return;
	if (d->state == DEMUX_ERROR) {
		VIDEO_DEC_END(&videoDec);
		return;
	}
	if (d->state != DEMUX_END) {
		if ((g_movieStatus.state == MOVIE_STATE_FAST_FORWARD || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE)
		    && scanBufHasData(&g_scanBuf)) {
			scanBufSendDataToViBuf(&g_scanBuf);
			if (scanBufHasData(&g_scanBuf)) {
				d->state = DEMUX_SCAN_PENDING;
				return;
			}
		}
		if (d->packetResult < 0) {
			d->packetResult = packetPostProcessForDemux(&g_moviePacketInfo);
			if (d->packetResult < 0) {
				d->state = DEMUX_PACKET_ERROR;
				return;
			}
		}
		size = readBufBeginGet(&g_readBuf, &data);
		if (d->state != DEMUX_DRAINING && size > 0) {
			d->state = DEMUX_RUNNING;
			if (g_movieStatus.state == MOVIE_STATE_FAST_REVERSE || g_stepBackStatus == STEPBACK_SCAN) {
				unsigned char *p0, *p1, *src;
				int n0, n1, len, offset;
				readBufBeginDevideRing(&g_readBuf, &p0, &n0, &p1, &n1, data, size);
				if (n0 >= READ_UNIT || !n1) {
					src = p0;
					len = n0;
				} else {
					memcpy(g_codeSearchBuf, p0, n0);
					memcpy(g_codeSearchBuf + n0, p1, READ_UNIT - n0);
					len = n0 + n1;
					if (len > READ_UNIT)
						len = READ_UNIT;
					src = g_codeSearchBuf;
				}
				offset = findPack(src, len);
				if (offset >= 0) {
					if (offset < n0)
						data = p0 + offset;
					else
						data = p1 + offset - n0;
					size -= offset;
				} else {
					d->state = DEMUX_ERROR;
					movieSetMovieErr(MOVIE_ERR_NO_PACK);
					VIDEO_DEC_END(&videoDec);
					return;
				}
			}
			if (limit >= 0 && limit < size)
				size = limit;
			packetPreProcessForDemux(&g_moviePacketInfo);
			used = sceMpegDemuxPssRing(&videoDec.mpeg, data, size, g_readBuf.data, g_readBuf.size);
			if (!used && d->state == DEMUX_RUNNING) {
				d->state = DEMUX_ERROR;
				movieSetMovieErr(MOVIE_ERR_DEMUX);
				VIDEO_DEC_END(&videoDec);
				return;
			}
			if ((g_movieStatus.state == MOVIE_STATE_FAST_REVERSE || g_stepBackStatus == STEPBACK_SCAN)
			    && d->processed && used != size) {
				d->state = DEMUX_ERROR;
				movieSetMovieErr(MOVIE_ERR_DEMUX_PARTIAL);
				VIDEO_DEC_END(&videoDec);
				return;
			}
			if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD
			    || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE) {
				scanBufScanPicture(&g_scanBuf);
				scanBufSendDataToViBuf(&g_scanBuf);
			}
			if (g_stepBackStatus == STEPBACK_SCAN) {
				scanBufScanPicture(&g_scanBuf);
				pickBufAddResersely(&g_pickBuf, &g_scanBuf);
			}
			d->packetResult = packetPostProcessForDemux(&g_moviePacketInfo);
			if (g_movieStatus.state == MOVIE_STATE_FAST_REVERSE || g_stepBackStatus == STEPBACK_SCAN)
				consumed = size;
			else
				consumed = used;
			if (consumed > 0) {
				readBufEndGet(&g_readBuf, consumed);
				d->remaining -= consumed;
				d->processed += consumed;
			}
		}
	}
	if (d->state == DEMUX_RUNNING) {
		if (g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE) {
			if (g_stepBackStatus == STEPBACK_SCAN && d->remaining <= g_firstDemuxStartPos)
				d->state = DEMUX_END;
		} else if (g_movieStatus.state == MOVIE_STATE_FAST_REVERSE) {
			if (d->remaining <= g_firstDemuxStartPos) {
				d->state = DEMUX_DRAINING;
				if (!scanBufHasData(&g_scanBuf))
					d->state = DEMUX_END;
			}
		} else if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD) {
			if (d->remaining <= PROGRAM_END_SIZE) {
				d->state = DEMUX_DRAINING;
				if (!scanBufHasData(&g_scanBuf))
					d->state = DEMUX_END;
			}
		} else if (d->remaining <= PROGRAM_END_SIZE)
			d->state = DEMUX_END;
	}
	if (d->state == DEMUX_END && g_movieStatus.state != MOVIE_STATE_SLOW_REVERSE && videoDecFlush(&videoDec))
		d->state = DEMUX_FINISHED;
	return;
}

int demuxStopped(Demux *d)
{
	return d->state >= DEMUX_VIDEO_FULL && d->state <= DEMUX_PACKET_ERROR;
}

int demuxFinished(Demux *d)
{
	return d->state == DEMUX_FINISHED;
}
