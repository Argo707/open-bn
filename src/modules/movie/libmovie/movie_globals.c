/*
 * The state of the player shared by its threads, and its buffers (declared in movie_data.h).
 */

#include "movie_data.h"

int g_mpegInited = 0, g_play = 0, g_abort = 0, g_abortRead = 0;
int g_mainTh_startRestartMovie = 0, g_mainTh_startSendPicture = 0, g_mainTh_finishSendPicture = 0;
int g_mainTh_isAtEndOfPlay = 0, g_mainTh_waitAtFinalPicture = 0, g_mainTh_canFinishRestartMovie = 0,
    g_mainTh_finishRestartMovie = 0;
int g_readTh_exist = 0, g_readTh_returned = 0, g_readTh_canStartDecode = 0;
int g_decTh_exist = 0, g_decTh_start = 0, g_decTh_returned = 0, g_decTh_startSendPicture = 0, g_decTh_putAllPicture = 0;
int g_slowRate = SLOW_RATE, g_doSendPacket = 0, g_doRestart = 0, g_canSetNextMode = 0, g_nextMode = 0, g_putSeqHead = 0,
    g_makePausePicture = PAUSE_PICTURE_NONE;
int g_isAtHeadPicture = 0, g_isAtTailPicture = 0;
int g_waitRead = 0, g_waitDecodeThreadStart = 0, g_waitDecode = 0, g_waitSendPicture = 0, g_sleepSendToIpu = 0;

void *(*g_dmaMemAllocCallback)(int, unsigned *);
int (*g_dmaMemFreeCallback)(void *, int);
MovieSpec g_movieSpec;
MovieStatus g_movieStatus;
MovieRestart g_movieRestart;
MoviePacketInfo g_moviePacketInfo;
PictureInfo g_headPictureInfo, g_tailPictureInfo, g_firstPictureInfo, g_dispPicInfo, g_ipicInfo, g_firstDispPicInfo;
int g_firstDemuxStartPosIsSet, g_firstDemuxStartPos, g_firstSeqHeadIsScaned, g_firstSeqHeadStartIsFound,
    g_firstSeqHeadSize;
long long g_firstSeqHeadFilePos;
int g_allVblankCount, g_vblankCountBeforeDecode, g_vblankCountAfterDecode;
pthread_t g_decodeThread, g_readThread;
pthread_mutex_t g_waitRead_mutex;
pthread_cond_t g_waitRead_cond;
pthread_mutex_t g_demux_mutex;
pthread_mutex_t g_waitDecodeThreadStart_mutex;
pthread_cond_t g_waitDecodeThreadStart_cond;
pthread_mutex_t g_voBufReadCount_mutex;
pthread_cond_t g_waitDecode_cond;
pthread_mutex_t g_waitSendPicture_mutex;
pthread_cond_t g_waitSendPicture_cond;
MainThreadAttr g_mainThAttr;
void *voBufData[VO_BUF_SIZE], *mpegWork;
unsigned char *viBufData;
StrFile g_srcfile;
ReadBuf g_readBuf __attribute__((aligned(64)));
Demux g_demux;
ScanBuf g_scanBuf __attribute__((aligned(16)));
TimeStamp scanTimeStamp[SCAN_TIMESTAMPS];
unsigned char g_firstSeqHead[SEQ_HEADER_SIZE] __attribute__((aligned(64)));
VideoDec videoDec;
unsigned char viBufTag[VIBUF_TAG_SIZE] __attribute__((aligned(64)));
TimeStamp timeStamp[VIBUF_TIMESTAMPS];
AudioDec audioDec;
unsigned char audioBuff[AUDIO_BUF_SIZE] __attribute__((aligned(64)));
unsigned char monoBuff[MONO_BUF_SIZE] __attribute__((aligned(64)));
VoBuf voBuf;
PickBuf g_pickBuf;
int g_stepBackStatus;
long long g_prevDispPacketFilePos;
unsigned g_prevDispPictureCount;
int g_prevDispPictureType;
FileRange g_fileRange;
unsigned char g_codeSearchBuf[READ_UNIT];
