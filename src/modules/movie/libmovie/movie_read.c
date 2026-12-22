/*
 * The read thread of every mode but the slow reverse: it reads the movie file into the read ring
 * and demuxes it, unless the decode thread is demuxing.
 */

#include "movie_data.h"
#include "movie_read.h"
#include "lib/scepfsd.h"
#include <errno.h>
#include <unistd.h>
#include <sched.h>
#include <string.h>

/* The read units the read ring may hold with throttle: with up to one picture decoded, with two */
#define READ_AHEAD_UNITS 3
#define READ_AHEAD_UNITS_MORE 5

/*
 * Reads the next read unit of the file into the read ring (backwards, the unit before the last
 * one read). With throttle it reads only while the ring holds fewer units than the pictures
 * decoded ahead allow. Returns the bytes read, 0 for none, -1 past the end of the file.
 */
int ReadOneUnit(StrFile *f, int throttle)
{
	ReadBuf *b = &g_readBuf;
	unsigned char *p;
	long long pos, end;
	int left, size = f->remaining < READ_UNIT ? f->remaining : READ_UNIT;

	if (!size)
		return 0;
	if (readBufBeginPut(b, &p, size) < size || !p)
		return 0;
	if (throttle) {
		int read = 1;
		int queued = g_readBuf.count / READ_UNIT;
		int space = (g_readBuf.size - g_readBuf.count) / READ_UNIT;
		int frames = voBufCount(&voBuf);
		if (!space)
			read = 0;
		else if (frames == 0 && queued >= READ_AHEAD_UNITS)
			read = 0;
		else if (frames == 1 && queued >= READ_AHEAD_UNITS)
			read = 0;
		else if (frames == 2 && queued >= READ_AHEAD_UNITS_MORE)
			read = 0;
		if (!read)
			return 0;
	}
	if (f->reverse == 1) {
		if (f->pfs)
			pos = scepfsLseek64(f->fd, -size, SEEK_CUR);
		else
			pos = lseek(f->fd, -size, SEEK_CUR);
	} else
		pos = f->start + f->readBytes;
	end = pos + size;
	if (end > f->size)
		return -1;
	strFileWaitAndLockAccess(f);
	left = size;
	while (left > 0) {
		int chunk = left < f->unit ? left : f->unit;
		int n = chunk;
		while (n > 0) {
			int bytes = strFileRead(f, p, n);
			if (bytes <= 0) {
				movieSetMovieErr(MOVIE_ERR_READ); /* also at an unexpected end of the file */
				g_demux.state = DEMUX_ERROR; /* the end codes free the decoder */
				strFileUnlockAccess(f);
				return -1;
			}
			n -= bytes;
			p += bytes;
		}
		left -= chunk;
	}
	if (f->reverse == 1) {
		if (f->pfs)
			pos = scepfsLseek64(f->fd, -size, SEEK_CUR);
		else
			pos = lseek(f->fd, -size, SEEK_CUR);
	} else
		pos = end;
	readBufEndPut(b, size, pos, f->remaining == 0);
	strFileUnlockAccess(f);
	return size;
}

/*
 * Demuxes the data of the read ring. With throttle it demuxes only as much as the video ring needs
 * for the pictures decoded ahead, nothing when it holds enough. Returns -1 after an error.
 */
int DemuxSomeData(int throttle)
{
	int size = -1;

	if (throttle) {
		int count = viBufCount(&videoDec.vibuf);
		int frames = voBufCount(&voBuf);
		int min = viBufMinCount(&videoDec.vibuf);
		if (frames == 0) {
			if (count >= min)
				size = 0;
			else if (count >= READ_UNIT) {
				size = min - READ_UNIT;
				if (size < 0)
					size = 0;
			} else
				size = min;
		} else if (frames == 1) {
			if (count >= 2 * min)
				size = 0;
			else if (count >= min)
				size = min;
			else
				size = 2 * min;
		} else if (frames == 2) {
			if (count < 4 * min)
				size = 2 * min;
			else
				size = 0;
		}
		size = (min - count < size) ? size : min - count;
		if (!size)
			return 0;
	}
	demuxDemux(&g_demux, size);
	if (g_movieStatus.error) {
		g_abort = 1;
		return -1;
	}
	return 0;
}

void ReadThreadEntry(void *arg)
{
	StrFile *f = &g_srcfile;

	g_readTh_exist = 1;
	if (f->type != STRFILE_GIGAPO) {
		if (f->pfs)
			scepfsLseek64(f->fd, f->start, SEEK_SET);
		else
			lseek(f->fd, f->start, SEEK_SET);
	}
	do {
		int err;
		if (!f->remaining && demuxFinished(&g_demux))
			break;
		if (g_abortRead)
			break;
		if (f->remaining > 0) {
			int throttle = 0;
			if (g_decTh_start)
				throttle = 1;
			ReadOneUnit(f, throttle);
		}
		sched_yield();
		if (g_abortRead)
			break;
		err = pthread_mutex_trylock(&g_demux_mutex);
		if (!err) {
			DemuxSomeData(g_decTh_start && !g_sleepSendToIpu && !voBufIsFull(&voBuf));
			pthread_mutex_unlock(&g_demux_mutex);
		} else if (err == EBUSY) {
			pthread_mutex_lock(&g_demux_mutex);
			pthread_mutex_unlock(&g_demux_mutex);
		}
		audioDecSendToIOP(&audioDec);
		sched_yield();
		if (g_abortRead)
			break;
		if (!g_decTh_start) {
			if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD
			    || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE) {
				if (demuxStopped(&g_demux) || demuxFinished(&g_demux)
				    || viBufCount(&videoDec.vibuf) > 0)
					g_readTh_canStartDecode = 1;
			} else if ((g_readBuf.size - g_readBuf.count) / READ_UNIT == 0 || !f->remaining) {
				if (demuxStopped(&g_demux) || demuxFinished(&g_demux))
					g_readTh_canStartDecode = 1;
			}
		}
		if (!f->remaining && demuxFinished(&g_demux))
			break;
		if (g_abortRead)
			break;
		if (g_decTh_start) {
			int wait = 0;
			if (voBufGetWriteIndex(&voBuf) >= 0 || g_movieStatus.state == MOVIE_STATE_FAST_FORWARD
			    || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE) {
				wait = 1; /* until the decode thread asks for more */
			} else {
				int space = (g_readBuf.size - g_readBuf.count) / READ_UNIT;
				if (f->remaining) {
					if (!space && demuxStopped(&g_demux))
						wait = 1;
				} else if (!demuxFinished(&g_demux) && demuxStopped(&g_demux))
					wait = 1;
			}
			if (wait) {
				g_readTh_canStartDecode = 1;
				pthread_mutex_lock(&g_waitRead_mutex);
				g_waitRead = 1;
				pthread_cond_wait(&g_waitRead_cond, &g_waitRead_mutex);
				g_waitRead = 0;
				pthread_mutex_unlock(&g_waitRead_mutex);
			}
		}
	} while (!g_abortRead);
	g_readTh_returned = 1;
}
