/*
 * The interface of the player (libmovie.h) and its main thread: the playback requests, the start
 * and the end of each pass, and the choice of the picture to display at each frame.
 */

#include <sys/ioctl.h>
#include <linux/ps2/gs.h>
#include <linux/ps2/dev.h>
#include "ps2gs.h"
#include "movie_data.h"
#include "movie_read.h"
#include "movie_decode.h"
#include "movie_stepback.h"
#include "movie_mem.h"
#include "movie_gui.h"
#include <sched.h>
#include <unistd.h>

#define VBLANKS_PER_FRAME 2
#define CSR_FIELD_SHIFT 13 /* GS CSR.FIELD: the field being displayed */
/*
 * How far the pictures shown may lag behind the frames elapsed before the B-pictures are skipped,
 * and how far before they are decoded again
 */
#define LATE_SKIP_B 4
#define LATE_DECODE_B 2

static int startRestartMovie(void);
static int updatePlayback(int vblanks);
static unsigned getPictureTag(int vblanks);

void movieSetDmaMemAllocCallback(void *(*callback)(int, unsigned *))
{
	g_dmaMemAllocCallback = callback;
}

void movieSetDmaMemFreeCallback(int (*callback)(void *, int))
{
	g_dmaMemFreeCallback = callback;
}

/* Allocates the DMA memory of the player and of its GUI. */
int movieDmaMemAlloc(void)
{
	if (memDmaMemAllocate() < 0)
		return -1;
	if (movieguiDmaMemAllocate() < 0)
		return -1;
	return 0;
}

int movieDmaMemFree(void)
{
	if (memDmaMemFree() < 0)
		return -1;
	if (movieguiDmaMemFree() < 0)
		return -1;
	return 0;
}

int movieInitializeMovie(void)
{
	CleanData();
	InitDataForInitializeMovie();
	return 0;
}

int movieTerminateMovie(void)
{
	TermDataForTerminateMovie();
	return 0;
}

/* Starts the first pass of the movie spec names. */
int movieStart(MovieSpec *spec)
{
	g_play = 1;
	g_movieSpec = *spec;
	if (InitDataForStartMovie(spec->name) < 0 || startRestartMovie() < 0) {
		TermDataForFinishMovie();
		g_play = 0;
		return -1;
	}
	return 0;
}

static int finishMovie(void)
{
	TermDataForFinishMovie();
	g_play = 0;
	return 0;
}

typedef void *(*ThreadEntry)(void *);
/* Sets a pass up and starts its read and decode threads. */
static int startRestartMovie(void)
{
	g_mainTh_startRestartMovie = 1;
	if (InitDataForRestartMovie() < 0) {
		TermDataForFinishRestartMovie();
		return -1;
	}
	if (g_doRestart)
		restartAdjustData(&g_movieRestart, &g_movieStatus, &g_srcfile, &g_demux, &audioDec);
	if (g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE) {
		pthread_create(&g_readThread, NULL, (ThreadEntry)ReadThreadEntryWhenStepBack, NULL);
		pthread_create(&g_decodeThread, NULL, (ThreadEntry)DecodeThreadEntry, NULL);
	} else {
		pthread_create(&g_readThread, NULL, (ThreadEntry)ReadThreadEntry, NULL);
		pthread_create(&g_decodeThread, NULL, (ThreadEntry)DecodeThreadEntry, NULL);
	}
	return 0;
}

/* Tears a pass down once its threads have returned, and saves where the next pass resumes. */
static int finishRestartMovie(void)
{
	pthread_join(g_decodeThread, NULL);
	pthread_join(g_readThread, NULL);
	g_readTh_exist = 0;
	g_decTh_exist = 0;
	if ((g_movieStatus.state == MOVIE_STATE_FAST_FORWARD || g_movieStatus.state == MOVIE_STATE_SLOW_FORWARD)
	    && g_isAtTailPicture == 1)
		g_tailPictureInfo = g_dispPicInfo;
	if ((g_movieStatus.state == MOVIE_STATE_FAST_REVERSE || g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE)
	    && g_isAtHeadPicture == 1)
		g_headPictureInfo = g_dispPicInfo;
	g_doRestart = 0;
	if (g_nextMode && g_nextMode != MOVIE_STATE_STOP) {
		g_doRestart = 1;
		restartSetRestart(&g_movieRestart, g_nextMode);
	}
	TermDataForFinishRestartMovie();
	g_mainTh_finishRestartMovie = 1;
	return 0;
}

/* The playback requests: each returns 1 when it is taken (see movie_data.h). */
int movieStop(void)
{
	if (g_canSetNextMode) {
		if (g_movieStatus.state == MOVIE_STATE_PLAY || g_movieStatus.state == MOVIE_STATE_PAUSE
		    || g_movieStatus.state == MOVIE_STATE_RESUME || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE
		    || g_movieStatus.state == MOVIE_STATE_FAST_FORWARD) {
			g_nextMode = MOVIE_STATE_STOP;
			g_canSetNextMode = 0;
			if (g_movieStatus.audio)
				audioDecStop(&audioDec);
			g_abort = 1;
			return 1;
		}
	}
	return 0;
}

int moviePause(void)
{
	if (g_canSetNextMode || g_mainTh_waitAtFinalPicture) {
		if (g_movieStatus.state == MOVIE_STATE_PLAY || g_movieStatus.state == MOVIE_STATE_RESUME
		    || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE
		    || g_movieStatus.state == MOVIE_STATE_FAST_FORWARD
		    || g_movieStatus.state == MOVIE_STATE_SLOW_FORWARD
		    || g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE) {
			g_nextMode = MOVIE_STATE_PAUSE;
			g_canSetNextMode = 0;
			if (g_movieStatus.audio)
				audioDecStop(&audioDec);
			g_abort = 1;
			return 1;
		}
	}
	return 0;
}

int movieResume(void)
{
	if (g_canSetNextMode) {
		if (g_movieStatus.state == MOVIE_STATE_PAUSE) {
			g_movieStatus.state = MOVIE_STATE_RESUME;
			g_canSetNextMode = 0;
			g_nextMode = 0;
			return 1;
		}
	}
	return 0;
}

int movieFastForward(void)
{
	if (g_canSetNextMode) {
		if (g_isAtTailPicture)
			return 0;
		if (g_movieStatus.state == MOVIE_STATE_PLAY || g_movieStatus.state == MOVIE_STATE_PAUSE
		    || g_movieStatus.state == MOVIE_STATE_RESUME || g_movieStatus.state == MOVIE_STATE_SLOW_FORWARD) {
			g_nextMode = MOVIE_STATE_FAST_FORWARD;
			g_canSetNextMode = 0;
			if (g_movieStatus.audio)
				audioDecStop(&audioDec);
			g_abort = 1;
			return 1;
		}
	}
	return 0;
}

int movieFastReverse(void)
{
	if (g_canSetNextMode) {
		if (g_isAtHeadPicture)
			return 0;
		if (g_movieStatus.state == MOVIE_STATE_PLAY || g_movieStatus.state == MOVIE_STATE_PAUSE
		    || g_movieStatus.state == MOVIE_STATE_RESUME || g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE) {
			g_nextMode = MOVIE_STATE_FAST_REVERSE;
			g_canSetNextMode = 0;
			if (g_movieStatus.audio)
				audioDecStop(&audioDec);
			g_abort = 1;
			return 1;
		}
	}
	return 0;
}

int movieSlowForward(void)
{
	if (g_canSetNextMode) {
		if (g_isAtTailPicture)
			return 0;
		if (g_movieStatus.state == MOVIE_STATE_PLAY || g_movieStatus.state == MOVIE_STATE_PAUSE
		    || g_movieStatus.state == MOVIE_STATE_RESUME || g_movieStatus.state == MOVIE_STATE_FAST_FORWARD) {
			g_nextMode = MOVIE_STATE_SLOW_FORWARD;
			g_canSetNextMode = 0;
			g_slowRate = SLOW_RATE;
			if (g_movieStatus.audio)
				audioDecStop(&audioDec);
			g_abort = 1;
			return 1;
		}
	}
	return 0;
}

int movieSlowReverse(void)
{
	if (g_canSetNextMode) {
		if (g_isAtHeadPicture)
			return 0;
		if (g_movieStatus.state == MOVIE_STATE_PLAY || g_movieStatus.state == MOVIE_STATE_PAUSE
		    || g_movieStatus.state == MOVIE_STATE_RESUME || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE) {
			g_nextMode = MOVIE_STATE_SLOW_REVERSE;
			g_canSetNextMode = 0;
			g_slowRate = SLOW_RATE;
			if (g_movieStatus.audio)
				audioDecStop(&audioDec);
			g_abort = 1;
			return 1;
		}
	}
	return 0;
}

int movieStepForward(void)
{
	if (!movieSlowForward())
		return 0;
	g_slowRate = STEP_RATE;
	return 1;
}

int movieStepReverse(void)
{
	if (!movieSlowReverse())
		return 0;
	g_slowRate = STEP_RATE;
	return 1;
}

/*
 * Advances the player by the vblanks elapsed since the last call; returns the physical address of
 * the DMA chain to display, 0 for none.
 */
unsigned movieUpdateStatus(int vblanks)
{
	movieEndFrame();
	updatePlayback(vblanks);
	return getPictureTag(vblanks);
}

static void signalThreads(void)
{
	if (g_waitDecodeThreadStart && g_readTh_canStartDecode)
		pthread_cond_signal(&g_waitDecodeThreadStart_cond);
	if (g_readTh_returned && !g_readTh_canStartDecode)
		g_readTh_canStartDecode = 1;
	if (g_waitDecode && voBuf.writeCount - voBuf.readCount < voBuf.size)
		pthread_cond_signal(&g_waitDecode_cond);
	if (g_waitSendPicture && g_movieStatus.state != MOVIE_STATE_PAUSE)
		pthread_cond_signal(&g_waitSendPicture_cond);
}

/* Wakes the threads, starts and ends the display of a pass, and starts the next pass. */
static int updatePlayback(int vblanks)
{
	int started = 0;

	if (g_mainTh_startRestartMovie && !g_mainTh_isAtEndOfPlay) {
		if (!g_abort) {
			if (g_waitDecodeThreadStart && g_readTh_canStartDecode)
				pthread_cond_signal(&g_waitDecodeThreadStart_cond);
			if (g_waitSendPicture && g_movieStatus.state != MOVIE_STATE_PAUSE)
				pthread_cond_signal(&g_waitSendPicture_cond);
			if (g_decTh_startSendPicture && !g_mainTh_startSendPicture) {
				if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD
				    || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE
				    || g_movieStatus.state == MOVIE_STATE_SLOW_FORWARD
				    || g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE)
					g_mainTh_startSendPicture = 1;
				else {
					ps2_gs_gparam *gp = ps2_gs_get_gparam();
					struct ps2_gssreg reg;
					int field;
					reg.reg = PS2_GSSREG_CSR;
					ioctl(gp->fd_gs, PS2IOC_GGSSREG, &reg);
					field = (int)(reg.val >> CSR_FIELD_SHIFT) & 1;
					/* Start on the field the picture starts with */
					if (field
					    == ((int)((unsigned long long)voBuf.picture[voBufGetReadIndex(&voBuf)]
					                  .coding.flags
					            >> MPEG_FLAG_TOP_FIELD_FIRST_SHIFT)
					        & 1))
						g_mainTh_startSendPicture = 1;
				}
				if (g_mainTh_startSendPicture) {
					started = 1;
					if (g_movieStatus.audio)
						audioDecStart(&audioDec);
					g_doSendPacket = 1;
				}
			}
			if (g_decTh_putAllPicture && !g_mainTh_isAtEndOfPlay) {
				g_canSetNextMode = 0;
				if (g_mainTh_startSendPicture && !g_mainTh_finishSendPicture && voBufIsEmpty(&voBuf)) {
					if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD
					    || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE)
						g_mainTh_finishSendPicture = 1;
					else {
						int now = started ? 0 : g_mainThAttr.elapsedVblanks + vblanks;
						int duration;
						if (g_movieStatus.state == MOVIE_STATE_SLOW_FORWARD
						    || g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE)
							duration = g_mainThAttr.framesDisplayed * g_slowRate;
						else
							duration = g_mainThAttr.framesDisplayed * VBLANKS_PER_FRAME;
						if (now > duration - 1)
							g_mainTh_finishSendPicture = 1;
					}
				}
				if (!g_mainTh_startSendPicture || g_mainTh_finishSendPicture)
					g_mainTh_isAtEndOfPlay = 1;
			}
			if (g_mainTh_startSendPicture && !g_mainTh_finishSendPicture) {
				if (started)
					g_mainThAttr.elapsedVblanks = 0;
				else
					g_mainThAttr.elapsedVblanks += vblanks;
			}
			signalThreads();
		} else {
			g_canSetNextMode = 0;
			if (g_decTh_putAllPicture) {
				if (g_mainTh_startSendPicture && !g_mainTh_finishSendPicture) {
					if (g_nextMode) {
						if (!g_makePausePicture)
							g_makePausePicture = PAUSE_PICTURE_MAKE;
						else if (g_makePausePicture == PAUSE_PICTURE_SHOWN)
							g_mainTh_finishSendPicture = 1;
					} else
						g_mainTh_finishSendPicture = 1;
				}
				if (!g_mainTh_startSendPicture || g_mainTh_finishSendPicture)
					g_mainTh_isAtEndOfPlay = 1;
			}
		}
	}
	if (g_abortRead && !g_readTh_returned)
		pthread_cond_signal(&g_waitRead_cond);
	if (g_abort && !g_decTh_returned) {
		pthread_cond_signal(&g_waitDecodeThreadStart_cond);
		pthread_cond_signal(&g_waitDecode_cond);
		pthread_cond_signal(&g_waitSendPicture_cond);
	}
	{
		int ended = g_mainTh_isAtEndOfPlay;
		if (g_readTh_returned && g_decTh_returned && ended && !g_mainTh_canFinishRestartMovie) {
			if (!g_nextMode) {
				if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD
				    || g_movieStatus.state == MOVIE_STATE_SLOW_FORWARD) {
					g_isAtTailPicture = 1;
					g_mainTh_waitAtFinalPicture = 1;
				} else if (g_movieStatus.state == MOVIE_STATE_FAST_REVERSE
				    || g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE) {
					g_isAtHeadPicture = 1;
					g_mainTh_waitAtFinalPicture = 1;
				}
			}
			if (!g_mainTh_waitAtFinalPicture)
				g_mainTh_canFinishRestartMovie = 1;
			else if (g_nextMode == MOVIE_STATE_PAUSE) {
				g_mainTh_waitAtFinalPicture = 0;
				g_mainTh_canFinishRestartMovie = 1;
			}
		}
	}
	if (g_mainTh_canFinishRestartMovie && !g_mainTh_finishRestartMovie)
		finishRestartMovie();
	if (g_mainTh_finishRestartMovie && g_play) {
		if (g_nextMode && g_nextMode != MOVIE_STATE_STOP) {
			if (startRestartMovie() < 0) {
				finishMovie();
				return -1;
			}
		} else if (g_movieStatus.audio) {
			if (audioDecFinishedPlayAudio(&audioDec))
				finishMovie();
		} else
			finishMovie();
	}
	audioDecCutDownVolume(&audioDec);
	audioDecSendToIOP(&audioDec);
	g_allVblankCount++;
	return 0;
}

static MovieChain *selectPicture(int vblanks);
/* Returns the physical address of the DMA chain to display, 0 before the display starts. */
static unsigned getPictureTag(int vblanks)
{
	unsigned result = 0;

	if (g_doSendPacket) {
		MovieChain *c = selectPicture(vblanks);
		if (!c && g_mainTh_startSendPicture && !g_mainTh_finishSendPicture)
			c = &g_chain[REDRAW_PLAIN][CHAIN_REDRAW];
		if (c)
			result = memGetPhysAddrForDmaTag(c->start);
	}
	return result;
}

static void interpolateField(int index);
/*
 * Returns the chain that shows the next picture of the output ring when it is due, otherwise
 * the one that draws again the picture already uploaded. In normal play a picture is due when
 * fewer pictures have been shown than frames have elapsed and the displayed field is the
 * picture's first field; in the slow modes every g_slowRate frames; in the fast modes at once.
 */
static MovieChain *selectPicture(int vblanks)
{
	static int skipping = 0;
	int send = 0, advance = 0, index = -1, interpolate = 0;
	MovieChain *chain = NULL;
	MainThreadAttr *attr = &g_mainThAttr;
	ps2_gs_gparam *gp = ps2_gs_get_gparam();
	int read;

	if (!g_doSendPacket)
		return NULL;
	if (!g_mainTh_startSendPicture || g_mainTh_finishSendPicture)
		return &g_chain[REDRAW_FILTERED][CHAIN_REDRAW];
	read = voBufGetReadIndex(&voBuf);
	if (g_makePausePicture == PAUSE_PICTURE_MAKE) {
		g_makePausePicture = PAUSE_PICTURE_SHOWN;
		interpolate = 1;
	} else {
		if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE
		    || g_abort == 1) {
			if (read >= 0) {
				index = read;
				interpolate = 1;
			}
		} else if (g_movieStatus.state == MOVIE_STATE_SLOW_FORWARD
		    || g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE) {
			if (attr->elapsedVblanks >= attr->framesDisplayed * g_slowRate * VBLANKS_PER_FRAME
			    && read >= 0) {
				index = read;
				interpolate = 1;
			}
		} else if (g_movieStatus.state == MOVIE_STATE_PLAY || g_movieStatus.state == MOVIE_STATE_RESUME) {
			if (!attr->framesDisplayed
			    || (attr->framesDisplayed > 0
			        && g_dispPicInfo.frame - g_firstDispPicInfo.frame
			            < attr->elapsedVblanks / VBLANKS_PER_FRAME)) {
				struct ps2_gssreg reg;
				int field;
				reg.reg = PS2_GSSREG_CSR;
				ioctl(gp->fd_gs, PS2IOC_GGSSREG, &reg);
				field = (int)(reg.val >> CSR_FIELD_SHIFT) & 1;
				/* Reads picture[-1] when the ring is empty; the result is then discarded */
				if ((field
				            == ((int)((unsigned long long)voBuf.picture[read].coding.flags
				                    >> MPEG_FLAG_TOP_FIELD_FIRST_SHIFT)
				                & 1)
				        || !attr->framesDisplayed)
				    && read >= 0)
					index = read;
			}
		} else if (read >= 0) {
			index = read;
			interpolate = 1;
		}
		if (index >= 0) {
			send = 1;
			if (index == read)
				advance = 1;
		}
		if (send) {
			if (interpolate)
				interpolateField(index);
			chain = &g_chain[index][CHAIN_UPLOAD_AND_DRAW];
			attr->lastReadIndex = index;
			if (advance) {
				attr->advanceRead = 1;
				attr->framesDisplayed++;
				attr->lastDisplayVblank = attr->elapsedVblanks;
			}
			g_dispPicInfo = voBuf.picture[index];
			g_ipicInfo = voBuf.intra[index];
			if (attr->framesDisplayed == 1)
				g_firstDispPicInfo = g_dispPicInfo;
			SetLapsedTime(&g_movieStatus, voBuf.picture[index].time);
		}
		if (g_movieStatus.state == MOVIE_STATE_PLAY || g_movieStatus.state == MOVIE_STATE_RESUME) {
			int lag =
			    attr->elapsedVblanks / VBLANKS_PER_FRAME - (g_dispPicInfo.frame - g_firstDispPicInfo.frame);
			if (!skipping) {
				if (lag >= LATE_SKIP_B) {
					sceMpegSetDecodeMode(&videoDec.mpeg, -1, -1, 0); /* no B-pictures */
					skipping = 1;
				}
			} else if (lag < LATE_DECODE_B) {
				sceMpegSetDecodeMode(&videoDec.mpeg, -1, -1, -1);
				skipping = 0;
			}
		}
	}
	if (send) {
		if (g_isAtHeadPicture
		    && (g_headPictureInfo.filePos != g_dispPicInfo.filePos
		        || g_headPictureInfo.index != g_dispPicInfo.index))
			g_isAtHeadPicture = 0;
		if (g_isAtTailPicture
		    && (g_tailPictureInfo.filePos != g_dispPicInfo.filePos
		        || g_tailPictureInfo.index != g_dispPicInfo.index))
			g_isAtTailPicture = 0;
	}
	if (!chain)
		chain = interpolate ? &g_chain[REDRAW_FILTERED][CHAIN_REDRAW] : &g_chain[REDRAW_PLAIN][CHAIN_REDRAW];
	return chain;
}

typedef struct {
	int above, below;
} __attribute__((aligned(8))) PixelPair;

typedef struct {
	int blue, green;
} __attribute__((aligned(8))) ColorChannels;

#define AVG_CHANNEL(px, shift) (((((px).above >> (shift)) & 255) + (((px).below >> (shift)) & 255)) >> 1)

/* Averages two RGBA pixels channel by channel into out.above. */
#define INTERPOLATE_PAIR(out, top, bottom) { \
 px = (PixelPair){ (top), (bottom) }; \
 avg = AVG_CHANNEL(px, 8); \
 channels = (ColorChannels){ 0, avg << 8 }; \
 avg = AVG_CHANNEL(px, 16); \
 channels.blue = avg << 16; \
 avg = AVG_CHANNEL(px, 24); \
 px.above &= 255; \
 px.below &= 255; \
 px.above = px.below + px.above; \
 px.above >>= 1; \
 px.above = channels.green | px.above; \
 px.above = channels.blue | px.above; \
 px.above |= (unsigned)avg << 24; \
 (out) = px; \
}

/*
 * Rebuilds one field of output picture index from the other, for a picture that stays on screen:
 * each line of the odd field (of the even field when the top field comes first) becomes the
 * average of the lines around it. The picture is stored in columns 16 pixels wide, so the pixel
 * above is 16 words back.
 */
static void interpolateField(int index)
{
	int i, j, k, pos = 0;
	PixelPair px, result;
	ColorChannels channels;
	int avg;
	int *data = voBuf.data[index];
	int w = voBuf.picture[index].width;
	int h = voBuf.picture[index].height;

	w = w / MACROBLOCK_SIZE * MACROBLOCK_SIZE;
	h = h / MACROBLOCK_SIZE * MACROBLOCK_SIZE;
	if (!((int)((unsigned long long)voBuf.picture[index].coding.flags >> MPEG_FLAG_TOP_FIELD_FIRST_SHIFT) & 1)) {
		for (i = 0; i < w / MACROBLOCK_SIZE; i++)
			for (j = 0; j < h; j++)
				for (k = 0; k < MACROBLOCK_SIZE; k++) {
					if (j & 1) {
						if (j == h - 1)
							data[pos] = data[pos - MACROBLOCK_SIZE];
						else {
							INTERPOLATE_PAIR(result, data[pos - MACROBLOCK_SIZE],
							    data[pos + MACROBLOCK_SIZE]);
							data[pos] = result.above;
						}
					}
					pos++;
				}
	} else {
		for (i = 0; i < w / MACROBLOCK_SIZE; i++)
			for (j = 0; j < h; j++)
				for (k = 0; k < MACROBLOCK_SIZE; k++) {
					if (!(j & 1)) {
						if (j == 0)
							data[pos] = data[pos + MACROBLOCK_SIZE];
						else {
							INTERPOLATE_PAIR(result, data[pos - MACROBLOCK_SIZE],
							    data[pos + MACROBLOCK_SIZE]);
							data[pos] = result.above;
						}
					}
					pos++;
				}
	}
}

#undef INTERPOLATE_PAIR
#undef AVG_CHANNEL

void movieEndFrame(void)
{
	if (g_mainThAttr.advanceRead) {
		voBuf.readCount++;
		pthread_cond_signal(&g_waitDecode_cond);
		g_mainThAttr.advanceRead = 0;
	} else if (g_waitDecode && voBuf.writeCount - voBuf.readCount < voBuf.size)
		pthread_cond_signal(&g_waitDecode_cond);
}

int movieIsWaitingAtFinalPicture(void)
{
	return g_mainTh_waitAtFinalPicture != 0;
}

int movieIsFinished(void)
{
	return !g_play;
}

void movieGetMovieStatus(MovieStatus *status)
{
	*status = g_movieStatus;
}

void movieSetMovieErr(int err)
{
	if (!g_movieStatus.error) {
		g_movieStatus.error = err;
		g_abort = 1;
	}
}

int movieGetMovieErr(void)
{
	return g_movieStatus.error;
}
