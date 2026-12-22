/*
 * The video output ring: the decoded pictures waiting for display, with what is known of each.
 */

#ifndef MOVIE_VOBUF_H
#define MOVIE_VOBUF_H

#include "mpeg.h"

#define VO_BUF_SIZE 3
#define VO_MAX_WIDTH 720
#define VO_MAX_HEIGHT 480
#define VO_PIXEL_BYTES 4 /* RGBA32 */
#define MACROBLOCK_SIZE 16
#define VO_MAX_MACROBLOCKS (VO_MAX_WIDTH / MACROBLOCK_SIZE * (VO_MAX_HEIGHT / MACROBLOCK_SIZE)) /* in one slot */

/*
 * A decoded picture. The fields up to coding have the layout of the head of sceMpeg, which
 * describes the picture sceMpegGetPicture returned last.
 */
typedef struct {
	int width, height;
	int frame; /* counted from the first picture decoded, which is 0 */
	long long pts, dts;
	long long filePos; /* of the packet the picture starts in */
	unsigned index; /* of the picture in that packet */
	union {
		long long flags;
		struct {
			unsigned int pictureType : 3; /* I_TYPE, ... */
			unsigned int pictureStructure : 2;
			unsigned int repeatFirstField : 1;
			unsigned int topFieldFirst : 1;
			unsigned int progressiveFrame : 1;
			unsigned int progressive : 1; /* progressive_sequence */
		} bits;
	} coding;
	long long time; /* the PTS, or for a picture without one an earlier time (SetPictureInfo) */
} PictureInfo;

typedef struct {
	void *data[VO_BUF_SIZE];
	int size;
	int writeCount;
	int readCount;
	PictureInfo picture[VO_BUF_SIZE];
	PictureInfo intra[VO_BUF_SIZE]; /* the last I-picture decoded up to each picture */
	PictureInfo lastIntra;
} VoBuf;

void voBufClean(VoBuf *buf);
void voBufCreate(VoBuf *buf, void **data, int size);
void voBufDelete(VoBuf *buf);
int voBufCount(VoBuf *buf);
int voBufIsEmpty(VoBuf *buf);
int voBufIsFull(VoBuf *buf);
int voBufGetWriteIndex(VoBuf *buf);
int voBufGetReadIndex(VoBuf *buf);
void voBufSetPictureInfo(VoBuf *buf, PictureInfo *info);

#endif
