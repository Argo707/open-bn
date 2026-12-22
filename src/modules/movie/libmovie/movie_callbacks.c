/*
 * The stream callbacks of the demuxer: they copy each video and audio packet from the read ring
 * into the scan buffer, the video ring or the audio ring, and record it in the packet table.
 */

#include "movie_data.h"
#include "movie_callbacks.h"
#include "movie_debug.h"
#include <string.h>

#define PSS_AUDIO_SUBHEADER 4 /* in front of the data of each audio packet */

static void scanFirstSequence(unsigned char *data, int size, long long pos);

/*
 * Takes a video packet: into the scan buffer in the fast modes and while searching backwards,
 * into the video ring otherwise, after the saved sequence header in a resumed pass. Returns 0
 * when there is no room.
 */
int videoCallback(sceMpeg *mpeg, sceMpegCbDataStr *str, void *arg)
{
	ReadBuf *b = arg;
	unsigned char *p0, *h0;
	int hn0;
	unsigned char *h1;
	int hn1, n0;
	unsigned char *p1, *src;
	int n1, first, second, copied = 0, firstIndex = 0, len;
	long long pos = readBufGetFilePos(b, str->header - b->data);

	if (!g_firstDemuxStartPosIsSet) {
		g_firstDemuxStartPos = str->header - b->data;
		g_firstDemuxStartPosIsSet = 1;
	}
	src = str->data;
	len = str->len;
	if (g_stepBackStatus == STEPBACK_DECODE) {
		/* Only the bytes of the range */
		if (pos == g_fileRange.start) {
			firstIndex = g_fileRange.firstIndex;
			src += g_fileRange.firstOffset;
			if ((int)src > (int)(b->data + b->size))
				src -= b->size;
			len -= g_fileRange.firstOffset;
		} else if (pos == g_fileRange.last)
			len = g_fileRange.lastLength;
	}
	if (len <= 0)
		return 1;
	first = b->data + b->size - src;
	if (len < first)
		first = len;
	second = len - first;
	if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE
	    || g_stepBackStatus == STEPBACK_SCAN) {
		n0 = scanBufBeginPut(&g_scanBuf, &p0);
		p1 = 0;
		n1 = 0;
		copied = copy2area(p0, n0, p1, n1, src, first, b->data, second);
		scanBufEndPut(&g_scanBuf, copied);
	} else if (g_doRestart && !g_putSeqHead && first + second > 0) {
		int size = g_firstSeqHeadSize;
		unsigned char *header = g_firstSeqHead;
		videoDecBeginPut(&videoDec, &h0, &hn0, &h1, &hn1);
		if (hn0 + hn1 >= first + second + size) {
			int sent = copy2area(h0, hn0, h1, hn1, header, size, 0, 0);
			videoDecEndPut(&videoDec, sent);
			videoDecBeginPut(&videoDec, &p0, &n0, &p1, &n1);
			copied = copy2area(p0, n0, p1, n1, src, first, b->data, second);
			videoDecEndPut(&videoDec, copied);
		}
	} else {
		videoDecBeginPut(&videoDec, &p0, &n0, &p1, &n1);
		copied = copy2area(p0, n0, p1, n1, src, first, b->data, second);
		videoDecEndPut(&videoDec, copied);
	}
	if (copied > 0) {
		if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE
		    || g_stepBackStatus == STEPBACK_SCAN) {
			scanBufPutTs(&g_scanBuf, str->pts, str->dts, p0, copied, pos,
			    str->data - str->header + str->len, firstIndex);
		} else {
			if (g_doRestart && !g_putSeqHead) {
				videoDecPutTs(&videoDec, str->pts, str->dts, h0, g_firstSeqHeadSize, pos,
				    str->data - str->header + str->len, 0);
				g_putSeqHead = 1;
			}
			videoDecPutTs(&videoDec, str->pts, str->dts, p0, copied, pos,
			    str->data - str->header + str->len, firstIndex);
		}
		packetAddTmpPacket(&g_moviePacketInfo, PACKET_VIDEO, pos, copied, str->pts, str->dts);
		if (g_movieStatus.state == MOVIE_STATE_PLAY && !g_firstSeqHeadIsScaned) {
			int head = copied < n0 ? copied : n0;
			scanFirstSequence(p0, head, pos);
			scanFirstSequence(p1, copied - head, pos + head);
		}
	}
	if (!copied)
		g_demux.state = DEMUX_VIDEO_FULL;
	return copied > 0;
}

/*
 * Takes an audio packet: reads the audio header from the first one and, when the audio is played,
 * skips what a resumed pass is not to play. Returns 0 when there is no room or the header is wrong.
 */
int pcmCallback(sceMpeg *mpeg, sceMpegCbDataStr *str, void *arg)
{
	MovieRestart *r = &g_movieRestart;
	ReadBuf *b = arg;
	unsigned char *p0, *p1, *src = 0, *tail = 0;
	int n0, n1, first = 0, second = 0, skip = 0, len = 0, size, ok;
	long long pos;
	int play = 1;

	if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE
	    || g_movieStatus.state == MOVIE_STATE_SLOW_FORWARD || g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE)
		play = 0;
	if (str->len <= (audioDec.type == AUDIO_TYPE_PSS ? PSS_AUDIO_SUBHEADER : 0))
		return 1;
	p0 = 0;
	p1 = 0;
	n0 = 0;
	n1 = 0;
	pthread_mutex_lock(&r->lock);
	pos = readBufGetFilePos(b, str->header - b->data);
	if (!g_doRestart && !r->hasFirstAudio) {
		r->firstAudio = pos;
		r->hasFirstAudio = 1;
	}
	if (g_doRestart && play && pos < r->audioPos) {
		pthread_mutex_unlock(&r->lock);
		return 1;
	}
	if (audioDec.type == AUDIO_TYPE_MPEG) {
		src = str->data;
		tail = b->data;
		len = str->len;
		if (src >= b->data + b->size)
			src -= b->size;
		first = b->data + b->size - src;
		if (len < first)
			first = len;
		second = len - first;
	} else if (audioDec.type == AUDIO_TYPE_PSS) {
		src = str->data + PSS_AUDIO_SUBHEADER;
		if (src >= b->data + b->size)
			src -= b->size;
		len = str->len - PSS_AUDIO_SUBHEADER;
		if (pos == r->firstAudio) {
			if (len < (int)(sizeof(PssAudioHeader) + sizeof(PssAudioBody))
			    || audioDecReadHeader(&audioDec, src) < 0) {
				g_movieStatus.error = MOVIE_ERR_AUDIO;
				g_abort = 1;
				pthread_mutex_unlock(&r->lock);
				return 0;
			}
			src += sizeof(PssAudioHeader) + sizeof(PssAudioBody);
			len -= sizeof(PssAudioHeader) + sizeof(PssAudioBody);
		}
	}
	size = len;
	if (audioDec.type == AUDIO_TYPE_PSS) {
		skip = r->skip;
		if (g_doRestart && play && skip > 0) {
			if (len >= skip) {
				src += skip;
				size -= skip;
				skip = 0;
				if (src >= b->data + b->size)
					src -= b->size;
			} else {
				size = 0;
				skip -= len;
			}
		}
		tail = b->data;
		first = b->data + b->size - src;
		if (size < first)
			first = size;
		second = size - first;
	}
	ok = 1;
	if (play) {
		int copied = 0;
		if (audioDec.type == AUDIO_TYPE_PSS) {
			if (audioDec.header.channels == PSS_AUDIO_MONO) {
				audioDecBeginPutMono(&audioDec, &p0, &n0, &p1, &n1);
				copied = copy2area(p0, n0, p1, n1, src, first, tail, second);
				audioDecEndPutMono(&audioDec, copied);
			} else if (audioDec.header.channels == PSS_AUDIO_STEREO) {
				audioDecBeginPut(&audioDec, &p0, &n0, &p1, &n1);
				copied = copy2area(p0, n0, p1, n1, src, first, tail, second);
				audioDecEndPut(&audioDec, copied);
			}
		}
		if (copied != size)
			ok = 0;
	}
	if (ok) {
		packetAddTmpPacket(&g_moviePacketInfo, PACKET_AUDIO, pos, len, str->pts, str->dts);
		if (audioDec.type == AUDIO_TYPE_PSS)
			r->skip = skip;
	} else
		g_demux.state = DEMUX_AUDIO_FULL;
	pthread_mutex_unlock(&r->lock);
	return ok;
}

/* Copies the two parts s0, s1 into the two parts d0, d1; returns the bytes copied, 0 when they do not fit. */
int copy2area(unsigned char *d0, int dn0, unsigned char *d1, int dn1, unsigned char *s0, int sn0, unsigned char *s1,
    int sn1)
{
	if (dn0 + dn1 < sn0 + sn1)
		return 0;
	if (sn0 >= dn0) {
		memcpy(d0, s0, dn0);
		memcpy(d1, s0 + dn0, sn0 - dn0);
		memcpy(d1 + sn0 - dn0, s1, sn1);
	} else if (sn1 >= dn0 - sn0) {
		memcpy(d0, s0, sn0);
		memcpy(d0 + sn0, s1, dn0 - sn0);
		memcpy(d1, s1 + dn0 - sn0, sn1 - (dn0 - sn0));
	} else {
		memcpy(d0, s0, sn0);
		memcpy(d0 + sn0, s1, sn1);
	}
	return sn0 + sn1;
}

/*
 * Saves the first sequence header of the movie, from its start code to the next picture, sequence,
 * sequence end or GOP start code (its extensions are kept with it).
 */
static void scanFirstSequence(unsigned char *data, int size, long long pos)
{
	unsigned char *p, *src = 0;
	int start, end, n = 0, i;

	if (g_firstSeqHeadIsScaned || !size)
		return;
	start = -1;
	end = -1;
	for (p = data; p < data + size; p++) {
		if (!p[0] && !p[1] && p[2] == 1) {
			int code = p[3];
			if (!g_firstSeqHeadStartIsFound) {
				if (code == CODE_SEQUENCE_HEADER) {
					g_firstSeqHeadStartIsFound = 1;
					start = p - data;
				}
			} else if (code == CODE_PICTURE || code == CODE_SEQUENCE_HEADER || code == CODE_SEQUENCE_END
			    || code == CODE_GROUP) {
				end = p - data;
				break;
			}
		}
	}
	if (start >= 0) {
		g_firstSeqHeadFilePos = pos + start;
		src = data + start;
		n = end >= 0 ? end - start : size - start;
	} else if (g_firstSeqHeadStartIsFound) {
		src = data;
		if (end >= 0)
			n = end;
		else
			n = size;
	}
	if (src && n > 0) {
		if (g_firstSeqHeadSize + n < SEQ_HEADER_SIZE) {
			memcpy(g_firstSeqHead + g_firstSeqHeadSize, src, n);
			g_firstSeqHeadSize += n;
		} else
			g_firstSeqHeadIsScaned = 1;
	}
	if (end >= 0) {
		g_firstSeqHeadIsScaned = 1;
		for (i = 0; i < 8; i++)
			DPRINTF(("%02x ", g_firstSeqHead[i]));
	}
}
