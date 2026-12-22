/*
 * The video decoder: an sceMpeg decoder fed from the video input ring.
 */

#ifndef MOVIE_VIDEODEC_H
#define MOVIE_VIDEODEC_H

#include "mpeg.h"
#include "movie_vibuf.h"

#define START_CODE_PREFIX_SIZE 3 /* 00 00 01 */
#define START_CODE_SIZE 4 /* the prefix and the code byte */

/* The byte that follows the 00 00 01 prefix, of the start codes of mpeg.h. */
#define START_CODE_BYTE(code) ((code) & 0xff)
#define CODE_PICTURE START_CODE_BYTE(PICTURE_START_CODE)
#define CODE_SEQUENCE_HEADER START_CODE_BYTE(SEQUENCE_HEADER_CODE)
#define CODE_SEQUENCE_END START_CODE_BYTE(SEQUENCE_END_CODE)
#define CODE_GROUP START_CODE_BYTE(GROUP_START_CODE)
#define CODE_PACK START_CODE_BYTE(PACK_START_CODE)
/* picture_coding_type of the picture header whose start code is at p, after the 10 bits of temporal_reference */
#define PICTURE_CODING_TYPE(p) ((p)[START_CODE_SIZE + 1] >> 3 & 7)

typedef struct {
	sceMpeg mpeg;
	ViBuf vibuf;
	long long filePos; /* of the picture the decoder took last */
	int index; /* in its packet */
} VideoDec;

int videoDecCreate(VideoDec *dec, void *work, int size, unsigned char *data, void *tags, int count, TimeStamp *ts,
    int tsSize);
int videoDecSetStream(VideoDec *dec, int type, int ch, sceMpegStrCallback cb, void *arg);
void videoDecBeginPut(VideoDec *dec, RingSpan *span);
void videoDecEndPut(VideoDec *dec, int size);
void videoDecReset(VideoDec *dec);
int videoDecDelete(VideoDec *dec);
int videoDecPutTs(VideoDec *dec, long long pts, long long dts, unsigned char *ptr, int len, long long filePos,
    int packetSize, int firstIndex);
int videoDecFlush(VideoDec *dec);

/*
 * Ends the video for good: the first sequence end code follows the data put so far and rounds its block up, the
 * second fills a block of its own.
 */
#define VIDEO_DEC_END(dec) \
	{ \
		videoDecFlush(dec); \
		videoDecFlush(dec); \
	}

/* The sceMpeg callbacks */
int mpegError(sceMpeg *mpeg, sceMpegCbData *data, void *arg);
int mpegNodata(sceMpeg *mpeg, sceMpegCbData *data, void *arg);
int mpegStopDMA(sceMpeg *mpeg, sceMpegCbData *data, void *arg);
int mpegRestartDMA(sceMpeg *mpeg, sceMpegCbData *data, void *arg);
int mpegTS(sceMpeg *mpeg, sceMpegCbData *data, void *arg);
int mpegBackground(sceMpeg *mpeg, sceMpegCbData *data, void *arg);

#endif
