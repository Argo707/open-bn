/*
 * The video decoder (movie_videodec.h) and the callbacks through which sceMpeg asks for data,
 * stops and restarts the DMA and takes the time stamp of each picture.
 */

#include "movie_data.h"

int videoDecCreate(VideoDec *dec, void *work, int size, unsigned char *data, void *tags, int count, TimeStamp *ts,
    int tsSize)
{
	if (sceMpegCreate(&dec->mpeg, work, size) != 1) {
		movieSetMovieErr(MOVIE_ERR_MPEG);
		return -1;
	}

	sceMpegAddCallback(&dec->mpeg, sceMpegCbError, mpegError, 0);
	sceMpegAddCallback(&dec->mpeg, sceMpegCbNodata, mpegNodata, 0);
	sceMpegAddCallback(&dec->mpeg, sceMpegCbStopDMA, mpegStopDMA, 0);
	sceMpegAddCallback(&dec->mpeg, sceMpegCbRestartDMA, mpegRestartDMA, 0);
	sceMpegAddCallback(&dec->mpeg, sceMpegCbTimeStamp, mpegTS, 0);
	sceMpegAddCallback(&dec->mpeg, sceMpegCbBackground, mpegBackground, 0);
	videoDecReset(dec);
	viBufCreate(&dec->vibuf, data, tags, count, ts, tsSize);
	return 0;
}

int videoDecSetStream(VideoDec *dec, int type, int ch, sceMpegStrCallback cb, void *arg)
{
	sceMpegAddStrCallback(&dec->mpeg, type, ch, cb, arg);
	return 0;
}

void videoDecBeginPut(VideoDec *dec, RingSpan *span)
{
	viBufBeginPut(&dec->vibuf, span);
}

void videoDecEndPut(VideoDec *dec, int size)
{
	viBufEndPut(&dec->vibuf, size);
}

void videoDecReset(VideoDec *dec)
{
	dec->filePos = -1;
	dec->index = 0;
}

int videoDecDelete(VideoDec *dec)
{
	viBufDelete(&dec->vibuf);
	if (g_mpegInited)
		sceMpegDelete(&dec->mpeg);
	g_mpegInited = 0;
	return 0;
}

int videoDecPutTs(VideoDec *dec, long long pts, long long dts, unsigned char *ptr, int len, long long filePos,
    int packetSize, int firstIndex)
{
	volatile TimeStamp ts;

	ts.pts = pts;
	ts.dts = dts;
	ts.pos = ptr - dec->vibuf.data;
	ts.len = len;
	ts.filePos = filePos;
	ts.index = 0;
	ts.packetSize = packetSize;
	ts.firstIndex = firstIndex;
	/* The global videoDec, not dec: the same object, which every caller passes */
	return viBufPutTs(&videoDec.vibuf, &ts);
}

/* Ends the video with a sequence end code and rounds it up to a whole block; returns 0 when there is no room. */
int videoDecFlush(VideoDec *dec)
{
	unsigned char end[] = { 0, 0, 1, CODE_SEQUENCE_END };
	RingSpan space;

	videoDecBeginPut(dec, &space);
	if (RING_SPAN_SIZE(&space) < START_CODE_SIZE)
		return 0;
	videoDecEndPut(&videoDec,
	    ringCopyData(&space, end, START_CODE_SIZE)); /* the global videoDec, not dec, as in videoDecPutTs */
	viBufFlush(&dec->vibuf);
	return 1;
}

int mpegError(sceMpeg *mpeg, sceMpegCbData *data, void *arg)
{
	return 1;
}

int mpegNodata(sceMpeg *mpeg, sceMpegCbData *data, void *arg)
{
	return viBufAddDMA(&videoDec.vibuf);
}

int mpegStopDMA(sceMpeg *mpeg, sceMpegCbData *data, void *arg)
{
	viBufStopDMA(&videoDec.vibuf);
	return 1;
}

int mpegRestartDMA(sceMpeg *mpeg, sceMpegCbData *data, void *arg)
{
	viBufRestartDMA(&videoDec.vibuf);
	return 1;
}

/*
 * Gives the decoder the time stamp of the picture it starts: from the video ring, or the next index
 * in the same packet. In the slow reverse it also decodes the B-pictures only for the picture
 * queued next.
 */
int mpegTS(sceMpeg *mpeg, sceMpegCbData *data, void *arg)
{
	volatile TimeStamp ts;
	PickPicture pic;

	viBufGetTs(&videoDec.vibuf, &ts);
	if (ts.filePos >= 0)
		viBufSetVideoTimeStamp(&videoDec.vibuf, &ts);
	data->payload.ts.pts = ts.pts;
	data->payload.ts.dts = ts.dts;
	if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE) {
		data->payload.ts.filePos = ts.filePos;
		data->payload.ts.index = ts.index;
	} else if (ts.filePos >= 0) {
		data->payload.ts.filePos = ts.filePos;
		data->payload.ts.index = ts.firstIndex;
	} else {
		data->payload.ts.filePos = videoDec.filePos;
		data->payload.ts.index = videoDec.index + 1;
	}
	videoDec.filePos = data->payload.ts.filePos;
	videoDec.index = data->payload.ts.index;
	if (g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE && !g_pickBuf.done) {
		pickBufGetDecodePicture(&g_pickBuf, &pic);
		if (pic.filePos == data->payload.ts.filePos && pic.index == data->payload.ts.index) {
			sceMpegSetDecodeMode(&videoDec.mpeg, -1, -1, -1);
			g_pickBuf.decoded++;
			pickBufIncreaseDecodePos(&g_pickBuf);
		} else
			sceMpegSetDecodeMode(&videoDec.mpeg, -1, -1, 0); /* no B-pictures */
	}
	return 1;
}

/* Work done while the IPU converts a picture to RGB: the conversion of mono audio. */
int mpegBackground(sceMpeg *mpeg, sceMpegCbData *data, void *arg)
{
	if (audioDec.type == AUDIO_TYPE_PSS && audioDec.header.channels == PSS_AUDIO_MONO)
		audioDecConvertMonoToStereo(&audioDec);
	return 1;
}
