/*
 * The video input ring: demuxed video data waiting for the IPU, sent to it by DMA in blocks, and
 * the time stamps of the data in the ring.
 */

#ifndef MOVIE_VIBUF_H
#define MOVIE_VIBUF_H

#include <pthread.h>
#include "ipu.h"

#define VIBUF_BLOCK 2048 /* the DMA unit */
#define VIBUF_BLOCKS 512
#define VIBUF_TAG_SIZE ((VIBUF_BLOCKS + 1) * QWORD_SIZE) /* one DMA tag per block, and the end tag */
#define VIBUF_TIMESTAMPS 1024

/* The time stamp of a piece of a ring: of a video packet, or of a picture found by the scanner. */
typedef struct {
	int pos, len; /* the bytes in the ring */
	long long pts, dts; /* -1: none */
	long long filePos; /* of the packet */
	int index; /* of the picture in its packet, counted by the scanner */
	int packetSize; /* of the packet, header included */
	int firstIndex; /* the index in its packet of the first picture in these bytes */
} TimeStamp;

typedef struct {
	unsigned char *data;
	int count; /* of blocks */
	int dmaStart, dmaCount; /* the blocks queued to the IPU */
	int pendingBytes; /* put after the queued blocks, not queued yet */
	int size; /* bytes */
	IpuDmaEnv dma; /* the DMA state saved while the transfer is stopped */
	pthread_mutex_t lock;
	int active; /* the DMA is not stopped */
	long long total; /* bytes ever put */
	volatile TimeStamp *timestamps; /* a ring of tsSize, tsCount of them from tsPut back */
	int tsSize, tsCount, tsPut;
	TimeStamp videoTime; /* of the data the decoder took last */
} ViBuf;

void InitTimeStamp(volatile TimeStamp *ts);
int viBufCreate(ViBuf *b, unsigned char *data, void *tag, int count, TimeStamp *ts, int tsSize);
int viBufReset(ViBuf *b);
void viBufSetVideoTimeStamp(ViBuf *b, volatile TimeStamp *ts);
void viBufGetVideoTimeStamp(ViBuf *b, volatile TimeStamp *ts);
void viBufBeginPut(ViBuf *b, unsigned char **p0, int *n0, unsigned char **p1, int *n1);
void viBufEndPut(ViBuf *b, int len);
int viBufAddDMA(ViBuf *b);
int viBufStopDMA(ViBuf *b);
int viBufRestartDMA(ViBuf *b);
int viBufDelete(ViBuf *b);
int viBufIsActive(ViBuf *b);
int viBufCount(ViBuf *b);
void viBufFlush(ViBuf *b);
int viBufModifyPts(ViBuf *b, volatile TimeStamp *ts);
int viBufPutTs(ViBuf *b, volatile TimeStamp *ts);
int viBufGetTs(ViBuf *b, volatile TimeStamp *ts);
int viBufMinCount(ViBuf *b);

#endif
