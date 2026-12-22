/*
 * The state of the player, shared by its threads (defined in movie_globals.c), and the setup and
 * teardown of a movie and of a pass (movie_data.c).
 */

#ifndef MOVIE_DATA_H
#define MOVIE_DATA_H

#include "libmovie.h"
#include "movie_strfile.h"
#include "movie_readbuf.h"
#include "movie_demux.h"
#include "movie_audio.h"
#include "movie_packet.h"
#include "movie_vibuf.h"
#include "movie_vobuf.h"
#include "movie_videodec.h"
#include "movie_restart.h"
#include "movie_scanbuf.h"

/*
 * A movie is played in passes, one per playback state. movieStart starts the first pass in
 * MOVIE_STATE_PLAY: the main thread sets the pass up and starts a read thread and a decode thread.
 * Once per frame, movieUpdateStatus wakes the threads, starts the display when the decode thread
 * has pictures ready (g_decTh_startSendPicture) and picks the picture to show.
 *
 * A request (movieStop, moviePause, movieFastForward, ...) is taken only while g_canSetNextMode is
 * set, and in the states it applies to: it stores the requested state in g_nextMode and sets
 * g_abort, which ends the pass. When both threads have returned and the display has finished, the
 * main thread tears the pass down. For any request but MOVIE_STATE_STOP it then starts a new pass
 * in the requested state, which resumes from the picture that was on screen (g_movieRestart,
 * g_doRestart); otherwise it ends the movie once the audio has played out. movieResume is the
 * exception: it turns MOVIE_STATE_PAUSE into MOVIE_STATE_RESUME within the pass.
 *
 * A fast or slow pass that runs out of pictures without a request holds the last picture on
 * screen (g_mainTh_waitAtFinalPicture); only a pause request is taken then, and it ends the hold.
 */

/* The frames each picture is held in the slow modes, and in the step modes */
#define SLOW_RATE 5
#define STEP_RATE 30

#define MPEG_WORK_SIZE 0x17c300 /* the work area of the sceMpeg decoder */
#define SEQ_HEADER_SIZE 1024 /* the most of the first sequence header that is saved */
#define AUDIO_BUF_SIZE 0xc0000 /* the stereo audio ring */
#define MONO_BUF_SIZE 0x60000 /* the mono audio ring */

/*
 * The slow reverse (movie_stepback.c) finds the pictures before the one on screen by reading the
 * file backwards: STEPBACK_SCAN reads one read unit at a time and scans its pictures into the pick
 * buffer until it holds an I-picture followed by another I- or P-picture (STEPBACK_FOUND); then,
 * for each picture to show, STEPBACK_DECODE reads the file range from that I-picture to it, and
 * the decode thread displays only the pictures of the pick buffer's queue. The next round searches
 * before the oldest picture picked.
 */
enum {
	STEPBACK_OFF,
	STEPBACK_SCAN,
	STEPBACK_FOUND,
	STEPBACK_DECODE
};

/* g_makePausePicture: when a request ends a pass, the picture on screen is shown once more, interpolated. */
enum {
	PAUSE_PICTURE_NONE,
	PAUSE_PICTURE_MAKE,
	PAUSE_PICTURE_SHOWN
};

/* The display state of the main thread. */
typedef struct {
	int elapsedVblanks; /* since the display started */
	int lastReadIndex; /* the output slot shown last */
	int framesDisplayed; /* pictures shown */
	int advanceRead; /* release the slot shown at the end of the frame */
	int lastDisplayVblank; /* elapsedVblanks when the last picture was shown */
} MainThreadAttr;

extern int g_mpegInited; /* sceMpegInit succeeded */
extern int g_play; /* a movie is playing */
extern int g_abort; /* end the pass */
extern int g_abortRead; /* stop the read thread */

/* The progress of a pass in the main thread */
extern int g_mainTh_startRestartMovie, g_mainTh_startSendPicture, g_mainTh_finishSendPicture;
extern int g_mainTh_isAtEndOfPlay, g_mainTh_waitAtFinalPicture, g_mainTh_canFinishRestartMovie,
    g_mainTh_finishRestartMovie;
/* In the read thread */
extern int g_readTh_exist, g_readTh_returned, g_readTh_canStartDecode;
/* In the decode thread */
extern int g_decTh_exist, g_decTh_start, g_decTh_returned, g_decTh_startSendPicture, g_decTh_putAllPicture;

extern int g_slowRate; /* the frames each picture is held in the slow and step modes */
extern int g_doSendPacket; /* movieUpdateStatus returns the DMA chains */
extern int g_doRestart; /* the pass resumes from g_movieRestart */
extern int g_canSetNextMode; /* a request is taken */
extern int g_nextMode; /* the MOVIE_STATE_* requested, 0: none */
extern int g_putSeqHead; /* the saved sequence header is in front of the resumed video */
extern int g_makePausePicture; /* PAUSE_PICTURE_* */
extern int g_isAtHeadPicture, g_isAtTailPicture; /* the first (the last) picture of the movie is on screen */

/* A thread is waiting on the condition of the same name */
extern int g_waitRead, g_waitDecodeThreadStart, g_waitDecode, g_waitSendPicture;
extern int g_sleepSendToIpu; /* the decoder sleeps waiting for video data */

extern void *(*g_dmaMemAllocCallback)(int, unsigned *);
extern int (*g_dmaMemFreeCallback)(void *, int);
extern MovieSpec g_movieSpec;
extern MovieStatus g_movieStatus;
extern MovieRestart g_movieRestart;
extern MoviePacketInfo g_moviePacketInfo;
/*
 * The first and the last picture of the movie once a pass has reached them, the first picture
 * decoded, the picture on screen and its I-picture, the first picture shown in the pass
 */
extern PictureInfo g_headPictureInfo, g_tailPictureInfo, g_firstPictureInfo, g_dispPicInfo, g_ipicInfo,
    g_firstDispPicInfo;

/*
 * The offset of the first video packet from the start of the stream (taken in the read ring of the
 * first pass, which starts there): read backwards, the demuxer ends there
 */
extern int g_firstDemuxStartPosIsSet, g_firstDemuxStartPos;
/* The first sequence header, which a resumed pass puts in front of its video */
extern int g_firstSeqHeadIsScaned, g_firstSeqHeadStartIsFound, g_firstSeqHeadSize;
extern long long g_firstSeqHeadFilePos;

/* The calls of movieUpdateStatus, and their count around the last sceMpegGetPicture */
extern int g_allVblankCount, g_vblankCountBeforeDecode, g_vblankCountAfterDecode;
extern pthread_t g_decodeThread, g_readThread;
extern pthread_mutex_t g_waitRead_mutex;
extern pthread_cond_t g_waitRead_cond;
extern pthread_mutex_t g_demux_mutex;
extern pthread_mutex_t g_waitDecodeThreadStart_mutex;
extern pthread_cond_t g_waitDecodeThreadStart_cond;
extern pthread_mutex_t g_voBufReadCount_mutex;
extern pthread_cond_t g_waitDecode_cond;
extern pthread_mutex_t g_waitSendPicture_mutex;
extern pthread_cond_t g_waitSendPicture_cond;
extern MainThreadAttr g_mainThAttr;
/* In the DMA memory of movie_mem.c */
extern void *voBufData[VO_BUF_SIZE], *mpegWork;
extern unsigned char *viBufData;
extern StrFile g_srcfile;
extern ReadBuf g_readBuf __attribute__((aligned(64)));
extern Demux g_demux;
extern ScanBuf g_scanBuf __attribute__((aligned(16)));
extern TimeStamp scanTimeStamp[SCAN_TIMESTAMPS];
extern unsigned char g_firstSeqHead[SEQ_HEADER_SIZE] __attribute__((aligned(64)));
extern VideoDec videoDec;
extern unsigned char viBufTag[VIBUF_TAG_SIZE] __attribute__((aligned(64)));
extern TimeStamp timeStamp[VIBUF_TIMESTAMPS];
extern AudioDec audioDec;
extern unsigned char audioBuff[AUDIO_BUF_SIZE] __attribute__((aligned(64)));
extern unsigned char monoBuff[MONO_BUF_SIZE] __attribute__((aligned(64)));
extern VoBuf voBuf;

/* The slow reverse */
extern PickBuf g_pickBuf;
extern int g_stepBackStatus; /* STEPBACK_* */
/* The oldest picture shown: the search looks before it */
extern long long g_prevDispPacketFilePos;
extern unsigned g_prevDispPictureCount;
extern int g_prevDispPictureType;
extern FileRange g_fileRange; /* the range being read */
extern unsigned char g_codeSearchBuf[READ_UNIT]; /* a read unit made contiguous for findPack */

void CleanData(void);
int InitDataForInitializeMovie(void);
int TermDataForTerminateMovie(void);
int InitDataForStartMovie(const char *name);
int TermDataForFinishMovie(void);
int InitDataForRestartMovie(void);
int TermDataForFinishRestartMovie(void);
void InitMovieStatus(MovieStatus *status, StrFile *f, MovieSpec *spec);
void SetLapsedTime(MovieStatus *status, long long time);
void CleanPictureInfo(PictureInfo *p);
void SetPictureInfo(PictureInfo *p, PictureInfo *src);
void dbgPrintPictureInfo(PictureInfo *p);

#endif
