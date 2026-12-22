/*
 * The interface of PsIIlibmpeg: the decoder handle in the scratchpad, its callbacks, the work area allocator,
 * and the loop that decodes pictures up to the next one to show.
 */

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "decoder.h"

#define SPR_SIZE 16384 /* the scratchpad of the EE */

static int getPicture(sceMpeg *mpeg);
static int decodePicture(sceMpeg *mpeg, int count, int limit);
static int decodeFields(sceMpeg *mpeg, int count, int limit);

int ps2spr_fd = -1;
static char libraryId[] = "PsIIlibmpeg ....";
void *ps2spr_ptr;
void *ps2spr_ptr_p;

int sceMpegInit(void)
{
	if (ps2spr_fd < 0) {
		ps2spr_fd = open(PS2_DEV_SPR, O_RDWR);
		if (ps2spr_fd < 0) {
			perror(PS2_DEV_SPR);
			ps2spr_fd = -1;
			return -1;
		}
		ps2spr_ptr = mmap(0, SPR_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, ps2spr_fd, 0);
		if (ps2spr_ptr == MAP_FAILED) {
			close(ps2spr_fd);
			ps2spr_fd = -1;
			return -1;
		}
		memset(ps2spr_ptr, 0, SPR_SIZE);
		ps2spr_ptr_p = ps2spr_ptr;
	}
	sceIpuInit();
	return 1;
}

/*
 * Puts the decoder state at the start of the scratchpad and the prediction buffer after it; the stream table and
 * the picture buffers are allocated in work.
 */
int sceMpegCreate(sceMpeg *mpeg, void *work, int size)
{
	unsigned char *aligned = (unsigned char *)(((unsigned int)work + 3) / 4 * 4);
	MpegDecoder *d = ps2spr_ptr;

	mpeg->decoder = d;
	ps2spr_ptr_p = (void *)(((unsigned int)(d + 1) + QWORD_SIZE - 1) / QWORD_SIZE * QWORD_SIZE);
	_alalcInit(&d->work, aligned, size - (aligned - (unsigned char *)work));
	mpeg->width = 0;
	mpeg->height = 0;
	mpeg->frameCount = 0;
	mpeg->pts = -1;
	mpeg->dts = -1;
	mpeg->pictureFlags = 0;
	mpeg->nextPts = -1;
	mpeg->nextDts = -1;
	mpeg->nextFlags = 0;
	d->ptm = -1;
	d->dispCenterX[0] = 0;
	d->dispCenterX[1] = 0;
	d->dispCenterX[2] = 0;
	d->dispCenterY[0] = 0;
	d->dispCenterY[1] = 0;
	d->dispCenterY[2] = 0;
	d->dispWidth = 0;
	d->dispHeight = 0;
	d->firstField = 0;
	d->image = 0;
	d->imageWidth = 0;
	d->imageHeight = 0;
	d->imageSize = 0;
	d->brokenLink = 0;
	d->hasPtm = PTM_NONE;
	d->callbacks[sceMpegCbError].func = 0;
	d->callbacks[sceMpegCbNodata].func = 0;
	d->callbacks[sceMpegCbStopDMA].func = _defStopDMA;
	d->callbacks[sceMpegCbRestartDMA].func = _defRestartDMA;
	d->callbacks[sceMpegCbBackground].func = 0;
	d->callbacks[sceMpegCbTimeStamp].func = 0;
	d->callbacks[sceMpegCbStr].func = 0;
	d->streams = _alalcAlloc(d, &d->work, MPEG_MAX_STREAMS * sizeof(MpegStream), 8);
	d->streamCount = 0;
	d->buffers[0] = 0;
	d->buffers[1] = 0;
	d->buffers[2] = 0;
	d->usePtsGap = 0;
	d->ptsGap = 0;
	d->lastPts = -1;
	d->showCount = 0;
	d->halfTicks = 0;
	d->firstFrame = 0;
	d->rgb = 1;
	d->limitI = -1;
	d->limitP = -1;
	d->limitB = -1;
	d->owner = mpeg;
	d->tooLarge = 0;
	_clearOnce(d);
	sceMpegReset(mpeg);
	sceMpegClearRefBuff(mpeg);
	d->refs[REFS_FRAME].forward = &d->pictures[0];
	d->refs[REFS_FRAME].backward = &d->pictures[1];
	d->refs[REFS_FRAME].auxiliary = &d->pictures[2];
	d->refs[TOP_FIELD].forward = &d->pictures[3];
	d->refs[TOP_FIELD].backward = &d->pictures[4];
	d->refs[TOP_FIELD].auxiliary = &d->pictures[5];
	d->refs[BOTTOM_FIELD].forward = &d->pictures[6];
	d->refs[BOTTOM_FIELD].backward = &d->pictures[7];
	d->refs[BOTTOM_FIELD].auxiliary = &d->pictures[8];
	_alalcSetDynamic(&d->work);
	d->scratch = ps2spr_ptr_p;
	return 1;
}

int sceMpegDelete(sceMpeg *mpeg)
{
	munmap(ps2spr_ptr, SPR_SIZE);
	close(ps2spr_fd);
	ps2spr_fd = -1;
	munmap((void *)ps2ipu_regs, IPU_MAP_SIZE);
	close(ps2ipu_fd);
	ps2ipu_fd = -1;
	return 1;
}

/* Starts the DMA of the bitstream in data to the IPU. */
int sceMpegAddBs(sceMpeg *mpeg, void *data, int size)
{
	_sendDataToIPU(mpeg->decoder, data, (size + 4 + QWORD_SIZE - 1) / QWORD_SIZE * QWORD_SIZE);
	return 1;
}

/* Decodes the next picture into image as RGB32; size is in macroblocks. */
int sceMpegGetPicture(sceMpeg *mpeg, void *image, int size)
{
	MpegDecoder *d = mpeg->decoder;

	d->rgb = 1;
	d->image = image;
	d->imageSize = size;
	d->imageWidth = d->imageHeight = 0;
	return getPicture(mpeg);
}

/* Decodes the next picture into image in the IPU format (MB_BYTES bytes per macroblock). */
int sceMpegGetPictureRAW8(sceMpeg *mpeg, void *image, int size)
{
	MpegDecoder *d = mpeg->decoder;

	d->rgb = 0;
	d->image = image;
	d->imageSize = size;
	d->imageWidth = d->imageHeight = 0;
	return getPicture(mpeg);
}

/* As sceMpegGetPictureRAW8, into an image of x by y macroblocks. */
int sceMpegGetPictureRAW8xy(sceMpeg *mpeg, void *image, int x, int y)
{
	MpegDecoder *d = mpeg->decoder;

	d->rgb = 0;
	d->image = image;
	d->imageWidth = x * MB_PIXELS;
	d->imageHeight = y * MB_PIXELS;
	d->imageSize = x * y;
	return getPicture(mpeg);
}

void sceMpegSetDecodeMode(sceMpeg *mpeg, int limitI, int limitP, int limitB)
{
	MpegDecoder *d = mpeg->decoder;

	d->limitI = limitI;
	d->limitP = limitP;
	d->limitB = limitB;
}

void sceMpegGetDecodeMode(sceMpeg *mpeg, int *limitI, int *limitP, int *limitB)
{
	MpegDecoder *d = mpeg->decoder;

	*limitI = d->limitI;
	*limitP = d->limitP;
	*limitB = d->limitB;
}

int sceMpegIsEnd(sceMpeg *mpeg)
{
	return mpeg->decoder->end;
}

/* Returns whether the decoding ended because the pictures are too large for the work area. */
int sceMpegIsTooLarge(sceMpeg *mpeg)
{
	return mpeg->decoder->tooLarge;
}

int sceMpegIsRefBuffEmpty(sceMpeg *mpeg)
{
	return mpeg->decoder->refCount == 0;
}

int sceMpegReset(sceMpeg *mpeg)
{
	MpegDecoder *d = mpeg->decoder;

	d->end = 0;
	d->refCount = 0;
	d->started = DECODE_IDLE;
	mpeg->frameCount = 0;
	d->firstFrame = 0;
	d->lastPts = -1;
	_clearEach(d);
	d->frame = 0;
	_initSeqAgain(d);
	return 1;
}

int sceMpegClearRefBuff(sceMpeg *mpeg)
{
	MpegDecoder *d = mpeg->decoder;

	if (d->refs[REFS_FRAME].forward)
		d->refs[REFS_FRAME].forward->valid = 0;
	if (d->refs[TOP_FIELD].forward)
		d->refs[TOP_FIELD].forward->valid = 0;
	if (d->refs[BOTTOM_FIELD].forward)
		d->refs[BOTTOM_FIELD].forward->valid = 0;
	if (d->refs[REFS_FRAME].backward)
		d->refs[REFS_FRAME].backward->valid = 0;
	if (d->refs[TOP_FIELD].backward)
		d->refs[TOP_FIELD].backward->valid = 0;
	if (d->refs[BOTTOM_FIELD].backward)
		d->refs[BOTTOM_FIELD].backward->valid = 0;
	return 1;
}

sceMpegCallback sceMpegAddCallback(sceMpeg *mpeg, int type, sceMpegCallback func, void *arg)
{
	MpegDecoder *d = mpeg->decoder;
	sceMpegCallback old = d->callbacks[type].func;

	d->callbacks[type].func = func;
	d->callbacks[type].arg = arg;
	return old;
}

int _dispatchMpegCallback(sceMpeg *mpeg, sceMpegCbData *data)
{
	int result = 0;

	if (mpeg && mpeg->decoder) {
		MpegDecoder *d = mpeg->decoder;
		sceMpegCallback cb = d->callbacks[data->type].func;
		if (cb)
			result = cb(mpeg, data, d->callbacks[data->type].arg);
	}
	return result;
}

int _dispatchMpegCbNodata(sceMpeg *mpeg)
{
	MpegDecoder *d = mpeg->decoder;
	sceMpegCbData data;
	int result;

	data.type = sceMpegCbNodata;
	result = _dispatchMpegCallback(mpeg, &data);
	if (!result)
		d->end = 1;
	return result;
}

void sceMpegSetDefaultPtsGap(sceMpeg *mpeg, long long gap)
{
	MpegDecoder *d = mpeg->decoder;

	d->usePtsGap = 1;
	d->ptsGap = gap;
}

void sceMpegResetDefaultPtsGap(sceMpeg *mpeg)
{
	MpegDecoder *d = mpeg->decoder;

	d->ptsGap = 0;
	d->usePtsGap = 0;
}

void sceMpegSetImageBuff(sceMpeg *mpeg, void *image)
{
	mpeg->decoder->image = image;
}

int sceMpegDispWidth(sceMpeg *mpeg)
{
	return mpeg->decoder->dispWidth;
}

int sceMpegDispHeight(sceMpeg *mpeg)
{
	return mpeg->decoder->dispHeight;
}

int *sceMpegDispCenterOffX(sceMpeg *mpeg)
{
	return mpeg->decoder->dispCenterX;
}

int *sceMpegDispCenterOffY(sceMpeg *mpeg)
{
	return mpeg->decoder->dispCenterY;
}

int sceSetBrokenLink(sceMpeg *mpeg, int broken)
{
	MpegDecoder *d = mpeg->decoder;
	int old = d->brokenLink;

	d->brokenLink = broken;
	return old;
}

void sceSetPtm(sceMpeg *mpeg, long long ptm)
{
	MpegDecoder *d = mpeg->decoder;

	d->ptm = ptm;
	d->hasPtm = PTM_SET;
}

void _alalcInit(Alalc *area, unsigned char *base, unsigned int size)
{
	area->base = base;
	area->size = size;
	area->next = base;
	area->dynamic = base;
}

void _alalcSetDynamic(Alalc *area)
{
	area->dynamic = area->next;
}

void _alalcFree(Alalc *area)
{
	area->next = area->dynamic;
}

void *_alalcAlloc(MpegDecoder *d, Alalc *area, unsigned int size, unsigned int align)
{
	unsigned char *p = (unsigned char *)(((unsigned int)area->next + align - 1) / align * align);

	if (p + size <= area->base + area->size)
		area->next = p + size;
	else {
		_Error(d, "work area size is too small");
		p = 0;
	}
	return p;
}

int _alalcRest(Alalc *area)
{
	return area->base + area->size - area->next;
}

/*
 * Decodes up to the next picture to output and returns its picture_coding_type, 0 at the end of the sequence or
 * -1 on error.
 */
static int getPicture(sceMpeg *mpeg)
{
	int type = I_TYPE;
	MpegDecoder *d = mpeg->decoder;
	int result = 0;

	d->end = 0;
	if ((unsigned int)d->image & 63) {
		_Error1(d, "image buffer needs to be aligned to 64byte boundary(0x%08x)", (unsigned int)d->image);
		return -1;
	}
	d->outputReady = 0;
	for (;;) {
		if (result != -1) {
			/* Skip a second field on its own, and a picture with the reserved picture_structure 0 */
			do {
				type = _nextHeader(d);
				if (type < 0)
					return -1;
			} while (d->mpeg2 && (d->pictureStructure != d->firstField || (type && !d->pictureStructure)));
			if (d->end)
				return -1;
		}
		switch (type) {
		case 0: /* sequence_end_code */
			_sceMpegFlush(mpeg);
			d->end = 1;
			break;
		case I_TYPE:
			d->countI = d->countP = d->countB = 0;
			result = decodePicture(mpeg, d->countI, d->limitI);
			d->countI++;
			break;
		case P_TYPE:
			result = decodePicture(mpeg, d->countP, d->limitP);
			d->countP++;
			break;
		case B_TYPE:
		case D_TYPE:
			result = decodePicture(mpeg, d->countB, d->limitB);
			d->countB++;
			break;
		}
		if (d->outputReady || d->end)
			return type;
	}
}

/* Decodes a frame picture, or skips it once count reaches limit, and outputs the picture to show before it. */
static int decodeFrame(sceMpeg *mpeg, int count, int limit)
{
	MpegDecoder *d = mpeg->decoder;
	int result;

	if (limit == -1 || count < limit) {
		if (d->started == DECODE_IDLE) {
			mpeg->frameCount = 0;
			d->started = DECODE_STARTED;
		}
		result = _updateRefImage(d, 0);
		result = result && _decPicture(d);
	} else {
		result = _updateRefImage(d, 0);
		_dispatchMpegCbNodata(mpeg);
	}
	_outputFrame(d, d->frame, d->refCount);
	mpeg->frameCount = d->frame - d->firstFrame;
	if (!d->secondField) {
		d->frame++;
		d->refCount++;
	}
	return result;
}

static int decodePicture(sceMpeg *mpeg, int count, int limit)
{
	int result;

	if (mpeg->decoder->pictureStructure == FRAME_PICTURE)
		result = decodeFrame(mpeg, count, limit);
	else
		result = decodeFields(mpeg, count, limit);
	return result;
}

/* Decodes the two field pictures of a frame; returns -1 when the second has the parity of the first. */
static int decodeFields(sceMpeg *mpeg, int count, int limit)
{
	int decode = 0;
	MpegDecoder *d = mpeg->decoder;
	int result;
	int nextField;

	d->secondField = 0;
	if (limit == -1 || count < limit)
		decode = 1;
	if (d->started == DECODE_IDLE) {
		mpeg->frameCount = 0;
		d->started = DECODE_STARTED;
	}
	if (_updateRefImage(d, 0) && decode)
		_decPicture(d);
	d->secondField = 1;
	result = _nextHeader(d);
	if (result <= 0) {
		_sceMpegFlush(mpeg);
		d->end = 1;
		return 0;
	}
	nextField = d->firstField == TOP_FIELD ? BOTTOM_FIELD : TOP_FIELD;
	if (d->pictureStructure != nextField)
		return -1;
	result = result && _updateRefImage(d, 1);
	result = result && decode && _decPicture(d);
	_outputFrame(d, d->frame, d->refCount);
	d->secondField = 0;
	mpeg->frameCount = d->frame - d->firstFrame;
	d->frame++;
	d->refCount++;
	if (!decode)
		_dispatchMpegCbNodata(mpeg);
	return result;
}

int _sceMpegFlush(sceMpeg *mpeg)
{
	MpegDecoder *d = mpeg->decoder;
	int result = 0;

	if (d->refCount && d->started != DECODE_IDLE) {
		_lastFrame(d);
		mpeg->frameCount = d->frame - d->firstFrame;
		d->refCount = 0;
		result = 1;
	}
	return result;
}
