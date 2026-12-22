/*
 * The stream callbacks of the demuxer: they copy each video and audio packet from the read ring
 * into the scan buffer, the video ring or the audio ring, and record it in the packet table.
 */

#include "movie_data.h"
#include "movie_callbacks.h"
#include <string.h>

#define PSS_AUDIO_SUBHEADER 4 /* in front of the data of each audio packet */

static void scanFirstSequence(unsigned char *data, int size);

/*
 * Takes a video packet: into the scan buffer in the fast modes and while searching backwards,
 * into the video ring otherwise, after the saved sequence header in a resumed pass. Returns 0
 * when there is no room.
 */
int videoCallback(sceMpeg *mpeg, sceMpegCbDataStr *str, void *arg)
{
	ReadBuf *b = arg;
	RingSpan packet, space;
	unsigned char *header = 0, *src = str->data;
	int copied = 0, firstIndex = 0, len = str->len;
	int scan = g_movieStatus.state == MOVIE_STATE_FAST_FORWARD || READING_BACKWARDS();
	int putHeader = !scan && g_doRestart && !g_putSeqHead;
	long long pos = readBufGetFilePos(b, str->header - b->data);

	if (!g_firstDemuxStartPosIsSet) {
		g_firstDemuxStartPos = str->header - b->data;
		g_firstDemuxStartPosIsSet = 1;
	}
	if (g_stepBackStatus == STEPBACK_DECODE) {
		/* Only the bytes of the range */
		if (pos == g_fileRange.start) {
			firstIndex = g_fileRange.firstIndex;
			src += g_fileRange.firstOffset;
			len -= g_fileRange.firstOffset;
		} else if (pos == g_fileRange.last)
			len = g_fileRange.lastLength;
	}
	if (len <= 0)
		return 1;
	ringMakeSpan(&packet, b->data, b->size, src, len);
	if (scan) {
		space.firstSize = scanBufBeginPut(&g_scanBuf, &space.first);
		space.second = 0;
		space.secondSize = 0;
		copied = ringCopySpan(&space, &packet);
		scanBufEndPut(&g_scanBuf, copied);
	} else {
		videoDecBeginPut(&videoDec, &space);
		if (putHeader && RING_SPAN_SIZE(&space) >= len + g_firstSeqHeadSize) {
			header = space.first;
			videoDecEndPut(&videoDec, ringCopyData(&space, g_firstSeqHead, g_firstSeqHeadSize));
			videoDecBeginPut(&videoDec, &space);
		}
		if (!putHeader || header) {
			copied = ringCopySpan(&space, &packet);
			videoDecEndPut(&videoDec, copied);
		}
	}
	if (copied > 0) {
		int packetSize = str->data - str->header + str->len;
		if (scan)
			scanBufPutTs(&g_scanBuf, str->pts, str->dts, space.first, copied, pos, packetSize, firstIndex);
		else {
			if (putHeader) {
				videoDecPutTs(&videoDec, str->pts, str->dts, header, g_firstSeqHeadSize, pos,
				    packetSize, 0);
				g_putSeqHead = 1;
			}
			videoDecPutTs(&videoDec, str->pts, str->dts, space.first, copied, pos, packetSize, firstIndex);
		}
		packetAddTmpPacket(&g_moviePacketInfo, PACKET_VIDEO, pos, copied, str->pts, str->dts);
		if (g_movieStatus.state == MOVIE_STATE_PLAY && !g_firstSeqHeadIsScanned) {
			int head = copied < space.firstSize ? copied : space.firstSize;
			scanFirstSequence(space.first, head);
			scanFirstSequence(space.second, copied - head);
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
	unsigned char *src = 0;
	int skip = 0, len = str->len, size, ok;
	long long pos;
	int play = !MOVIE_STATE_IS_TRICK(g_movieStatus.state);

	if (str->len <= (audioDec.type == AUDIO_TYPE_PSS ? PSS_AUDIO_SUBHEADER : 0))
		return 1;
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
	if (audioDec.type == AUDIO_TYPE_PSS) {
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
			} else {
				size = 0;
				skip -= len;
			}
		}
	}
	ok = 1;
	if (play) {
		int copied = 0;
		if (audioDec.type == AUDIO_TYPE_PSS) {
			RingSpan packet, space;
			ringMakeSpan(&packet, b->data, b->size, src, size);
			if (audioDec.header.channels == PSS_AUDIO_MONO) {
				audioDecBeginPutMono(&audioDec, &space);
				copied = ringCopySpan(&space, &packet);
				audioDecEndPutMono(&audioDec, copied);
			} else if (audioDec.header.channels == PSS_AUDIO_STEREO) {
				audioDecBeginPut(&audioDec, &space);
				copied = ringCopySpan(&space, &packet);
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

/*
 * Saves the first sequence header of the movie, from its start code to the next picture, sequence,
 * sequence end or GOP start code (its extensions are kept with it).
 */
static void scanFirstSequence(unsigned char *data, int size)
{
	unsigned char *p, *src = 0;
	int start, end, n = 0;

	if (g_firstSeqHeadIsScanned || !size)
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
			g_firstSeqHeadIsScanned = 1;
	}
	if (end >= 0)
		g_firstSeqHeadIsScanned = 1;
}
