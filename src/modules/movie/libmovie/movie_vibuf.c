/*
 * The video input ring (movie_vibuf.h). The demuxer puts bytes after the blocks queued to the IPU;
 * when the decoder needs data, the whole blocks put are queued to the IPU DMA, a few at a time.
 */

#include "movie_data.h"
#include "movie_debug.h"
#include <unistd.h>

#define MIN(a, b) ((a)<(b)?(a):(b))
#define MAX(a, b) ((a)>(b)?(a):(b))

#define VIBUF_WAIT_US 10000 /* the sleep of the decoder while it waits for video data */
#define VIBUF_FREE_BLOCKS 2 /* left free in front of the queued blocks */
/* The most blocks queued at once: with few pictures decoded ahead, and with more */
#define DMA_QUEUE_SHORT 64
#define DMA_QUEUE_LONG 128
/* The bytes the decoder waits for: in the fast and slow modes, and in play */
#define VIBUF_MIN_TRICK (300 * 1024)
#define VIBUF_MIN_PLAY (960 * 1024)

static int blockIndex(ViBuf *b, unsigned char *p)
{
	return (unsigned)(p - b->data) / VIBUF_BLOCK;
}

void InitTimeStamp(volatile TimeStamp *ts)
{
	ts->pts = -1;
	ts->dts = -1;
	ts->pos = -1;
	ts->len = 0;
	ts->filePos = -1;
	ts->index = 0;
}

int viBufCreate(ViBuf *b, unsigned char *data, void *tag, int count, TimeStamp *ts, int tsSize)
{
	b->count = count;
	b->data = data;
	b->size = count * VIBUF_BLOCK;
	b->timestamps = ts;
	b->tsSize = tsSize;
	pthread_mutex_init(&b->lock, 0);
	viBufReset(b);
	b->total = 0;
	return 1;
}

int viBufReset(ViBuf *b)
{
	struct ps2_pstop stop;
	int i;

	b->dmaStart = 0;
	b->dmaCount = 0;
	b->pendingBytes = 0;
	b->active = 1;
	b->tsCount = 0;
	b->tsPut = 0;
	for (i = 0; i < b->tsSize; i++)
		InitTimeStamp(&b->timestamps[i]);
	InitTimeStamp(&b->videoTime);
	ioctl(ps2ipu_fd, PS2IOC_SENDSTOP, &stop);
	return 1;
}

void viBufSetVideoTimeStamp(ViBuf *b, volatile TimeStamp *ts)
{
	b->videoTime = *(TimeStamp *)ts;
}

void viBufGetVideoTimeStamp(ViBuf *b, volatile TimeStamp *ts)
{
	*(TimeStamp *)ts = b->videoTime;
}

void viBufBeginPut(ViBuf *b, unsigned char **p0, int *n0, unsigned char **p1, int *n1)
{
	int pos, len, freeBytes;

	pthread_mutex_lock(&b->lock);
	pos = ((b->dmaStart + b->dmaCount) * VIBUF_BLOCK + b->pendingBytes);
	freeBytes = (b->count - VIBUF_FREE_BLOCKS - b->dmaCount) * VIBUF_BLOCK;
	pos %= b->size;
	len = freeBytes - b->pendingBytes;
	if (len <= b->size - pos) {
		*p0 = b->data + pos;
		*n0 = len;
		*p1 = 0;
		*n1 = 0;
	} else {
		*p0 = b->data + pos;
		*n0 = b->size - pos;
		*p1 = b->data;
		*n1 = len - (b->size - pos);
	}
	pthread_mutex_unlock(&b->lock);
}

void viBufEndPut(ViBuf *b, int len)
{
	pthread_mutex_lock(&b->lock);
	b->pendingBytes += len;
	b->total += len;
	pthread_mutex_unlock(&b->lock);
}

/*
 * Queues the whole blocks put to the IPU DMA, after dropping those it has taken. With nothing
 * queued it ends the stream at the end of the data, or sleeps until the read thread has put enough.
 */
int viBufAddDMA(ViBuf *b)
{
	struct ps2_packet packet;
	struct ps2_pstop stop;
	unsigned char *p, *end;
	int used, add, frames, limit, next;

	pthread_mutex_lock(&b->lock);
	if (!b->active) {
		pthread_mutex_unlock(&b->lock);
		return 0;
	}
	ioctl(ps2ipu_fd, PS2IOC_SENDSTOP, &stop);
	p = stop.ptr;
	if (!p) {
		if (stop.qct > 1)
			p = b->data;
		else
			p = b->data + ((b->dmaStart + b->dmaCount) % b->count) * VIBUF_BLOCK;
	}
	used = (blockIndex(b, p) + b->count - b->dmaStart) % b->count;
	b->dmaStart = (b->dmaStart + used) % b->count;
	b->dmaCount -= used;
	next = (b->dmaStart + b->dmaCount) % b->count;
	add = b->pendingBytes / VIBUF_BLOCK;
	frames = voBufCount(&voBuf);
	if (voBuf.size < VO_BUF_SIZE) {
		if (frames == 0)
			limit = DMA_QUEUE_SHORT;
		else if (frames == 1)
			limit = DMA_QUEUE_SHORT;
		else
			limit = DMA_QUEUE_LONG;
	} else {
		if (frames == 0)
			limit = DMA_QUEUE_SHORT;
		else if (frames == 1)
			limit = DMA_QUEUE_SHORT;
		else if (frames == 2)
			limit = DMA_QUEUE_SHORT;
		else if (frames == 3)
			limit = DMA_QUEUE_LONG;
		else
			limit = DMA_QUEUE_LONG;
	}
	if (b->dmaCount + add < limit)
		limit = b->dmaCount + add;
	add = limit - b->dmaCount;
	add = MAX(add, 0);
	b->pendingBytes -= add * VIBUF_BLOCK;
	b->dmaCount += add;
	next = (b->dmaStart + b->dmaCount) % b->count;
	end = b->data + next * VIBUF_BLOCK;
	if (b->dmaCount) {
		if (end < p) {
			packet.ptr = p;
			packet.len = b->data + b->size - p;
			ioctl(ps2ipu_fd, PS2IOC_SENDA, &packet);
			p = b->data;
		}
		packet.len = end - p;
		if (packet.len) {
			packet.ptr = p;
			ioctl(ps2ipu_fd, PS2IOC_SENDA, &packet);
		}
	}
	pthread_mutex_unlock(&b->lock);
	if (!b->dmaCount) {
		if (demuxFinished(&g_demux) || (g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE && g_readTh_returned)) {
			VIDEO_DEC_END(&videoDec);
		} else if (g_movieStatus.state != MOVIE_STATE_SLOW_REVERSE) {
			do {
				g_sleepSendToIpu = 1;
				pthread_cond_signal(&g_waitRead_cond);
				usleep(VIBUF_WAIT_US);
				g_sleepSendToIpu = 0;
			} while (viBufCount(b) < viBufMinCount(b) && !demuxFinished(&g_demux) && !g_abort);
		}
	}
	return 1;
}

/* Stops the DMA to the IPU and saves where it stopped. */
int viBufStopDMA(ViBuf *b)
{
	pthread_mutex_lock(&b->lock);
	b->active = 0;
	ioctl(ps2ipu_fd, PS2IOC_SENDSTOP, &b->dma.sendStop);
	while (ps2ipu_regs[IPU_CTRL] & IPU_CTRL_OFC) /* until the output FIFO is empty */
		;
	b->dma.bp = ps2ipu_regs[IPU_BP];
	b->dma.ctrl = ps2ipu_regs[IPU_CTRL];
	pthread_mutex_unlock(&b->lock);
	return 1;
}

/* Queues again what viBufStopDMA stopped, from the bytes that were still in the IPU input FIFO. */
int viBufRestartDMA(ViBuf *b)
{
	struct ps2_packet packet;
	unsigned int bp = b->dma.bp;
	int offset = bp & IPU_BP_BP; /* the bit position in the first quadword */
	int buffered = IPU_BP_FIFO_BYTES(bp);
	unsigned char *p, *end;

	pthread_mutex_lock(&b->lock);
	end = b->data + ((b->dmaStart + b->dmaCount) % b->count) * VIBUF_BLOCK;
	p = b->dma.sendStop.ptr;
	if (!p)
		p = b->dma.sendStop.qct > 1 ? b->data : end;
	p = b->data + ((p - b->data + b->size - buffered) % b->size);
	if (b->dmaCount) {
		while (IPU_BUSY())
			;
		ps2ipu_regs[IPU_CMD] = IPU_BCLR | offset;
		while (IPU_BUSY())
			;
		if (end < p) {
			packet.ptr = p;
			packet.len = b->data + b->size - p;
			ioctl(ps2ipu_fd, PS2IOC_SENDA, &packet);
			p = b->data;
		}
		packet.len = end - p;
		if (packet.len) {
			packet.ptr = p;
			ioctl(ps2ipu_fd, PS2IOC_SENDA, &packet);
		}
	}
	b->active = 1;
	pthread_mutex_unlock(&b->lock);
	return 1;
}

int viBufDelete(ViBuf *b)
{
	struct ps2_pstop stop;

	ioctl(ps2ipu_fd, PS2IOC_SENDSTOP, &stop);
	pthread_mutex_destroy(&b->lock);
	return 1;
}

int viBufIsActive(ViBuf *b)
{
	int active;

	pthread_mutex_lock(&b->lock);
	active = b->active;
	pthread_mutex_unlock(&b->lock);
	return active;
}

int viBufCount(ViBuf *b)
{
	return b->dmaCount * VIBUF_BLOCK + b->pendingBytes;
}

/* Rounds the bytes put up to a whole block, so that they can be queued. */
void viBufFlush(ViBuf *b)
{
	pthread_mutex_lock(&b->lock);
	b->pendingBytes = (b->pendingBytes + VIBUF_BLOCK - 1) / VIBUF_BLOCK * VIBUF_BLOCK;
	pthread_mutex_unlock(&b->lock);
}

/* Trims the time stamps whose bytes the new time stamp ts overwrites, and drops those left empty. */
int viBufModifyPts(ViBuf *b, volatile TimeStamp *ts)
{
	int i = (b->tsPut - b->tsCount + b->tsSize) % b->tsSize;
	int more = 1;
	volatile TimeStamp *old;

	if (b->tsCount > 0) {
		while (more && (old = &b->timestamps[i])->len && ts->len) {
			int off = old->pos + b->size - ts->pos;
			int len = ts->len;
			if (off % b->size < len) {
				int n = MIN(old->len, ts->pos + ts->len - old->pos);
				old->pos = (old->pos + n) % b->size;
				old->len -= n;
				if (!old->len) {
					if (old->pts >= 0) {
						old->pts = -1;
						old->dts = -1;
						old->pos = 0;
						old->len = 0;
					}
					b->tsCount = MAX(b->tsCount - 1, 0);
				}
			} else
				more = 0;
			i = (i + 1) % b->tsSize;
		}
	}
	return 0;
}

int viBufPutTs(ViBuf *b, volatile TimeStamp *ts)
{
	int result = 0;

	pthread_mutex_lock(&b->lock);
	if (b->tsCount < b->tsSize) {
		viBufModifyPts(b, ts);
		b->timestamps[b->tsPut].pts = ts->pts;
		b->timestamps[b->tsPut].dts = ts->dts;
		b->timestamps[b->tsPut].pos = ts->pos;
		b->timestamps[b->tsPut].len = ts->len;
		b->timestamps[b->tsPut].filePos = ts->filePos;
		b->timestamps[b->tsPut].index = ts->index;
		b->timestamps[b->tsPut].firstIndex = ts->firstIndex;
		b->tsCount++;
		b->tsPut = (b->tsPut + 1) % b->tsSize;
		result = 1;
	}
	pthread_mutex_unlock(&b->lock);
	return result;
}

/*
 * Sets ts to the time stamp of the bytes the IPU is decoding, found from where the DMA stopped less
 * what the IPU holds, and drops the time stamps up to it.
 */
int viBufGetTs(ViBuf *b, volatile TimeStamp *ts)
{
	unsigned bp;
	int offset, buffered, i, j, pos, found, count, first;
	unsigned char *p;

	found = 0;
	viBufStopDMA(b);
	pthread_mutex_lock(&b->lock);
	ts->pts = -1;
	ts->dts = -1;
	ts->filePos = -1;
	ts->index = 0;
	ts->firstIndex = 0;

	bp = b->dma.bp;
	offset = bp & IPU_BP_BP; /* as in viBufRestartDMA */
	buffered = IPU_BP_FIFO_BYTES(bp);
	p = b->dma.sendStop.ptr;
	if (!p) {
		if (b->dma.sendStop.qct > 1)
			p = b->data;
		else
			p = b->data + ((b->dmaStart + b->dmaCount) % b->count) * VIBUF_BLOCK;
	}
	/* The byte the IPU has reached: where the DMA stopped, less the FIFO, plus the bits taken of it */
	pos = (p - b->data - buffered + (offset >> 3) + b->size) % b->size;
	/* Back to the picture start code just taken (in unsigned arithmetic) */
	pos = (pos - (unsigned)START_CODE_SIZE + b->size) % b->size;
	count = b->tsCount;
	first = b->tsPut;
	for (i = 0; i < count && !found; i++) {
		int k = (first - count + b->tsSize + i) % b->tsSize;
		int off = pos + b->size - b->timestamps[k].pos;
		int len = b->timestamps[k].len;
		if (off % b->size < len) {
			int start, n;
			ts->pts = b->timestamps[k].pts;
			ts->dts = b->timestamps[k].dts;
			ts->filePos = b->timestamps[k].filePos;
			ts->index = b->timestamps[k].index;
			ts->firstIndex = b->timestamps[k].firstIndex;
			if ((g_movieStatus.state == MOVIE_STATE_FAST_FORWARD
			        || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE)
			    && ts->filePos < 0)
				dbgPrintTimeStampBuf(b->timestamps, b->tsSize, b->tsCount, b->tsPut);
			start = (b->tsPut - b->tsCount + b->tsSize) % b->tsSize;
			n = (k - start + 1 + b->tsSize) % b->tsSize;
			for (j = 0; j < n; j++)
				InitTimeStamp(&b->timestamps[(start + j + b->tsSize) % b->tsSize]);
			b->tsCount -= n;
			found = 1;
		}
	}
	if ((g_movieStatus.state == MOVIE_STATE_FAST_FORWARD || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE)
	    && ts->filePos < 0)
		dbgPrintTimeStampBuf(b->timestamps, b->tsSize, b->tsCount, b->tsPut);
	pthread_mutex_unlock(&b->lock);
	viBufRestartDMA(b);
	return 1;
}

int viBufMinCount(ViBuf *b)
{
	if (g_movieStatus.state >= MOVIE_STATE_FAST_FORWARD && g_movieStatus.state <= MOVIE_STATE_SLOW_REVERSE)
		return VIBUF_MIN_TRICK;
	return VIBUF_MIN_PLAY;
}
