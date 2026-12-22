/*
 * The sequence layer of the decoder: reset, error reports, the sequence header and its extensions, and the
 * allocation of the picture buffers for the sequence size.
 */

#include <stdio.h>
#include <sys/ioctl.h>
#include "decoder.h"

#define MAX_VERTICAL_SIZE 2800

typedef unsigned int QuadWord __attribute__((mode(TI))); /* 128 bits */

static void loadMatrix(MpegDecoder *d, unsigned int command, QuadWord *matrix);
static void initBuffers(MpegRef *frameA, MpegRef *frameB, MpegRef *frameC, MpegRef *topA, MpegRef *topB, MpegRef *topC,
    MpegRef *bottomA, MpegRef *bottomB, MpegRef *bottomC, unsigned char *bufA, unsigned char *bufB, unsigned char *bufC,
    int width, int height);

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

static int initPicture(MpegRef *ref, int width, int height)
{
	ref->width = width;
	ref->height = height;
	ref->mbWidth = width >> MB_SHIFT;
	ref->mbHeight = height >> MB_SHIFT;
	return 1;
}

void _sequenceHeader(MpegDecoder *d)
{
	unsigned int bits;

	d->firstField = 0;
	/* horizontal_size_value, vertical_size_value, aspect_ratio_information, frame_rate_code */
	bits = _nextBit(d, 32);
	d->verticalSize = (bits >> 8) & 0xfff;
	d->horizontalSize = bits >> 20;
	if (d->verticalSize > MAX_VERTICAL_SIZE)
		_Error(d, "vertical size > 2800");

	/* bit_rate_value, marker_bit, vbv_buffer_size_value, constrained_parameters_flag */
	bits = _nextBit(d, 30);
	d->vbvSize = (bits >> 1) & 0x3ff;
	d->bitRate = bits >> 12;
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

/*
 * Sets the defaults of MPEG-1 and allocates the three picture buffers again when the size changes; ends the decoding
 * when they do not fit in the work area.
 */
void _initSeq(sceMpeg *mpeg)
{
	MpegDecoder *d = mpeg->decoder;
	int width, height, rows;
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
		_alalcFree(&d->work);
		d->buffers[0] = _alalcAlloc(d, &d->work, size, 64);
		d->buffers[1] = _alalcAlloc(d, &d->work, size, 64);
		d->buffers[2] = _alalcAlloc(d, &d->work, size, 64);
		if (!d->buffers[0] || !d->buffers[1] || !d->buffers[2]) {
			mpeg->width = mpeg->height = 0;
			d->tooLarge = 1;
			d->end = 1;
			return;
		}
		initBuffers(&d->pictures[0], &d->pictures[1], &d->pictures[2], &d->pictures[3], &d->pictures[4],
		    &d->pictures[5], &d->pictures[6], &d->pictures[7], &d->pictures[8], d->buffers[0], d->buffers[1],
		    d->buffers[2], width, height);
		initPicture(&d->pictures[0], width, height);
		initPicture(&d->pictures[1], width, height);
		initPicture(&d->pictures[2], width, height);
		initPicture(&d->pictures[3], width, height >> 1);
		initPicture(&d->pictures[4], width, height >> 1);
		initPicture(&d->pictures[5], width, height >> 1);
		initPicture(&d->pictures[6], width, height >> 1);
		initPicture(&d->pictures[7], width, height >> 1);
		initPicture(&d->pictures[8], width, height >> 1);
	}
}

/* The macroblocks of the bottom field follow those of the top field in each buffer. */
static void initBuffers(MpegRef *frameA, MpegRef *frameB, MpegRef *frameC, MpegRef *topA, MpegRef *topB, MpegRef *topC,
    MpegRef *bottomA, MpegRef *bottomB, MpegRef *bottomC, unsigned char *bufA, unsigned char *bufB, unsigned char *bufC,
    int width, int height)
{
	int offset = width * height / (2 * MB_PIXELS * MB_PIXELS) * MB_BYTES;

	frameA->data = bufA;
	frameB->data = bufB;
	frameC->data = bufC;
	topA->data = bufA;
	topB->data = bufB;
	topC->data = bufC;
	bottomA->data = bufA + offset;
	bottomB->data = bufB + offset;
	bottomC->data = bufC + offset;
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
	unsigned int bits;
	int profile, widthExt, heightExt, rateExt, vbvExt;

	d->mpeg2 = 1;
	_ipuSetMPEG1(0);
	/*
	 * profile_and_level_indication, progressive_sequence, chroma_format, horizontal_size_extension,
	 * vertical_size_extension, bit_rate_extension, marker_bit
	 */
	bits = _nextBit(d, 28);
	rateExt = (bits >> 1) & 0xfff;
	heightExt = (bits >> 13) & 3;
	widthExt = (bits >> 15) & 3;
	d->chromaFormat = (bits >> 17) & 3;
	if (d->chromaFormat != CHROMA_420)
		_Error(d, "_chroma_format needs to be 1: 420");
	d->progressive = (bits >> 19) & 1;
	profile = bits >> 20;
	/* vbv_buffer_size_extension, low_delay, frame_rate_extension_n, frame_rate_extension_d */
	vbvExt = _nextBit(d, 16) >> 8;
	if (profile != PROFILE_MP_ML && profile != PROFILE_SP_ML)
		_Error(d, "Unsupported profile/level");
	d->horizontalSize = (widthExt << 12) | (d->horizontalSize & 0xfff);
	d->verticalSize = (heightExt << 12) | (d->verticalSize & 0xfff);
	d->bitRate += rateExt << 18;
	d->vbvSize += vbvExt << 10;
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
