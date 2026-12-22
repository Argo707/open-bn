/*
 * The read thread of the slow reverse: it searches the file backwards for the pictures before the
 * one on screen and reads, for each picture to show, the range that decodes it (movie_data.h).
 */

#include "movie_data.h"
#include "movie_read.h"
#include "movie_stepback.h"
#include "lib/scepfsd.h"
#include <unistd.h>
#include <sched.h>

static int scanPrevious(void);
static int decodeTargets(void);
static int readTarget(void);

void ReadThreadEntryWhenStepBack(void *arg)
{
	StrFile *file = &g_srcfile;
	int haveRef = 0, result;

	g_readTh_exist = 1;
	g_prevDispPacketFilePos = g_movieRestart.display.filePos;
	g_prevDispPictureCount = g_movieRestart.display.index;
	g_prevDispPictureType = g_movieRestart.display.coding.bits.pictureType;
	g_pickBuf.queued = 0;
	pthread_mutex_init(&g_pickBuf.lock, 0);
	g_pickBuf.decodePos = 0;
	g_pickBuf.dispPos = 0;
	do {
		long long pos;
		if (g_abortRead)
			break;
		scanBufCreate(&g_scanBuf, scanTimeStamp, SCAN_TIMESTAMPS);
		pickBufClear(&g_pickBuf);
		readBufClear(&g_readBuf);
		file->reverse = 1;
		pos = g_prevDispPacketFilePos + READ_UNIT;
		if (pos >= file->size)
			pos = file->size;
		file->readBytes = 0;
		file->remaining = pos - file->headerSize;
		file->start = pos;
		demuxInit(&g_demux, g_srcfile.remaining);
		g_stepBackStatus = STEPBACK_SCAN;
		result = scanPrevious();
		if (result < 0 || g_stepBackStatus != STEPBACK_FOUND)
			break;
		if (pickBufOrderResersely(&g_pickBuf, &haveRef)) {
			g_stepBackStatus = STEPBACK_DECODE;
			result = decodeTargets();
		}
		demuxTerm(&g_demux);
		scanBufDelete(&g_scanBuf);
	} while (result >= 0);
	if (!g_abortRead && videoDecFlush(&videoDec))
		g_demux.state = DEMUX_FINISHED;
	pthread_mutex_destroy(&g_pickBuf.lock);
	if (!g_readTh_canStartDecode)
		g_readTh_canStartDecode = 1;
	g_readTh_returned = 1;
}

/* Reads and scans backwards until the pick buffer holds what to decode, or the stream starts. */
static int scanPrevious(void)
{
	StrFile *file = &g_srcfile;

	if (file->pfs)
		scepfsLseek64(file->fd, file->start, SEEK_SET);
	else
		lseek(file->fd, file->start, SEEK_SET);
	do {
		if (file->remaining > 0)
			ReadOneUnit(file, 0);
		DemuxSomeData(0);
	} while (g_stepBackStatus != STEPBACK_FOUND && g_demux.state != DEMUX_END && g_demux.state != DEMUX_ERROR
	    && !g_abortRead);
	return 0;
}

/* Reads, for each picture to show, the range from the first I-picture of the pick buffer to it. */
static int decodeTargets(void)
{
	PickBuf *pick = &g_pickBuf;
	StrFile *file = &g_srcfile;
	FileRange *range = &g_fileRange;

	pickBufMakeTargetIndexList(pick);
	pick->done = 0;
	pick->which = 0;
	pick->decoded = 0;
	pickBufUpdateDecodeTarget(pick);
	for (pick->which = 0; pick->which < pick->numTargets; pick->which++) {
		int size;
		long long pos;
		pickBufGetFileRangeForOneTargetPicture(pick, range, pick->targets[pick->which]);
		size = range->end - range->start;
		pos = range->start;
		readBufClear(&g_readBuf);
		file->remaining = size;
		file->readBytes = 0;
		file->reverse = 0;
		file->start = pos;
		demuxInit(&g_demux, g_srcfile.remaining);
		readTarget();
		demuxTerm(&g_demux);
	}
	return 0;
}

static int readTarget(void)
{
	StrFile *file = &g_srcfile;

	if (file->pfs)
		scepfsLseek64(file->fd, file->start, SEEK_SET);
	else
		lseek(file->fd, file->start, SEEK_SET);
	while (!g_abortRead) {
		if (!g_readTh_canStartDecode)
			g_readTh_canStartDecode = 1;
		if (file->remaining > 0)
			ReadOneUnit(file, 0);
		if (g_abortRead)
			break;
		pthread_mutex_lock(&g_demux_mutex);
		DemuxSomeData(0);
		pthread_mutex_unlock(&g_demux_mutex);
		sched_yield();
		if (g_abortRead || !g_demux.remaining)
			break;
	}
	return 0;
}
