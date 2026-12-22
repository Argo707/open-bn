/*
 * The scan buffer, which finds the pictures in the video data of the fast modes and of the step-back
 * search, and the pick buffer, which keeps the pictures the step-back search found.
 */

#ifndef MOVIE_SCANBUF_H
#define MOVIE_SCANBUF_H

#include <pthread.h>
#include "movie_vibuf.h"

#define SCAN_BYTES (256 * 1024)
#define SCAN_PICTURES 256
#define SCAN_TIMESTAMPS 2048

/* A picture found by the scanner. */
typedef struct {
	int type; /* I_TYPE, ... of mpeg.h */
	int offset, size; /* in the scan buffer */
	TimeStamp ts; /* of the packet the picture starts in, with the index of the picture */
	int packetOffset; /* of the picture in the data of that packet */
	int selected; /* to send to the video ring: the I-pictures */
	long long lastPos; /* the file position of the packet the picture ends in */
	int lastSize; /* of that packet */
	int lastLength; /* of the data of that packet up to the end of the picture */
} ScanPicture;

typedef struct {
	unsigned char data[SCAN_BYTES], temp[SCAN_BYTES];
	int size;
	volatile int count; /* bytes in data */
	volatile long long total; /* bytes ever put */
	volatile long long processed; /* bytes sent to the video ring */
	volatile int hasData, scanned;
	volatile int current; /* bytes of the selected pictures */
	volatile int num; /* pictures found */
	volatile ScanPicture pictures[SCAN_PICTURES];
	volatile int keepStart, keepSize; /* the bytes the next scan starts with */
	pthread_mutex_t lock;
	volatile TimeStamp *timestamps; /* of the data, tsCount of them */
	int tsSize, tsCount, tsPut;
	volatile TimeStamp saved[SCAN_TIMESTAMPS]; /* of the kept bytes, when reading backwards */
	int savedCount;
	volatile TimeStamp last; /* of the packet of the last picture found */
} ScanBuf;

/* PickEntry.order of a picture that is not decoded. */
enum {
	PICK_NOT_DECODED = -1,
	/* The newest reference picture and those after it, after a B-picture was shown (pickBufOrderResersely) */
	PICK_NO_REFERENCE = -2
};

/* A picture the step-back search found. */
typedef struct {
	int type; /* I_TYPE, ... of mpeg.h; -1: an empty entry */
	long long filePos; /* of the packet the picture starts in */
	unsigned index; /* of the picture in that packet */
	int packetOffset; /* of the picture in the data of that packet */
	int size;
	long long lastPos; /* the file position of the packet the picture ends in */
	int lastSize; /* of that packet */
	int lastLength; /* of the data of that packet up to the end of the picture */
	int order; /* the position of the picture among those to decode, or PICK_* */
} PickEntry;

/* A picture to decode and to display. */
typedef struct {
	volatile long long filePos;
	volatile int index;
} PickPicture;

typedef struct {
	int size, num;
	int start, end; /* entries[start] to entries[end - 1], oldest first: filled backwards */
	volatile PickEntry entries[SCAN_PICTURES];
	int countI, countP, countB;
	int targets[SCAN_PICTURES], numTargets; /* the entries to decode, in decode order */
	int done; /* always 0: the decode thread checks it */
	int which; /* the target being read */
	int decoded; /* targets decoded */
	PickPicture queue[SCAN_PICTURES]; /* the targets to decode and display, in order */
	int queued;
	pthread_mutex_t lock;
	int decodePos, dispPos; /* in queue */
} PickBuf;

/* The bytes of the file that decode one target: from its I-picture to its end. */
typedef struct {
	long long start; /* the packet the I-picture starts in */
	long long last; /* the packet the target ends in */
	long long end; /* the end of that packet */
	int firstOffset; /* of the I-picture in the data of the first packet */
	int lastLength; /* of the data of the last packet up to the end of the target */
	int firstIndex; /* of the I-picture in the first packet */
} FileRange;

void scanBufCreate(ScanBuf *b, volatile TimeStamp *ts, int count);
void scanBufDelete(ScanBuf *b);
int scanBufBeginPut(ScanBuf *b, unsigned char **p);
int scanBufEndPut(ScanBuf *b, int size);
int scanBufHasData(ScanBuf *b);
int scanBufScanPicture(ScanBuf *b);
int scanBufSendDataToViBuf(ScanBuf *b);
int scanBufPutTs(ScanBuf *b, long long pts, long long dts, unsigned char *ptr, int len, long long filePos,
    int packetSize, int firstIndex);
void pickBufClear(PickBuf *b);
int pickBufAddResersely(PickBuf *b, ScanBuf *scan);
int pickBufOrderResersely(PickBuf *b, int *haveRef);
int pickBufGetFileRangeForOneTargetPicture(PickBuf *b, FileRange *range, int index);
void pickBufMakeTargetIndexList(PickBuf *b);
void pickBufUpdateDecodeTarget(PickBuf *b);
void pickBufIncreaseDecodePos(PickBuf *b);
void pickBufIncreaseDispPos(PickBuf *b);
void pickBufGetDecodePicture(PickBuf *b, PickPicture *pic);
void pickBufGetDispPicture(PickBuf *b, PickPicture *pic);

#endif
