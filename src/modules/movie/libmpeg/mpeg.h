/*
 * PsIIlibmpeg: decodes an MPEG-1 or MPEG-2 video stream with the IPU and demultiplexes program streams.
 * The interface of the library: the decoder handle, its callbacks and the stream callbacks of the demultiplexer.
 */

#ifndef MPEG_H
#define MPEG_H

#include "ipu.h"

/* Start codes of the video stream and of the program stream, the 24-bit START_CODE_PREFIX included */
#define START_CODE_PREFIX 0x000001
#define PICTURE_START_CODE 0x00000100
#define SEQUENCE_HEADER_CODE 0x000001b3
#define SEQUENCE_END_CODE 0x000001b7
#define GROUP_START_CODE 0x000001b8
#define PACK_START_CODE 0x000001ba

/* stream_id of the MPEG video streams */
#define VIDEO_STREAM 0xe0
#define VIDEO_STREAM_LAST 0xef

/* MPEG picture_coding_type, the value sceMpegGetPicture returns */
#define I_TYPE 1
#define P_TYPE 2
#define B_TYPE 3
#define D_TYPE 4 /* MPEG-1 DC intra-coded picture */

/* MPEG picture_structure */
#define TOP_FIELD 1
#define BOTTOM_FIELD 2
#define FRAME_PICTURE 3

/* sceMpeg.pictureFlags and nextFlags: the coding parameters of the picture */
#define MPEG_FLAG_TYPE 0x7 /* picture_coding_type */
#define MPEG_FLAG_STRUCTURE_SHIFT 3
#define MPEG_FLAG_STRUCTURE (3 << MPEG_FLAG_STRUCTURE_SHIFT)
#define MPEG_FLAG_REPEAT_FIRST_FIELD_SHIFT 5
#define MPEG_FLAG_TOP_FIELD_FIRST_SHIFT 6
#define MPEG_FLAG_TOP_FIELD_FIRST (1 << MPEG_FLAG_TOP_FIELD_FIRST_SHIFT)
#define MPEG_FLAG_PROGRESSIVE_FRAME_SHIFT 7
#define MPEG_FLAG_PROGRESSIVE_SEQUENCE_SHIFT 8

/* The callbacks of sceMpegAddCallback; sceMpegCbData.type */
typedef enum {
	sceMpegCbError,       /* sceMpegCbDataError: a decoding error */
	sceMpegCbNodata,      /* the IPU waits for input: return 0 to end the decoding */
	sceMpegCbStopDMA,     /* before the library uses the IPU itself: stop the input DMA */
	sceMpegCbRestartDMA,  /* after it: resume the input DMA */
	sceMpegCbBackground,  /* called while the IPU converts a picture to RGB */
	sceMpegCbTimeStamp,   /* at each picture start code: fill payload.ts */
	sceMpegCbStr          /* sceMpegCbDataStr: a packet of a stream of sceMpegAddStrCallback */
} sceMpegCbType;
#define MPEG_CB_TYPES 7

/* The streams of sceMpegAddStrCallback */
typedef enum {
	sceMpegStrM2V,   /* MPEG video, stream_id 0xe0-0xef */
	sceMpegStrIPU,   /* private_stream_1, PSS sub-stream 0xffc0 */
	sceMpegStrPCM,   /* private_stream_1, PSS sub-stream 0xffa0 */
	sceMpegStrADPCM, /* private_stream_1, PSS sub-stream 0xffa1 */
	sceMpegStrDATA,  /* private_stream_1, PSS sub-stream 0xff90 */
	sceMpegStrMPA,   /* MPEG audio, stream_id 0xc0-0xdf */
	sceMpegStrAC3,   /* private_stream_1, sub_stream_id 0x80-0x87 */
	sceMpegStrLPCM,  /* private_stream_1, sub_stream_id 0xa0-0xa7 */
	sceMpegStrDTS,   /* private_stream_1, sub_stream_id 0x88-0x8f */
	sceMpegStrSDDS   /* private_stream_1, sub_stream_id 0x90-0x97 */
} sceMpegStrType;
#define MPEG_STR_TYPES 10

typedef struct sceMpeg sceMpeg;
typedef struct MpegDecoder MpegDecoder;

typedef struct {
	int type; /* sceMpegCbType */
	const char *message;
	union {
		int data[10];
		struct {
			long long pts, dts, filePos;
			int index;
		} ts; /* sceMpegCbTimeStamp: the time stamps and position of the picture */
	} payload;
} sceMpegCbData;

typedef struct {
	int type; /* sceMpegCbError */
	const char *message;
} sceMpegCbDataError;

typedef int (*sceMpegCallback)(sceMpeg *mpeg, sceMpegCbData *data, void *arg);

/* A packet of the program stream: its PES header and payload (both may wrap around a ring buffer). */
typedef struct {
	int type; /* sceMpegCbStr */
	unsigned char *header, *data;
	int len;
	long long pts, dts;
} sceMpegCbDataStr;

typedef int (*sceMpegStrCallback)(sceMpeg *mpeg, sceMpegCbDataStr *str, void *arg);

/*
 * The decoder handle. Each call to sceMpegGetPicture returns one frame: a field pair gives the second field
 * its own time stamps (next*).
 */
struct sceMpeg {
	int width;
	int height;
	int frameCount;
	long long pts, dts;
	long long filePos;
	int pictureIndex;
	unsigned long long pictureFlags; /* MPEG_FLAG_* */
	long long nextPts, nextDts;
	long long nextFilePos;
	int nextIndex;
	unsigned long long nextFlags;
	MpegDecoder *decoder;
	int skipBytes; /* bytes before the first start code of the last sceMpegDemuxPssRing */
};

/* mpeg.c */
int sceMpegInit(void);
int sceMpegCreate(sceMpeg *mpeg, void *work, int size);
int sceMpegDelete(sceMpeg *mpeg);
int sceMpegAddBs(sceMpeg *mpeg, void *data, int size);
int sceMpegGetPicture(sceMpeg *mpeg, void *image, int size);
int sceMpegGetPictureRAW8(sceMpeg *mpeg, void *image, int size);
int sceMpegGetPictureRAW8xy(sceMpeg *mpeg, void *image, int x, int y);
void sceMpegSetDecodeMode(sceMpeg *mpeg, int limitI, int limitP, int limitB);
void sceMpegGetDecodeMode(sceMpeg *mpeg, int *limitI, int *limitP, int *limitB);
int sceMpegIsEnd(sceMpeg *mpeg);
int sceMpegIsTooLarge(sceMpeg *mpeg);
int sceMpegIsRefBuffEmpty(sceMpeg *mpeg);
int sceMpegReset(sceMpeg *mpeg);
int sceMpegClearRefBuff(sceMpeg *mpeg);
sceMpegCallback sceMpegAddCallback(sceMpeg *mpeg, int type, sceMpegCallback func, void *arg);
void sceMpegSetDefaultPtsGap(sceMpeg *mpeg, long long gap);
void sceMpegResetDefaultPtsGap(sceMpeg *mpeg);
void sceMpegSetImageBuff(sceMpeg *mpeg, void *image);
int sceMpegDispWidth(sceMpeg *mpeg);
int sceMpegDispHeight(sceMpeg *mpeg);
int *sceMpegDispCenterOffX(sceMpeg *mpeg);
int *sceMpegDispCenterOffY(sceMpeg *mpeg);
int sceSetBrokenLink(sceMpeg *mpeg, int broken);
void sceSetPtm(sceMpeg *mpeg, long long ptm);

/* demux.c */
int sceMpegDemuxPssRing(sceMpeg *mpeg, unsigned char *data, int size, unsigned char *base, int ringSize);
int sceMpegDemuxPss(sceMpeg *mpeg, unsigned char *data, int size);
sceMpegStrCallback sceMpegAddStrCallback(sceMpeg *mpeg, int type, int channel, sceMpegStrCallback func, void *arg);

#endif
