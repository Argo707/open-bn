/*
 * The state of the PsIIlibmpeg decoder and the functions its files share.
 */

#ifndef MPEG_DECODER_H
#define MPEG_DECODER_H

#include "mpeg.h"

/* The start codes of the video stream that mpeg.h does not define */
#define SLICE_START_CODE_MIN 0x00000101
#define SLICE_START_CODE_MAX 0x000001af
#define USER_DATA_START_CODE 0x000001b2
#define EXTENSION_START_CODE 0x000001b5

/* extension_start_code_identifier */
#define SEQUENCE_EXTENSION_ID 1
#define SEQUENCE_DISPLAY_EXTENSION_ID 2
#define QUANT_MATRIX_EXTENSION_ID 3
#define COPYRIGHT_EXTENSION_ID 4
#define SEQUENCE_SCALABLE_EXTENSION_ID 5
#define PICTURE_DISPLAY_EXTENSION_ID 7
#define PICTURE_CODING_EXTENSION_ID 8
#define PICTURE_SPATIAL_SCALABLE_EXTENSION_ID 9
#define PICTURE_TEMPORAL_SCALABLE_EXTENSION_ID 10

/* profile_and_level_indication: Main and Simple profile at Main level */
#define PROFILE_MP_ML 0x48
#define PROFILE_SP_ML 0x58
#define CHROMA_420 1 /* chroma_format */

/* macroblock_type, as IPU_VDEC returns it */
#define MACROBLOCK_INTRA 1
#define MACROBLOCK_PATTERN 2
#define MACROBLOCK_MOTION_BACKWARD 4
#define MACROBLOCK_MOTION_FORWARD 8
#define MACROBLOCK_QUANT 16

/* frame_motion_type and field_motion_type */
#define MC_FIELD 1
#define MC_FRAME 2 /* in a frame picture */
#define MC_16X8 2  /* in a field picture */
#define MC_DMV 3

/*
 * A macroblock in the IPU format: 16x16 luma bytes, then 8x8 Cb and 8x8 Cr. The pictures store their
 * macroblocks column by column.
 */
#define MB_PIXELS 16 /* the side of a macroblock */
#define MB_SHIFT 4
#define MB_HALF_PIXELS (MB_PIXELS / 2) /* the rows of one field of a frame macroblock, or of half a 16x8 one */
#define MB_CHROMA_PIXELS 8 /* the side of its chroma blocks */
#define MB_CHROMA_SHIFT 3
#define MB_BYTES 384
#define MB_CHROMA 256 /* offset of Cb in a macroblock */
#define MB_RGB32_SIZE 1024

/* MpegDecoder.refs: the frame buffers, then the field views of the same buffers (TOP_FIELD, BOTTOM_FIELD) */
#define REFS_FRAME 0
#define REF_VIEWS 3
#define REF_BUFFERS 3 /* forward, backward, auxiliary */
#define MAX_CENTER_OFFSETS 3 /* frame center offsets of a picture display extension */

#define MPEG_MAX_STREAMS 64
#define PICTURE_ALIGN 64 /* bytes, of the picture buffers and of the output image */
#define IPU_POLL_LIMIT 5000 /* polls of a busy IPU before the decoder asks for more data */

/* MpegDecoder.started */
enum {
	DECODE_IDLE,
	DECODE_STARTED, /* a picture is decoded */
	DECODE_OUTPUT   /* a picture is output */
};

/* MpegDecoder.hasPtm: the time stamp given by sceSetPtm */
enum {
	PTM_NONE,
	PTM_SET,
	PTM_PENDING /* the next picture output takes it */
};

/*
 * The work area of sceMpegCreate. The buffers allocated before _workSetDynamic stay; those allocated after
 * it are freed together by _workFree.
 */
typedef struct {
	unsigned char *base;
	unsigned int size;
	unsigned char *next;
	unsigned char *dynamic;
} WorkArea;

/* A picture buffer and the parameters of the picture decoded into it. */
typedef struct {
	unsigned char *data;
	int width, height, mbWidth, mbHeight;
	long long pts, dts, filePos;
	int pictureIndex;
	int valid; /* 1 once the picture is completely decoded */
	int pictureType, pictureStructure, progressive, progressiveFrame, topFieldFirst, repeatFirstField;
	int centerX[MAX_CENTER_OFFSETS], centerY[MAX_CENTER_OFFSETS], displayHorizontal, displayVertical;
} MpegRef;

/*
 * The buffers of one view (frame, top field or bottom field). A new I or P picture is decoded into the
 * buffer of the older reference: then forward is the older reference and backward the newer.
 */
typedef struct {
	MpegRef *forward;
	MpegRef *backward;
	MpegRef *target; /* the picture being decoded */
	MpegRef *auxiliary; /* the B pictures */
} MpegRefs;

/* A stream of sceMpegAddStrCallback: the packets whose id masked by mask equals id. */
typedef struct {
	unsigned long long id, mask;
	sceMpegStrCallback func;
	void *arg;
} MpegStream;

/* The decoder state, in the scratchpad. */
struct MpegDecoder {
	int pmv[2][2][2]; /* the motion vector predictors: [first/second vector][forward/backward][x/y] */
	int fieldSelect[2][2];
	int dmvector[2];
	int mbAddress, mbIncrement, mbType, motionType, dctType;
	int end;
	int refCount; /* the frames decoded since the last flush */
	int started; /* DECODE_* */
	struct {
		sceMpegCallback func;
		void *arg;
	} callbacks[MPEG_CB_TYPES]; /* indexed by sceMpegCbType */
	MpegStream *streams;
	int streamCount;
	IpuDmaEnv dma;
	int usePtsGap;
	long long ptsGap; /* the duration of a frame (two fields), for the pictures without a time stamp */
	int lastPts;
	long long showCount; /* the fields the last picture is shown for */
	int halfTicks;
	int limitI, limitP, limitB; /* the pictures of each type to decode in a GOP, -1 for all */
	int countI, countP, countB;
	int firstFrame;
	int rgb; /* 1: the output is converted to RGB32; 0: it stays in the IPU format */
	int dispCenterX[MAX_CENTER_OFFSETS], dispCenterY[MAX_CENTER_OFFSETS];
	int dispWidth;
	int dispHeight;
	int firstField; /* the picture_structure of the first picture of the sequence */
	void *image;
	int imageWidth;
	int imageHeight;
	int imageSize; /* in macroblocks */
	int brokenLink;
	long long ptm; /* the time stamp sceSetPtm gives to the next picture */
	int hasPtm;    /* PTM_* */
	unsigned char *buffers[REF_BUFFERS];
	WorkArea work;
	int frame;
	int fault;
	int secondField;
	int horizontalSize, verticalSize;
	int mbWidth, mbHeight;
	int bitRate, vbvSize;
	int progressive, chromaFormat, matrixCoefficients;
	int displayHorizontal, displayVertical;
	int pictureType, fullPelForward;
	int fullPelBackward;
	int rSize[2][2]; /* f_code - 1: [forward/backward][horizontal/vertical] */
	int pictureStructure;
	int topFieldFirst, framePredFrameDct, concealmentMotionVectors, repeatFirstField, progressiveFrame;
	int centerX[MAX_CENTER_OFFSETS], centerY[MAX_CENTER_OFFSETS], closedGop, brokenGop;
	int resetDc;
	int quantizerScale;
	MpegRefs refs[REF_VIEWS]; /* REFS_FRAME, TOP_FIELD, BOTTOM_FIELD */
	MpegRef pictures[REF_VIEWS][REF_BUFFERS]; /* by view, as refs */
	unsigned char *mbDest; /* the macroblock being reconstructed */
	int intra, noResidual;
	int refreshBits; /* bitBuffer must be read again from the IPU */
	void *scratch;   /* the prediction of the macroblock: luma, then chroma at 512, as halfwords */
	int outputReady;
	long long pts, dts, filePos;
	int pictureIndex;
	unsigned int bitBuffer; /* the next 32 bits of the bitstream */
	int loadIntra, loadNonIntra;
	int mpeg2;
	sceMpeg *owner;
	int tooLarge; /* the work area cannot hold three pictures of this size */
};

/* mpeg.c */
int _dispatchMpegCallback(sceMpeg *mpeg, sceMpegCbData *data);
int _dispatchMpegCbNodata(sceMpeg *mpeg);
void _workInit(WorkArea *area, unsigned char *base, unsigned int size);
void _workSetDynamic(WorkArea *area);
void _workFree(WorkArea *area);
void *_workAlloc(MpegDecoder *d, WorkArea *area, unsigned int size, unsigned int align);
int _sceMpegFlush(sceMpeg *mpeg);

/* seq.c */
void _initSeqAgain(MpegDecoder *d);
void _lastFrame(MpegDecoder *d);
void _clearOnce(MpegDecoder *d);
void _clearEach(MpegDecoder *d);
void _ErrMessage(const char *message);
void _Error1(MpegDecoder *d, const char *format, unsigned int value);
void _Error(MpegDecoder *d, const char *message);
void _sendDataToIPU(MpegDecoder *d, void *data, int size);
void _sequenceHeader(MpegDecoder *d);
void _initSeq(sceMpeg *mpeg);
void _sequenceExtension(MpegDecoder *d);
void _sequenceDisplayExtension(MpegDecoder *d);
void _sequenceScalableExtension(MpegDecoder *d);
void _unknown_extension(MpegDecoder *d);
void _pictureSpatialScalableExtension(MpegDecoder *d);
void _pictureTemporalScalableExtension(MpegDecoder *d);
int _defStopDMA(sceMpeg *mpeg, sceMpegCbData *data, void *arg);
int _defRestartDMA(sceMpeg *mpeg, sceMpegCbData *data, void *arg);

/* header.c */
void _getAllRefs(MpegDecoder *d, int x, int y);
void _getRef0(MpegDecoder *d, MpegRef *ref, int sourceField, int destField, int start, int height, int x, int y, int dx,
    int dy, int field, int average);
void _ipuSetMPEG1(int enable);
int _waitBdecOut_nodata(MpegDecoder *d);
int _waitBdecOut(MpegDecoder *d);
int _dmVector(MpegDecoder *d);
void _dualPrimeVector(MpegDecoder *d, int mv[2][2], int *dmvector, int x, int y);
int _mbAddressIncrement(MpegDecoder *d);
int _pictureData0(MpegDecoder *d);
void _motionVectors(MpegDecoder *d, int dir, int mvCount, int mvFormatFrame, int dmv, int halveVertical);
void _motionVector(MpegDecoder *d, int *pmv, int *dmvector, int dir, int dmv, int halveVertical, int fullPel);
void _sendIpuCommand(MpegDecoder *d, unsigned cmd);
void _waitIpuIdle(MpegDecoder *d);
int _ipuVdec(MpegDecoder *d, int table);
unsigned int _peepBit(MpegDecoder *d, int bits);
void _flushBuf(MpegDecoder *d, int bits);
unsigned int _nextBit(MpegDecoder *d, int bits);
void _nextStartCode(MpegDecoder *d);
void _sliceB(MpegDecoder *d);
int _nextHeader(MpegDecoder *d);
void _pictureHeader(MpegDecoder *d);
void _extensionAndUserData(MpegDecoder *d);
void _pictureCodingExtension(MpegDecoder *d);
void _extrainfo(MpegDecoder *d);
void _groupOfPicturesHeader(MpegDecoder *d);
void _quantMatrixExtension(MpegDecoder *d);
void _pictureDisplayExtension(MpegDecoder *d);
void _copyrightExtension(MpegDecoder *d);
int _decPicture(MpegDecoder *d);
void _outputFrame(MpegDecoder *d, int frame, int display);
int _updateRefImage(MpegDecoder *d, int second);
void _storeIpuImage(MpegDecoder *d, MpegRef *ref);
void _dispRefImage(MpegDecoder *d, MpegRef *ref, int frame);
void _dispRefImageField(MpegDecoder *d, MpegRef *top, MpegRef *bottom, int frame);

/* csc.c */
void _csc_storeRefImage(MpegDecoder *d, MpegRef *ref);

/* matrix.c */
extern unsigned char _defIQM[64], _defNIQM[64];

#endif
