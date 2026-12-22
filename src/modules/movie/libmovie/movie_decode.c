/*
 * The decode thread: it demuxes when the read thread cannot, decodes the pictures into the video
 * output ring, and holds the first ones until the main thread starts the display.
 */

#include "movie_data.h"
#include "movie_read.h"
#include "movie_decode.h"
#include "movie_debug.h"
#include "movie_mem.h"
#include <errno.h>
#include <sched.h>
#include <unistd.h>

#define DECODE_WAIT_US 3000 /* the sleep of the decode thread while it waits for data */

void DecodeThreadEntry(void *arg)
{
	sceMpeg *mpeg;
	int ready = 0;

	g_decTh_exist = 1;
	mpeg = &videoDec.mpeg;
	if (g_movieStatus.state == MOVIE_STATE_PAUSE)
		g_canSetNextMode = 1;
	while (!g_readTh_canStartDecode && !g_abort) {
		pthread_mutex_lock(&g_waitDecodeThreadStart_mutex);
		g_waitDecodeThreadStart = 1;
		pthread_cond_wait(&g_waitDecodeThreadStart_cond, &g_waitDecodeThreadStart_mutex);
		g_waitDecodeThreadStart = 0;
		pthread_mutex_unlock(&g_waitDecodeThreadStart_mutex);
	}
	g_decTh_start = 1;
	do {
		if (g_abort)
			break;
		{
			int index, result, space;
			PictureInfo *pic = (PictureInfo *)mpeg; /* the head of sceMpeg describes the picture */
			void *image;
			if (sceMpegIsEnd(mpeg))
				break;
			if (g_abort)
				break;
			/* Demux until the video ring holds enough, then wait for room in the output ring */
			do {
				int err;
				if (viBufCount(&videoDec.vibuf) >= viBufMinCount(&videoDec.vibuf)
				    || demuxStopped(&g_demux) || demuxFinished(&g_demux)) {
					if (g_abort)
						break;
					space = 0;
					do {
						pthread_mutex_lock(&g_voBufReadCount_mutex);
						if (voBuf.writeCount - voBuf.readCount < voBuf.size)
							space = 1;
						else {
							pthread_cond_signal(&g_waitRead_cond);
							g_waitDecode = 1;
							pthread_cond_wait(&g_waitDecode_cond, &g_voBufReadCount_mutex);
							g_waitDecode = 0;
						}
						pthread_mutex_unlock(&g_voBufReadCount_mutex);
					} while (!space && !g_abort);
					break;
				}
				if (g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE) {
					err = pthread_mutex_trylock(&g_demux_mutex);
					if (!err) {
						pthread_mutex_unlock(&g_demux_mutex);
						usleep(DECODE_WAIT_US);
					} else if (err == EBUSY) {
						pthread_mutex_lock(&g_demux_mutex);
						pthread_mutex_unlock(&g_demux_mutex);
					} else if (err == EINVAL)
						g_abort = 1;
				} else if (g_readBuf.count < READ_UNIT && g_srcfile.remaining > 0) {
					pthread_cond_signal(&g_waitRead_cond);
					usleep(DECODE_WAIT_US);
				} else {
					err = pthread_mutex_trylock(&g_demux_mutex);
					if (!err) {
						int throttle = 0;
						if (!voBufIsFull(&voBuf) && !g_sleepSendToIpu)
							throttle = 1;
						result = DemuxSomeData(throttle);
						pthread_mutex_unlock(&g_demux_mutex);
						if (result < 0) {
							g_abort = 1;
							break;
						}
					} else if (err == EBUSY) {
						pthread_mutex_lock(&g_demux_mutex);
						pthread_mutex_unlock(&g_demux_mutex);
					} else if (err == EINVAL)
						g_abort = 1;
				}
			} while (!g_abort);
			if (g_abort)
				break;
			index = voBufGetWriteIndex(&voBuf);
			image = voBuf.data[index];
			g_vblankCountBeforeDecode = g_allVblankCount;
			result = sceMpegGetPicture(mpeg, image, VO_MAX_MACROBLOCKS);
			g_vblankCountAfterDecode = g_allVblankCount;
			if (g_abort)
				break;
			if (result < 0) {
				if (sceMpegIsTooLarge(mpeg))
					movieSetMovieErr(MOVIE_ERR_SIZE);
				g_abort = 1;
				break;
			}
			voBufSetPictureInfo(&voBuf, pic);
			if (!g_doRestart && mpeg->frameCount == 0) {
				memMakeDmaTag(mpeg->width > VO_MAX_WIDTH ? VO_MAX_WIDTH : mpeg->width,
				    mpeg->height > VO_MAX_HEIGHT ? VO_MAX_HEIGHT : mpeg->height);
				SetPictureInfo(&g_firstPictureInfo, pic);
				dbgPrintPictureInfo(&g_firstPictureInfo);
			}
			/*
			 * A resumed pass shows no picture before the one that was on screen (after it, in the
			 * fast reverse; the slow reverse decodes only the pictures it picked). When that was an
			 * I- or P-picture, the other passes start at an I- or P-picture.
			 */
			if (!ready) {
				if (g_doRestart) {
					PictureInfo *prev = &g_movieRestart.display;
					if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD) {
						if ((prev->filePos == pic->filePos && prev->index <= pic->index)
						    || prev->filePos < pic->filePos)
							ready = 1;
					} else if (g_movieStatus.state == MOVIE_STATE_FAST_REVERSE) {
						if ((prev->filePos == pic->filePos && prev->index >= pic->index)
						    || prev->filePos > pic->filePos)
							ready = 1;
					} else if (g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE)
						ready = 1;
					else {
						int prevType = prev->coding.bits.pictureType;
						int type = pic->coding.bits.pictureType;
						if ((prev->filePos == pic->filePos && prev->index <= pic->index)
						    || prev->filePos < pic->filePos) {
							if (prevType == I_TYPE || prevType == P_TYPE) {
								if (type == I_TYPE || type == P_TYPE)
									ready = 1;
							} else
								ready = 1;
						}
					}
				} else
					ready = 1;
			}
			if (ready) {
				int display = 0;
				if (g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE) {
					PickPicture target;
					pickBufGetDispPicture(&g_pickBuf, &target);
					if (target.filePos == pic->filePos && target.index == pic->index) {
						display = 1;
						pickBufIncreaseDispPos(&g_pickBuf);
					}
				} else
					display = 1;
				if (display)
					voBuf.writeCount++;
			}
			/*
			 * Once the first pictures are ready (in play, a full output ring), wait for the main thread,
			 * which wakes this one at its next frame but not in pause; then the display may start
			 */
			if (ready && !g_decTh_startSendPicture) {
				int start = 0;
				if (g_movieStatus.state == MOVIE_STATE_PLAY
				    || g_movieStatus.state == MOVIE_STATE_RESUME) {
					if (voBufIsFull(&voBuf))
						start = 1;
				} else if (g_movieStatus.state == MOVIE_STATE_PAUSE)
					start = 1;
				else if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD
				    || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE
				    || g_movieStatus.state == MOVIE_STATE_SLOW_FORWARD
				    || g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE)
					start = 1;
				if (start) {
					pthread_mutex_lock(&g_waitSendPicture_mutex);
					g_waitSendPicture = 1;
					pthread_cond_wait(&g_waitSendPicture_cond, &g_waitSendPicture_mutex);
					g_waitSendPicture = 0;
					pthread_mutex_unlock(&g_waitSendPicture_mutex);
					if (g_nextMode)
						g_abort = 1;
					else
						g_decTh_startSendPicture = 1;
				}
			}
			if (g_abort)
				break;
			if (!g_canSetNextMode && g_mainThAttr.framesDisplayed > 0)
				g_canSetNextMode = 1;
			audioDecSendToIOP(&audioDec);
			pthread_cond_signal(&g_waitRead_cond);
			sched_yield();
		}
	} while (!g_abort);
	g_decTh_putAllPicture = 1;
	g_abortRead = 1;
	pthread_cond_signal(&g_waitRead_cond);
	g_decTh_returned = 1;
}
