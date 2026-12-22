/*
 * The sequence layer of the decoder: reset, error reports, the sequence header and its extensions, and the
 * allocation of the picture buffers for the sequence size.
 */

#include <stdio.h>
#include <sys/ioctl.h>
#include "decoder.h"

#define MAX_VERTICAL_SIZE 2800

/* The bits of the values in the sequence header; the sequence extension holds the bits above them. */
#define SIZE_VALUE_BITS 12
#define SIZE_VALUE_MASK ((1 << SIZE_VALUE_BITS) - 1)
#define BIT_RATE_VALUE_BITS 18
#define VBV_SIZE_VALUE_BITS 10

typedef unsigned int QuadWord __attribute__((mode(TI))); /* 128 bits */

static void loadMatrix(MpegDecoder *d, unsigned int command, QuadWord *matrix);

/* The stream is MPEG-1 until a sequence extension is read. */
void _initSeqAgain(MpegDecoder *d)
{
	d->mpeg2 = 0;
	_ipuSetMPEG1(1);
}

/* Outputs the last reference picture at the end of the stream. */
void _lastFrame(MpegDecoder *d)
{
	int frame = d->frame;

	if (d->secondField)
		_Error(d, "the second field is missing");
	else if (d->pictureStructure == FRAME_PICTURE)
		_dispRefImage(d, d->refs[REFS_FRAME].backward, frame - 1);
	else
		_dispRefImageField(d, d->refs[TOP_FIELD].backward, d->refs[BOTTOM_FIELD].backward, frame - 1);
	d->secondField = 0;
}

void _clearOnce(MpegDecoder *d)
{
	_ipuSetMPEG1(1);
}

/* Stops both DMA transfers and resets the IPU. */
void _clearEach(MpegDecoder *d)
{
	struct ps2_pstop stop;

	d->resetDc = 0;
	d->refreshBits = 1;
	ioctl(ps2ipu_fd, PS2IOC_SENDSTOP, &stop);
	ioctl(ps2ipu_fd, PS2IOC_RECVSTOP, &stop);
	ps2ipu_regs[IPU_CTRL] = IPU_CTRL_RST;
	sceIpuSync(IPU_SYNC_WAIT, 0);
}

void _ErrMessage(const char *message)
{
	printf("[MPEG ERROR]%s\n", message);
}

void _Error1(MpegDecoder *d, const char *format, unsigned int value)
{
	char message[256];

	sprintf(message, format, value);
	_Error(d, message);
}

/* Passes the message to the sceMpegCbError callback, or prints it when there is none. */
void _Error(MpegDecoder *d, const char *message)
{
	sceMpeg *mpeg = d->owner;

	if (mpeg && d && d->callbacks[sceMpegCbError].func) {
		sceMpegCbDataError data;
		data.type = sceMpegCbError;
		data.message = message;
		_dispatchMpegCallback(mpeg, (sceMpegCbData *)&data);
	} else
		_ErrMessage(message);
}

void _sendDataToIPU(MpegDecoder *d, void *data, int size)
{
	sceIpuStartDMA(&d->dma, data, size);
}

void _sequenceHeader(MpegDecoder *d)
{
	d->firstField = 0;
	d->horizontalSize = _nextBit(d, SIZE_VALUE_BITS);
	d->verticalSize = _nextBit(d, SIZE_VALUE_BITS);
	_nextBit(d, 4); /* aspect_ratio_information */
	_nextBit(d, 4); /* frame_rate_code */
	if (d->verticalSize > MAX_VERTICAL_SIZE)
		_Error(d, "vertical size > 2800");

	d->bitRate = _nextBit(d, BIT_RATE_VALUE_BITS);
	_nextBit(d, 1); /* marker_bit */
	d->vbvSize = _nextBit(d, VBV_SIZE_VALUE_BITS);
	_nextBit(d, 1); /* constrained_parameters_flag */
	/* A matrix in the stream is loaded by IPU_SETIQ straight from the input FIFO */
	d->loadIntra = _nextBit(d, 1);
	if (d->loadIntra) {
		_waitIpuIdle(d);
		_sendIpuCommand(d, IPU_SETIQ);
		_waitIpuIdle(d);
	} else
		loadMatrix(d, IPU_SETIQ, (QuadWord *)_defIQM);

	d->loadNonIntra = _nextBit(d, 1);
	if (d->loadNonIntra) {
		_waitIpuIdle(d);
		_sendIpuCommand(d, IPU_SETIQ | IPU_SETIQ_NON_INTRA);
		_waitIpuIdle(d);
	} else
		loadMatrix(d, IPU_SETIQ | IPU_SETIQ_NON_INTRA, (QuadWord *)_defNIQM);
	_extensionAndUserData(d);
	_initSeq(d->owner);
}

static void initPicture(MpegRef *ref, unsigned char *data, int width, int height)
{
	ref->data = data;
	ref->width = width;
	ref->height = height;
	ref->mbWidth = width >> MB_SHIFT;
	ref->mbHeight = height >> MB_SHIFT;
}

/*
 * Sets the defaults of MPEG-1 and allocates the three picture buffers again when the size changes; ends the decoding
 * when they do not fit in the work area.
 */
void _initSeq(sceMpeg *mpeg)
{
	MpegDecoder *d = mpeg->decoder;
	int width, height, rows, bottom, i;
	unsigned int size;

	if (!d->mpeg2) {
		d->progressive = 1;
		d->pictureStructure = FRAME_PICTURE;
		d->chromaFormat = CHROMA_420;
		d->progressiveFrame = 1;
		d->framePredFrameDct = 1;
		d->matrixCoefficients = 5; /* ITU-R BT.470-2 System B, G */
	}
	d->mbWidth = (d->horizontalSize + MB_PIXELS - 1) >> MB_SHIFT;
	if (d->mpeg2 && !d->progressive) /* each field a whole number of macroblock rows */
		rows = ((d->verticalSize + 2 * MB_PIXELS - 1) >> (MB_SHIFT + 1)) * 2;
	else
		rows = (d->verticalSize + MB_PIXELS - 1) >> MB_SHIFT;

	d->mbHeight = rows;
	width = d->mbWidth * MB_PIXELS;
	height = rows * MB_PIXELS;
	if (width != mpeg->width || height != mpeg->height) {
		mpeg->width = width;
		mpeg->height = height;
		size = d->mbWidth * rows * MB_BYTES;
		_workFree(&d->work);
		for (i = 0; i < REF_BUFFERS; i++)
			d->buffers[i] = _workAlloc(d, &d->work, size, PICTURE_ALIGN);
		if (!d->buffers[0] || !d->buffers[1] || !d->buffers[2]) {
			mpeg->width = mpeg->height = 0;
			d->tooLarge = 1;
			d->end = 1;
			return;
		}
		/* The macroblocks of the bottom field follow those of the top field in each buffer */
		bottom = d->mbWidth * rows / 2 * MB_BYTES;
		for (i = 0; i < REF_BUFFERS; i++) {
			initPicture(&d->pictures[REFS_FRAME][i], d->buffers[i], width, height);
			initPicture(&d->pictures[TOP_FIELD][i], d->buffers[i], width, height / 2);
			initPicture(&d->pictures[BOTTOM_FIELD][i], d->buffers[i] + bottom, width, height / 2);
		}
	}
}

/*
 * Loads a matrix from memory with IPU_SETIQ: the bitstream DMA is stopped and the matrix written into the input
 * FIFO.
 */
static void loadMatrix(MpegDecoder *d, unsigned int command, QuadWord *matrix)
{
	sceMpegCbData data;
	int i;

	_waitIpuIdle(d);
	data.type = sceMpegCbStopDMA;
	_dispatchMpegCallback(d->owner, &data);
	_waitIpuIdle(d);
	ps2ipu_regs[IPU_CMD] = IPU_BCLR;
	_waitIpuIdle(d);
	/* A write to the IPU input FIFO must transfer one whole quadword; the matrix is four. */
	for (i = 0; i < 4; i++) {
		__asm__ volatile(".set push\n.set noreorder\nlq $8,0(%0)\n\tsq $8,0(%1)\n.set pop\n"
		    :
		    : "r"(&matrix[i]), "r"(ps2ipu_regs + IPU_IN_FIFO)
		    : "$8");
	}
	_sendIpuCommand(d, command);
	_waitIpuIdle(d);
	data.type = sceMpegCbRestartDMA;
	_dispatchMpegCallback(d->owner, &data);
}

void _sequenceExtension(MpegDecoder *d)
{
	int profile, widthExt, heightExt;

	d->mpeg2 = 1;
	_ipuSetMPEG1(0);
	profile = _nextBit(d, 8); /* profile_and_level_indication */
	d->progressive = _nextBit(d, 1);
	d->chromaFormat = _nextBit(d, 2);
	if (d->chromaFormat != CHROMA_420)
		_Error(d, "_chroma_format needs to be 1: 420");
	widthExt = _nextBit(d, 2);
	heightExt = _nextBit(d, 2);
	d->horizontalSize = (widthExt << SIZE_VALUE_BITS) | (d->horizontalSize & SIZE_VALUE_MASK);
	d->verticalSize = (heightExt << SIZE_VALUE_BITS) | (d->verticalSize & SIZE_VALUE_MASK);
	d->bitRate += _nextBit(d, 12) << BIT_RATE_VALUE_BITS;
	_nextBit(d, 1); /* marker_bit */
	d->vbvSize += _nextBit(d, 8) << VBV_SIZE_VALUE_BITS;
	_nextBit(d, 1); /* low_delay */
	_nextBit(d, 2); /* frame_rate_extension_n */
	_nextBit(d, 5); /* frame_rate_extension_d */
	if (profile != PROFILE_MP_ML && profile != PROFILE_SP_ML)
		_Error(d, "Unsupported profile/level");
}

void _sequenceDisplayExtension(MpegDecoder *d)
{
	_nextBit(d, 3); /* video_format */
	if (_nextBit(d, 1)) { /* colour_description */
		_nextBit(d, 8); /* colour_primaries */
		_nextBit(d, 8); /* transfer_characteristics */
		d->matrixCoefficients = _nextBit(d, 8);
	}
	d->displayHorizontal = _nextBit(d, 14);
	_nextBit(d, 1); /* marker_bit */
	d->displayVertical = _nextBit(d, 14);
}

void _sequenceScalableExtension(MpegDecoder *d)
{
	_Error(d, "_sequenceScalableExtension() is not implemented");
}

void _unknown_extension(MpegDecoder *d)
{
	_Error(d, "Unknown Extension");
}

void _pictureSpatialScalableExtension(MpegDecoder *d)
{
	_Error(d, "_pictureSpatialScalableExtension is not supported");
}

void _pictureTemporalScalableExtension(MpegDecoder *d)
{
	_Error(d, "_pictureTemporalScalableExtension is not supported");
}

int _defStopDMA(sceMpeg *mpeg, sceMpegCbData *data, void *arg)
{
	sceIpuStopDMA(&mpeg->decoder->dma);
	return 1;
}

int _defRestartDMA(sceMpeg *mpeg, sceMpegCbData *data, void *arg)
{
	sceIpuRestartDMA(&mpeg->decoder->dma);
	return 1;
}
