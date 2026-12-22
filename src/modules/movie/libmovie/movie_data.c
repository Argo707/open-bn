/*
 * The setup and the teardown of the player, of a movie and of a pass, and the bookkeeping of the
 * pictures shown.
 */

#include "movie_data.h"
#include "movie_callbacks.h"
#include "lib/scepfsd.h"
#include <string.h>

/* Resets the whole state of the player. */
void CleanData(void)
{
	g_mpegInited = 0;
	g_dmaMemAllocCallback = 0;
	g_dmaMemFreeCallback = 0;
	g_play = 0;
	g_abort = 0;
	g_abortRead = 0;
	g_mainTh_startRestartMovie = 0;
	g_mainTh_startSendPicture = 0;
	g_mainTh_finishSendPicture = 0;
	g_mainTh_isAtEndOfPlay = 0;
	g_mainTh_waitAtFinalPicture = 0;
	g_mainTh_canFinishRestartMovie = 0;
	g_mainTh_finishRestartMovie = 0;
	memset(&g_mainThAttr, 0, sizeof(g_mainThAttr));
	g_readTh_exist = 0;
	g_readTh_returned = 0;
	g_readTh_canStartDecode = 0;
	g_decTh_exist = 0;
	g_decTh_start = 0;
	g_decTh_returned = 0;
	g_decTh_startSendPicture = 0;
	g_decTh_putAllPicture = 0;
	memset(&g_movieSpec, 0, sizeof(g_movieSpec));
	memset(&g_movieStatus, 0, sizeof(g_movieStatus));
	g_doSendPacket = 0;
	g_doRestart = 0;
	g_isAtHeadPicture = 0;
	g_isAtTailPicture = 0;
	g_canSetNextMode = 0;
	g_nextMode = 0;
	g_putSeqHead = 0;
	g_makePausePicture = PAUSE_PICTURE_NONE;
	memset(&g_movieRestart, 0, sizeof(g_movieRestart));
	memset(&g_moviePacketInfo, 0, sizeof(g_moviePacketInfo));
	memset(&g_firstPictureInfo, 0, sizeof(g_firstPictureInfo));
	memset(&g_dispPicInfo, 0, sizeof(g_dispPicInfo));
	memset(&g_ipicInfo, 0, sizeof(g_ipicInfo));
	memset(&g_firstDispPicInfo, 0, sizeof(g_firstDispPicInfo));
	g_firstDemuxStartPosIsSet = 0;
	g_firstDemuxStartPos = 0;
	g_firstSeqHeadIsScaned = 0;
	g_firstSeqHeadStartIsFound = 0;
	g_firstSeqHeadSize = 0;
	g_firstSeqHeadFilePos = 0;
	g_allVblankCount = 0;
	g_vblankCountBeforeDecode = 0;
	g_vblankCountAfterDecode = 0;
	g_waitRead = 0;
	pthread_mutex_init(&g_waitRead_mutex, 0);
	pthread_cond_init(&g_waitRead_cond, 0);
	pthread_mutex_init(&g_demux_mutex, 0);
	g_waitDecodeThreadStart = 0;
	pthread_mutex_init(&g_waitDecodeThreadStart_mutex, 0);
	pthread_cond_init(&g_waitDecodeThreadStart_cond, 0);
	g_waitDecode = 0;
	pthread_mutex_init(&g_voBufReadCount_mutex, 0);
	pthread_cond_init(&g_waitDecode_cond, 0);
	g_waitSendPicture = 0;
	pthread_mutex_init(&g_waitSendPicture_mutex, 0);
	pthread_cond_init(&g_waitSendPicture_cond, 0);
	g_sleepSendToIpu = 0;
}

static int openMovie(StrFile *f)
{
	if (f->type == STRFILE_GIGAPO || strFileOpenAndGetFileSize(f) < 0)
		return -1;
	return 0;
}

static int closeMovie(StrFile *f)
{
	if (f->type == STRFILE_GIGAPO || strFileClose(f) < 0)
		return -1;
	return 0;
}

int InitDataForInitializeMovie(void)
{
	g_dmaMemAllocCallback = 0;
	g_dmaMemFreeCallback = 0;
	audioDecCreate(&audioDec);
	return 0;
}

int TermDataForTerminateMovie(void)
{
	audioDecDestroy(&audioDec);
	return 0;
}

/* Opens the sound device, for the audio type of the movie's extension. */
int InitDataForStartMovie(const char *name)
{
	char ext[MOVIE_PATH_SIZE];
	int type;

	g_doSendPacket = 0;
	g_doRestart = 0;
	g_isAtHeadPicture = 0;
	g_isAtTailPicture = 0;
	restartInitRestart(&g_movieRestart);
	packetInitMoviePacketInfo(&g_moviePacketInfo);
	g_firstDemuxStartPosIsSet = 0;
	g_firstDemuxStartPos = -1;
	g_firstSeqHeadIsScaned = 0;
	g_firstSeqHeadStartIsFound = 0;
	g_firstSeqHeadSize = 0;
	g_firstSeqHeadFilePos = 0;
	GetFileExtention(ext, name);
	if (!strcasecmp(ext, ".pss") || !strcasecmp(ext, ".psm"))
		type = AUDIO_TYPE_PSS;
	else if (strcasecmp(ext, ".mpg") && strcasecmp(ext, ".mpeg") && strcasecmp(ext, ".gigapo")) {
		movieSetMovieErr(MOVIE_ERR_FILE_TYPE);
		return -1;
	} else
		type = AUDIO_TYPE_MPEG;
	audioDecInit(&audioDec, audioBuff, sizeof(audioBuff), monoBuff, sizeof(monoBuff), type);
	return 0;
}

int TermDataForFinishMovie(void)
{
	audioDecTerm(&audioDec);
	restartTermRestart(&g_movieRestart);
	packetTermMoviePacketInfo(&g_moviePacketInfo);
	return 0;
}

/* Resets the state of a pass and sets up its file, buffers and decoder. */
int InitDataForRestartMovie(void)
{
	int pfs = 0;

	g_mainTh_startRestartMovie = 1;
	g_mainTh_startSendPicture = 0;
	g_mainTh_finishSendPicture = 0;
	g_mainTh_isAtEndOfPlay = 0;
	g_mainTh_waitAtFinalPicture = 0;
	g_mainTh_canFinishRestartMovie = 0;
	g_mainTh_finishRestartMovie = 0;
	g_readTh_exist = 0;
	g_readTh_returned = 0;
	g_readTh_canStartDecode = 0;
	g_decTh_exist = 0;
	g_decTh_returned = 0;
	g_decTh_start = 0;
	g_decTh_startSendPicture = 0;
	g_decTh_putAllPicture = 0;
	g_abort = 0;
	g_abortRead = 0;
	g_canSetNextMode = 0;
	g_nextMode = 0;
	g_putSeqHead = 0;
	g_makePausePicture = PAUSE_PICTURE_NONE;
	g_waitRead = 0;
	pthread_mutex_init(&g_waitRead_mutex, 0);
	pthread_cond_init(&g_waitRead_cond, 0);
	pthread_mutex_init(&g_demux_mutex, 0);
	g_waitDecodeThreadStart = 0;
	pthread_mutex_init(&g_waitDecodeThreadStart_mutex, 0);
	pthread_cond_init(&g_waitDecodeThreadStart_cond, 0);
	g_waitDecode = 0;
	pthread_mutex_init(&g_voBufReadCount_mutex, 0);
	pthread_cond_init(&g_waitDecode_cond, 0);
	g_waitSendPicture = 0;
	pthread_mutex_init(&g_waitSendPicture_mutex, 0);
	pthread_cond_init(&g_waitSendPicture_cond, 0);
	g_sleepSendToIpu = 0;
	g_mainThAttr.elapsedVblanks = 0;
	g_mainThAttr.lastReadIndex = -1;
	g_mainThAttr.framesDisplayed = 0;
	g_mainThAttr.advanceRead = 0;
	g_mainThAttr.lastDisplayVblank = 0;
	g_allVblankCount = 0;
	g_vblankCountBeforeDecode = 0;
	g_vblankCountAfterDecode = 0;
	if (strFileInitStrFile(&g_srcfile, g_movieSpec.name, STRFILE_READ) < 0) {
		movieSetMovieErr(MOVIE_ERR_START);
		return -1;
	}
	if (!strncmp(g_movieSpec.name, "pfs", 3))
		pfs = 1;
	if (pfs && !g_movieSpec.mounted) {
		if (scepfsMount(g_movieSpec.device, g_movieSpec.mount, 0, 0, 0) < 0) {
			movieSetMovieErr(MOVIE_ERR_MOUNT);
			return -1;
		}
	}
	if (!g_doRestart)
		InitMovieStatus(&g_movieStatus, &g_srcfile, &g_movieSpec);
	readBufCreate(&g_readBuf);
	scanBufCreate(&g_scanBuf, scanTimeStamp, SCAN_TIMESTAMPS);
	g_mpegInited = 0;
	if (sceMpegInit() != 1) {
		movieSetMovieErr(MOVIE_ERR_MPEG);
		return -1;
	}
	g_mpegInited = 1;
	if (videoDecCreate(&videoDec, mpegWork, MPEG_WORK_SIZE, viBufData, viBufTag, VIBUF_BLOCKS, timeStamp,
	        VIBUF_TIMESTAMPS)
	    < 0) {
		movieSetMovieErr(MOVIE_ERR_START);
		return -1;
	}
	voBufCreate(&voBuf, voBufData, VO_BUF_SIZE);
	audioDecReset(&audioDec);
	videoDecSetStream(&videoDec, sceMpegStrM2V, 0, videoCallback, &g_readBuf);
	if (g_movieStatus.audio)
		videoDecSetStream(&videoDec, sceMpegStrPCM, 0, pcmCallback, &g_readBuf);
	if (openMovie(&g_srcfile) < 0) {
		movieSetMovieErr(MOVIE_ERR_START);
		return -1;
	}
	demuxInit(&g_demux, g_srcfile.remaining);
	g_stepBackStatus = STEPBACK_OFF;
	return 0;
}

int TermDataForFinishRestartMovie(void)
{
	demuxTerm(&g_demux);
	if (closeMovie(&g_srcfile) < 0) {
		movieSetMovieErr(MOVIE_ERR_FINISH);
		return -1;
	}
	voBufDelete(&voBuf);
	videoDecDelete(&videoDec);
	scanBufDelete(&g_scanBuf);
	readBufDelete(&g_readBuf);
	if (!strncmp(g_movieSpec.name, "pfs", 3) && !g_movieSpec.mounted) {
		if (scepfsUmount(g_movieSpec.device) < 0) {
			movieSetMovieErr(MOVIE_ERR_UMOUNT);
			return -1;
		}
	}
	pthread_mutex_destroy(&g_waitRead_mutex);
	pthread_cond_destroy(&g_waitRead_cond);
	pthread_mutex_destroy(&g_demux_mutex);
	pthread_mutex_destroy(&g_waitDecodeThreadStart_mutex);
	pthread_cond_destroy(&g_waitDecodeThreadStart_cond);
	pthread_mutex_destroy(&g_voBufReadCount_mutex);
	pthread_cond_destroy(&g_waitDecode_cond);
	pthread_mutex_destroy(&g_waitSendPicture_mutex);
	pthread_cond_destroy(&g_waitSendPicture_cond);
	return 0;
}

void InitMovieStatus(MovieStatus *status, StrFile *f, MovieSpec *spec)
{
	status->error = 0;
	status->state = MOVIE_STATE_PLAY;
	status->audio = 1;
	status->duration = movieGetMovieAlltime(g_movieSpec.name);
	status->time = 0;
}

/* Advances the playback time to that of the picture shown; backwards in the reverse modes. */
void SetLapsedTime(MovieStatus *status, long long time)
{
	if (!g_mainTh_startSendPicture)
		return;
	{
		if (status->state == MOVIE_STATE_FAST_REVERSE || status->state == MOVIE_STATE_SLOW_REVERSE) {
			if (time < status->time)
				status->time = time;
		} else if (time > status->time)
			status->time = time;
	}
}

void CleanPictureInfo(PictureInfo *p)
{
	p->width = 0;
	p->height = 0;
	p->frame = 0;
	p->pts = -1;
	p->dts = -1;
	p->filePos = -1;
	p->index = 0;
	p->coding.flags = 0;
	p->time = -1;
}

/*
 * Copies the description of a picture. Its time is its PTS; a picture without one takes the last
 * PTS seen, or in a resumed pass the saved time of the picture the pass resumes from.
 */
void SetPictureInfo(PictureInfo *p, PictureInfo *src)
{
	static long long last = -1;

	p->width = src->width;
	p->height = src->height;
	p->frame = src->frame;
	p->pts = src->pts;
	p->dts = src->dts;
	p->filePos = src->filePos;
	p->index = src->index;
	p->coding.flags = src->coding.flags;
	if (p->pts >= 0)
		last = p->pts;
	else if (g_doRestart) {
		if (p->filePos == g_movieRestart.intra.filePos)
			last = g_movieRestart.intra.time;
		else if (p->filePos == g_movieRestart.display.filePos)
			last = g_movieRestart.display.time;
	}
	p->time = last;
}

/* Debug output, compiled out. */
void dbgPrintPictureInfo(PictureInfo *p)
{}
