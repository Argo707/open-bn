/*
 * The video layer of the decoder on the IPU: the bitstream reader, the picture headers and extensions, slices
 * and macroblocks, motion compensation, and the output of the decoded pictures in display order.
 */

#include <stdio.h>
#include <string.h>
#include "decoder.h"
#include "motion.h"

/* The results of sliceA0 and decodeSlice */
#define SLICE_OK 0
#define SLICE_ERROR 1 /* skip to the next slice */
#define SLICE_ABORT 2 /* skip to the next picture */
#define SLICE_NEXT 3  /* the next slice starts */

/* The codes of IPU_VDEC_MBAI that are not an increment */
#define MBAI_STUFFING 34
#define MBAI_ESCAPE 35 /* add MBAI_ESCAPE_INCREMENT */
#define MBAI_ESCAPE_INCREMENT 33
#define MBAI_STUFFING_BITS 0xf /* macroblock_stuffing, 11 bits */

#define PRED_CHROMA 512 /* offset of the chroma prediction in MpegDecoder.scratch */
#define PRED_LUMA_LINE_SHIFT 5   /* a luma line of the prediction: 16 halfwords */
#define PRED_CHROMA_LINE_SHIFT 4 /* a chroma line: 8 halfwords */

/* The clobber list of inline assembly that calls a C function: all the registers a call may change. */
#define CALL_CLOBBERS \
	"$2", "$3", "$4", "$5", "$6", "$7", "$8", "$9", "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25", "$31", \
	    "hi", "lo", "memory"

static inline void writeCommand(unsigned cmd)
{
	ps2ipu_regs[IPU_CMD] = cmd;
	__asm__ volatile("sync.p");
}

static inline void sendCommand(MpegDecoder *d, unsigned cmd)
{
	writeCommand(cmd);
	d->refreshBits = 1;
}

static int decodeSlice(MpegDecoder *d, int total);

/* Fetches the prediction of the macroblock and points mbDest at it in the picture being decoded. */
static inline int reconstruct(MpegDecoder *d)
{
	int intra = d->mbType & MACROBLOCK_INTRA;
	int x = d->mbAddress % d->mbWidth;
	int y = d->mbAddress / d->mbWidth;

	if (!intra) {
		if (d->motionType < MC_FIELD || d->motionType > MC_DMV) {
			_Error1(d, "Invalid modion type -- ignored(%d)", d->motionType);
			d->fault = 1;
			return 0;
		}
		_getAllRefs(d, x << MB_SHIFT, y << MB_SHIFT);
	}
	d->intra = intra;
	if (d->pictureStructure == FRAME_PICTURE) {
		MpegRef *ref = d->refs[REFS_FRAME].target;
		d->mbDest = ref->data + MB_BYTES * (x * ref->mbHeight + y);
	} else {
		MpegRef *field =
		    d->pictureStructure == BOTTOM_FIELD ? d->refs[BOTTOM_FIELD].target : d->refs[TOP_FIELD].target;
		d->mbDest = field->data + MB_BYTES * (x * field->mbHeight + y);
	}
	return 1;
}

/*
 * Builds the prediction of the macroblock at (x, y) in scratch: the forward one, then the backward one averaged
 * with it. A P picture without forward motion predicts from the same place in the forward reference.
 */
void _getAllRefs(MpegDecoder *d, int x, int y)
{
	/*
	 * Frame predictions use a two-line stride for field motion. In a field
	 * picture, field selects the reference pair instead.
	 */
	int field = 1, average = 0;
	int mv[2][2];

	if ((d->mbType & MACROBLOCK_MOTION_FORWARD) || d->pictureType == P_TYPE) {
		if (d->pictureStructure == FRAME_PICTURE) {
			if (d->motionType == MC_FRAME || !(d->mbType & MACROBLOCK_MOTION_FORWARD)) {
				_getRef0(d, d->refs[REFS_FRAME].forward, 0, 0, 0, MB_PIXELS, x, y, d->pmv[0][0][0],
				    d->pmv[0][0][1], 0, 0);
			} else if (d->motionType == MC_FIELD) {
				_getRef0(d, d->refs[REFS_FRAME].forward, d->fieldSelect[0][0], 0, 0, MB_HALF_PIXELS, x,
				    y, d->pmv[0][0][0], d->pmv[0][0][1] >> 1, field, 0);
				_getRef0(d, d->refs[REFS_FRAME].forward, d->fieldSelect[1][0], 1, 0, MB_HALF_PIXELS, x,
				    y, d->pmv[1][0][0], d->pmv[1][0][1] >> 1, field, 0);
			} else if (d->motionType == MC_DMV) {
				_dualPrimeVector(d, mv, d->dmvector, d->pmv[0][0][0], d->pmv[0][0][1] >> 1);
				_getRef0(d, d->refs[REFS_FRAME].forward, 0, 0, 0, MB_HALF_PIXELS, x, y, d->pmv[0][0][0],
				    d->pmv[0][0][1] >> 1, field, 0);
				_getRef0(d, d->refs[REFS_FRAME].forward, 1, 0, 0, MB_HALF_PIXELS, x, y, mv[0][0],
				    mv[0][1], field, 1);
				_getRef0(d, d->refs[REFS_FRAME].forward, 1, 1, 0, MB_HALF_PIXELS, x, y, d->pmv[0][0][0],
				    d->pmv[0][0][1] >> 1, field, 0);
				_getRef0(d, d->refs[REFS_FRAME].forward, 0, 1, 0, MB_HALF_PIXELS, x, y, mv[1][0],
				    mv[1][1], field, 1);
			} else
				_Error1(d, "(a) invalid motion_type(%d)-0", d->motionType);
		} else {
			/* [forward/backward][top/bottom]: the second field of a P frame can predict from the first */
			MpegRef *fields[2][2];
			int bottom;
			fields[0][0] = d->refs[TOP_FIELD].forward;
			fields[0][1] = d->refs[BOTTOM_FIELD].forward;
			fields[1][0] = d->refs[TOP_FIELD].backward;
			fields[1][1] = d->refs[BOTTOM_FIELD].backward;
			bottom = d->pictureStructure == BOTTOM_FIELD;
			field = d->pictureType == P_TYPE && d->secondField && bottom != d->fieldSelect[0][0];
			if (d->motionType == MC_FIELD || !(d->mbType & MACROBLOCK_MOTION_FORWARD)) {
				_getRef0(d, fields[field][d->fieldSelect[0][0]], 0, 0, 0, MB_PIXELS, x, y,
				    d->pmv[0][0][0], d->pmv[0][0][1], 0, 0);
			} else if (d->motionType == MC_16X8) {
				_getRef0(d, fields[field][d->fieldSelect[0][0]], 0, 0, 0, MB_HALF_PIXELS, x, y,
				    d->pmv[0][0][0], d->pmv[0][0][1], 0, 0);
				field = d->pictureType == P_TYPE && d->secondField && bottom != d->fieldSelect[1][0];
				_getRef0(d, fields[field][d->fieldSelect[1][0]], 0, 0, MB_HALF_PIXELS, MB_HALF_PIXELS,
				    x, y, d->pmv[1][0][0], d->pmv[1][0][1], 0, 0);
			} else if (d->motionType == MC_DMV) {
				field = 0;
				if (d->secondField)
					field = 1;
				_dualPrimeVector(d, mv, d->dmvector, d->pmv[0][0][0], d->pmv[0][0][1]);
				_getRef0(d, fields[0][bottom], 0, 0, 0, MB_PIXELS, x, y, d->pmv[0][0][0],
				    d->pmv[0][0][1], 0, 0);
				_getRef0(d, fields[field][!bottom], 0, 0, 0, MB_PIXELS, x, y, mv[0][0], mv[0][1], 0, 1);
			} else
				_Error1(d, "(b) invalid motion_type(%d)-1", d->motionType);
		}
		average = 1;
	}
	if (d->mbType & MACROBLOCK_MOTION_BACKWARD) {
		if (d->pictureStructure == FRAME_PICTURE) {
			if (d->motionType == MC_FRAME) {
				_getRef0(d, d->refs[REFS_FRAME].backward, 0, 0, 0, MB_PIXELS, x, y, d->pmv[0][1][0],
				    d->pmv[0][1][1], 0, average);
			} else {
				field = 1;
				_getRef0(d, d->refs[REFS_FRAME].backward, d->fieldSelect[0][1], 0, 0, MB_HALF_PIXELS, x,
				    y, d->pmv[0][1][0], d->pmv[0][1][1] >> 1, field, average);
				_getRef0(d, d->refs[REFS_FRAME].backward, d->fieldSelect[1][1], 1, 0, MB_HALF_PIXELS, x,
				    y, d->pmv[1][1][0], d->pmv[1][1][1] >> 1, field, average);
			}
		} else if (d->motionType == MC_FIELD) {
			_getRef0(d, d->fieldSelect[0][1] ? d->refs[BOTTOM_FIELD].backward : d->refs[TOP_FIELD].backward,
			    0, 0, 0, MB_PIXELS, x, y, d->pmv[0][1][0], d->pmv[0][1][1], 0, average);
		} else if (d->motionType == MC_16X8) {
			_getRef0(d, d->fieldSelect[0][1] ? d->refs[BOTTOM_FIELD].backward : d->refs[TOP_FIELD].backward,
			    0, 0, 0, MB_HALF_PIXELS, x, y, d->pmv[0][1][0], d->pmv[0][1][1], 0, average);
			_getRef0(d, d->fieldSelect[1][1] ? d->refs[BOTTOM_FIELD].backward : d->refs[TOP_FIELD].backward,
			    0, 0, MB_HALF_PIXELS, MB_HALF_PIXELS, x, y, d->pmv[1][1][0], d->pmv[1][1][1], 0, average);
		} else
			_Error1(d, "(c) invalid motion_type(%d)-2", d->motionType);
	}
}

/*
 * Fetches height lines of the prediction from ref: those of the macroblock at pixel (x, y) moved by the half-pel
 * vector (dx, dy), from its line start, into line start of scratch. With field set, the lines are those of field
 * sourceField of the frame and go to the lines of field destField; with average set, they are averaged with the
 * prediction already there.
 */
void _getRef0(MpegDecoder *d, MpegRef *ref, int sourceField, int destField, int start, int height, int x, int y, int dx,
    int dy, int field, int average)
{
	static void *luma[] = { mc_Y, mc_YV, mc_YH, mc_YHV, mc_AY, mc_AYV, mc_AYH, mc_AYHV };
	static void *chroma[] = { mc_C, mc_CV, mc_CH, mc_CHV, mc_AC, mc_ACV, mc_ACH, mc_ACHV };
	unsigned char *scratch = d->scratch;
	int srcX, srcY, line, halfX, halfY;

	{
		int col, row, block;
		unsigned char *left, *right, *dst;
		int offset, rows, tail;
		int lumaPitch;
		void *entry;
		srcX = (dx >> 1) + x;
		srcY = (field ? ((dy >> 1) << 1) : (dy >> 1)) + sourceField + start + y;
		halfX = dx & 1;
		halfY = dy & 1;
		row = srcY >> MB_SHIFT;
		line = srcY - (row << MB_SHIFT);
		col = srcX >> MB_SHIFT;
		block = col * ref->mbHeight + row;
		offset = srcX - (col << MB_SHIFT);
		dst = scratch + ((destField + start) << PRED_LUMA_LINE_SHIFT);
		if (halfY) {
			if (line + (height << field) >= MB_PIXELS) {
				rows = (MB_PIXELS >> field) - (line >> field) - 1;
				tail = height - rows;
			} else {
				rows = height;
				tail = 0;
			}
		} else {
			if (line + (height << field) > MB_PIXELS) {
				rows = (MB_PIXELS >> field) - (line >> field);
				tail = height - rows;
			} else {
				rows = height;
				tail = 0;
			}
		}

		left = ref->data + MB_BYTES * block + MB_PIXELS * line;
		right = ref->data + MB_BYTES * (block + ref->mbHeight) + MB_PIXELS * line;
		lumaPitch = MB_PIXELS << field;
		entry = luma[(average << 2) | (halfX << 1) | halfY];
		MC_Y(left, right, dst, offset, lumaPitch, tail, rows, entry);
	}

	{
		int col, row, block;
		unsigned char *left, *right, *dst;
		int rows, offset, tail;
		int chromaPitch;
		void *entry;
		int chromaHeight;
		int chromaDx, chromaDy, chromaStart;
		chromaDx = dx / 2;
		chromaDy = dy / 2;
		chromaStart = start >> 1;
		chromaHeight = height >> 1;
		srcX = (chromaDx >> 1) + (x >> 1);
		if (field)
			srcY = ((chromaDy >> 1) << 1) + sourceField + chromaStart + (y >> 1);
		else
			srcY = (chromaDy >> 1) + sourceField + chromaStart + (y >> 1);
		halfX = chromaDx & 1;
		halfY = chromaDy & 1;
		row = srcY >> MB_CHROMA_SHIFT;
		line = srcY - (row << MB_CHROMA_SHIFT);
		col = srcX >> MB_CHROMA_SHIFT;
		block = col * ref->mbHeight + row;
		offset = srcX - (col << MB_CHROMA_SHIFT);
		dst = scratch + PRED_CHROMA + ((destField + chromaStart) << PRED_CHROMA_LINE_SHIFT);
		if (halfY) {
			if (line + (chromaHeight << field) >= MB_CHROMA_PIXELS) {
				rows = (MB_CHROMA_PIXELS >> field) - (line >> field) - 1;
				tail = chromaHeight - rows;
			} else {
				rows = chromaHeight;
				tail = 0;
			}
		} else {
			if (line + (chromaHeight << field) > MB_CHROMA_PIXELS) {
				rows = (MB_CHROMA_PIXELS >> field) - (line >> field);
				tail = chromaHeight - rows;
			} else {
				rows = chromaHeight;
				tail = 0;
			}
		}
		left = ref->data + MB_BYTES * block + MB_CHROMA + MB_CHROMA_PIXELS * line;
		right = ref->data + MB_BYTES * (block + ref->mbHeight) + MB_CHROMA + MB_CHROMA_PIXELS * line;
		chromaPitch = MB_CHROMA_PIXELS << field;
		entry = chroma[(average << 2) | (halfX << 1) | halfY];
		MC_C(left, right, dst, rows, chromaPitch, offset, tail, entry);
	}
}

/* Indexed by extension_start_code_identifier */
static void (*extensions[])(MpegDecoder *) = {
	_unknown_extension, /* 0 */
	_sequenceExtension, /* 1 */
	_sequenceDisplayExtension, /* 2 */
	_quantMatrixExtension, /* 3 */
	_copyrightExtension, /* 4 */
	_sequenceScalableExtension, /* 5 */
	_unknown_extension, /* 6 */
	_pictureDisplayExtension, /* 7 */
	_pictureCodingExtension, /* 8 */
	_pictureSpatialScalableExtension, /* 9 */
	_pictureTemporalScalableExtension, /* 10 */
};

void _ipuSetMPEG1(int enable)
{
	ps2ipu_regs[IPU_CTRL] = (ps2ipu_regs[IPU_CTRL] & ~IPU_CTRL_MP1) | (enable << IPU_CTRL_MP1_SHIFT);
}

/* Asks for more data when the input DMA has nothing left to send; returns 0 to stop waiting. */
int _waitBdecOut_nodata(MpegDecoder *d)
{
	int ok = 1;

	if (!ioctl(ps2ipu_fd, PS2IOC_SENDQCT, 0))
		ok = _dispatchMpegCbNodata(d->owner);
	return ok;
}

/*
 * Each IPU output group supplies 32 signed halfwords. Saturate to
 * [0,255] before packing two quadwords of reconstructed pixels.
 * The FIFO count is in quadwords, so poll for groups of four.
 */
/* clang-format off */
#define BDEC_POLL \
 "li $18,12\n" \
 "1: li $4,-1\n" \
 "pextlb $19,$0,$4\n" \
 "li $4,5000\n" \
 "lw $2,16($16)\n" \
 "2: andi $3,$2,0xc0\n" \
 "beqz $3,4f\n" \
 "srl $5,$3,6\n" \
 "3: lq $2,4096($16)\n" \
 "addiu $17,$17,32\n"
#define BDEC_RETRY \
 "bnez $5,3b\n" \
 "sq $3,-16($17)\n" \
 "bgtz $18,2b\n" \
 "lw $2,16($16)\n" \
 "b 5f\n" \
 "nop\n" \
 "4: andi $3,$2,0x4000\n" \
 "bnez $3,5f\n" \
 "addiu $4,$4,-1\n" \
 "bgtz $4,2b\n" \
 "lw $2,16($16)\n" \
 "move $4,%0\n" \
 ".set reorder\n" \
 "jal _waitBdecOut_nodata\n" \
 ".set noreorder\n" \
 "nop\n" \
 "bnez $2,1b\n" \
 "nop\n5:\n.set pop\n"
#define BDEC_CLIP_SECOND \
 "pminh $3,$3,$19\n" \
 "pminh $2,$2,$19\n" \
 "pmaxh $3,$3,$0\n" \
 "pmaxh $2,$2,$0\n" \
 "ppacb $3,$2,$3\n"

static inline void storeIntra(MpegDecoder *d)
{
 __asm__ volatile(
 ".set push\n.set noreorder\n.set mips3\n"
 "move $16,%1\n"
 "move $17,%2\n"
 BDEC_POLL
 "pminh $2,$2,$19\n"
 "lq $3,4096($16)\n"
 "pmaxh $2,$2,$0\n"
 "pminh $3,$3,$19\n"
 "addiu $5,$5,-1\n"
 "pmaxh $3,$3,$0\n"
 "addiu $18,$18,-1\n"
 "ppacb $2,$3,$2\n"
 "sq $2,-32($17)\n"
 "lq $3,4096($16)\n"
 "lq $2,4096($16)\n"
 BDEC_CLIP_SECOND
 BDEC_RETRY
 : : "r"(d),"r"(ps2ipu_regs),"r"(d->mbDest)
 : CALL_CLOBBERS,"$16","$17","$18","$19");
}

static inline void storePrediction(MpegDecoder *d)
{
 unsigned char *dst=d->mbDest,*src=d->scratch;
 __asm__ volatile(
 ".set push\n.set noreorder\n.set mips3\n"
 "li $18,12\n"
 "li $3,-1\n"
 "pextlb $19,$0,$3\n"
 "1: lq $2,0(%1)\n"
 "addiu $18,$18,-1\n"
 "pminh $2,$2,$19\n"
 "lq $3,16(%1)\n"
 "pmaxh $2,$2,$0\n"
 "pminh $3,$3,$19\n"
 "addiu %1,%1,64\n"
 "pmaxh $3,$3,$0\n"
 "addiu %0,%0,32\n"
 "ppacb $2,$3,$2\n"
 "sq $2,-32(%0)\n"
 "lq $3,-32(%1)\n"
 "lq $2,-16(%1)\n"
 BDEC_CLIP_SECOND
 "bgtz $18,1b\n"
 "sq $3,-16(%0)\n"
 ".set pop\n"
 : "+r"(dst),"+r"(src) : : "$2","$3","$18","$19","memory");
}

static inline void storeResidual(MpegDecoder *d)
{
 __asm__ volatile(
 ".set push\n.set noreorder\n.set mips3\n"
 "move $16,%1\n"
 "move $17,%2\n"
 "move $20,%3\n"
 BDEC_POLL
 "lq $6,0($20)\n"
 "addiu $5,$5,-1\n"
 "lq $3,4096($16)\n"
 "paddh $2,$2,$6\n"
 "lq $6,16($20)\n"
 "pminh $2,$2,$19\n"
 "paddh $3,$3,$6\n"
 "pmaxh $2,$2,$0\n"
 "pminh $3,$3,$19\n"
 "addiu $20,$20,64\n"
 "pmaxh $3,$3,$0\n"
 "addiu $18,$18,-1\n"
 "ppacb $2,$3,$2\n"
 "sq $2,-32($17)\n"
 "lq $3,4096($16)\n"
 "lq $6,-32($20)\n"
 "lq $2,4096($16)\n"
 "paddh $3,$3,$6\n"
 "lq $6,-16($20)\n"
 "pminh $3,$3,$19\n"
 "paddh $2,$2,$6\n"
 "pmaxh $3,$3,$0\n"
 "pminh $2,$2,$19\n"
 "pmaxh $2,$2,$0\n"
 "ppacb $3,$2,$3\n"
 BDEC_RETRY
 : : "r"(d),"r"(ps2ipu_regs),"r"(d->mbDest),"r"(d->scratch)
 : CALL_CLOBBERS,"$16","$17","$18","$19","$20");
}

/* clang-format on */
/*
 * Stores the macroblock the IPU decodes into mbDest: the intra pixels, the prediction alone, or the prediction
 * plus the residual. An IPU error resets it and returns 0.
 */
int _waitBdecOut(MpegDecoder *d)
{
	int ok = 1;
	sceMpegCbData cb;

	d->refreshBits = 1;
	if (d->intra && d->noResidual)
		_Error(d, "intra && skip MB");
	if (d->intra)
		storeIntra(d);
	else if (d->noResidual)
		storePrediction(d);
	else
		storeResidual(d);
	_waitIpuIdle(d);
	if (ps2ipu_regs[IPU_CTRL] & IPU_CTRL_ECD) {
		_Error(d, "Error code detected(BDEC)");
		cb.type = sceMpegCbStopDMA;
		_dispatchMpegCallback(d->owner, &cb);
		ps2ipu_regs[IPU_CTRL] = IPU_CTRL_RST;
		cb.type = sceMpegCbRestartDMA;
		_dispatchMpegCallback(d->owner, &cb);
		ok = 0;
	}
	return ok;
}

int _dmVector(MpegDecoder *d)
{
	return _ipuVdec(d, IPU_VDEC_DMV);
}

#define HALF(v) ((v)>0?((v)+1)>>1:(v)>>1)
#define THREE_HALVES(v) ((3*(v)+((v)>0?1:0))>>1)
/* Derives the vectors of dual-prime prediction towards the opposite parity from the vector (x, y) and dmvector. */
void _dualPrimeVector(MpegDecoder *d, int mv[2][2], int *dmvector, int x, int y)
{
	if (d->pictureStructure == FRAME_PICTURE) {
		if (d->topFieldFirst) {
			mv[0][0] = HALF(x) + dmvector[0];
			mv[0][1] = HALF(y) + dmvector[1] - 1;
			mv[1][0] = THREE_HALVES(x) + dmvector[0];
			mv[1][1] = THREE_HALVES(y) + dmvector[1] + 1;
		} else {
			mv[0][0] = THREE_HALVES(x) + dmvector[0];
			mv[0][1] = THREE_HALVES(y) + dmvector[1] - 1;
			mv[1][0] = HALF(x) + dmvector[0];
			mv[1][1] = HALF(y) + dmvector[1] + 1;
		}
	} else {
		mv[0][0] = HALF(x) + dmvector[0];
		mv[0][1] = HALF(y) + dmvector[1];
		if (d->pictureStructure == TOP_FIELD)
			--mv[0][1];
		else
			++mv[0][1];
	}
}

int _mbAddressIncrement(MpegDecoder *d)
{
	int more, sum = 0;

	do {
		unsigned code = _ipuVdec(d, IPU_VDEC_MBAI);
		switch (code) {
		case MBAI_STUFFING:
			more = 1;
			break;
		case MBAI_ESCAPE:
			more = 1;
			sum += MBAI_ESCAPE_INCREMENT;
			break;
		case 0: {
			unsigned bits = _peepBit(d, 11);
			if (d->mpeg2 && bits == MBAI_STUFFING_BITS) {
				_flushBuf(d, 11);
				more = 1;
			} else {
				_Error1(d, "Invalid macroblock_address_increment code(0x%08x)", code);
				d->fault = 1;
				return 1;
			}
			break;
		}
		default:
			more = 0;
			sum += code;
		}
	} while (more);
	return sum;
}

/* Decodes the slices of the picture; returns 1 when all its macroblocks are decoded. */
int _pictureData0(MpegDecoder *d)
{
	int result, total = d->mbWidth * d->mbHeight;

	if (d->pictureStructure != FRAME_PICTURE)
		total >>= 1;
	do
		result = decodeSlice(d, total);
	while (result == SLICE_ERROR || result == SLICE_NEXT);
	if (result == SLICE_ERROR || result == SLICE_ABORT)
		_Error(d, "= Skip to the next picture =");
	return result == SLICE_OK;
}

/* Reads the slice header and the address of its first macroblock. */
static int sliceA0(MpegDecoder *d)
{
	unsigned code;
	int extension;

	d->fault = 0;
	_nextStartCode(d);
	code = _peepBit(d, 32);
	if (code < SLICE_START_CODE_MIN || code > SLICE_START_CODE_MAX) {
		_Error1(d, "slice_start_code(0x%08x) out of range", code);
		return SLICE_ABORT;
	}
	_flushBuf(d, 32);
	extension = _sliceB(d);
	d->mbIncrement = _mbAddressIncrement(d);
	if (d->fault) {
		_Error(d, "_sliceA0(): error happens");
		return SLICE_ERROR;
	}
	/* The low byte of the start code is slice_vertical_position */
	d->mbAddress = ((extension << 7) + (code & 255) - 1) * d->mbWidth + d->mbIncrement - 1;
	d->resetDc = d->mbIncrement = 1;
	d->pmv[0][0][0] = d->pmv[0][0][1] = d->pmv[1][0][0] = d->pmv[1][0][1] = 0;
	d->pmv[0][1][0] = d->pmv[0][1][1] = d->pmv[1][1][0] = d->pmv[1][1][1] = 0;
	return SLICE_OK;
}

/* Waits while the IPU is busy without an error, asking for more data from time to time. */
static inline void waitIdle(MpegDecoder *d)
{
	int count = 0;

	while ((ps2ipu_regs[IPU_CTRL] & (IPU_CTRL_BUSY | IPU_CTRL_ECD)) == IPU_CTRL_BUSY) {
		if (count++ > IPU_POLL_LIMIT) {
			if (!_dispatchMpegCbNodata(d->owner))
				break;
			count = 0;
		}
	}
}

/* Sets up a skipped macroblock: a copy of the prediction, with zero vectors in a P picture. */
static inline int skippedMacroblock(MpegDecoder *d)
{
	int ok = 1;

	d->noResidual = 1;
	d->resetDc = 1;
	if (d->pictureType == P_TYPE)
		d->pmv[0][0][0] = d->pmv[0][0][1] = d->pmv[1][0][0] = d->pmv[1][0][1] = 0;
	if (d->pictureStructure == FRAME_PICTURE)
		d->motionType = MC_FRAME;
	else {
		d->motionType = MC_FIELD;
		d->fieldSelect[0][0] = d->fieldSelect[0][1] = d->pictureStructure == BOTTOM_FIELD;
	}
	if (d->pictureType == I_TYPE) {
		_Error(d, "skiped macroblock in I picure is not allowed");
		ok = 0;
	}
	d->mbType &= ~MACROBLOCK_INTRA;
	return ok;
}

/* Reads the macroblock header and its motion vectors and starts IPU_BDEC on its blocks. */
static inline int decodeMacroblock(MpegDecoder *d)
{
	int type, mvCount, mvFormatFrame, dmv, halveVertical;

	ps2ipu_regs[IPU_CTRL] = (ps2ipu_regs[IPU_CTRL] & ~IPU_CTRL_PCT) | (d->pictureType << IPU_CTRL_PCT_SHIFT);
	type = d->mbType = _ipuVdec(d, IPU_VDEC_MBTYPE);
	if (!type) {
		_Error(d, "Invalid macroblock_type code: 0");
		d->fault = 1;
		return 0;
	}
	if (d->pictureStructure == FRAME_PICTURE) {
		if (type & (MACROBLOCK_MOTION_FORWARD | MACROBLOCK_MOTION_BACKWARD))
			d->motionType = d->framePredFrameDct ? MC_FRAME : _nextBit(d, 2);
		else if ((type & MACROBLOCK_INTRA) && d->concealmentMotionVectors)
			d->motionType = MC_FRAME;
		mvCount = d->motionType == MC_FIELD ? 2 : 1;
		mvFormatFrame = d->motionType == MC_FRAME;
		halveVertical = !mvFormatFrame;
		d->dctType =
		    !d->framePredFrameDct && (type & (MACROBLOCK_INTRA | MACROBLOCK_PATTERN)) ? _nextBit(d, 1) : 0;
	} else {
		if (type & (MACROBLOCK_MOTION_FORWARD | MACROBLOCK_MOTION_BACKWARD))
			d->motionType = _nextBit(d, 2);
		else if ((type & MACROBLOCK_INTRA) && d->concealmentMotionVectors)
			d->motionType = MC_FIELD;
		mvCount = d->motionType == MC_16X8 ? 2 : 1;
		halveVertical = mvFormatFrame = d->dctType = 0;
	}
	dmv = d->motionType == MC_DMV;
	if (type & MACROBLOCK_QUANT)
		d->quantizerScale = _nextBit(d, 5);
	if ((type & MACROBLOCK_MOTION_FORWARD) || ((type & MACROBLOCK_INTRA) && d->concealmentMotionVectors)) {
		if (d->mpeg2)
			_motionVectors(d, 0, mvCount, mvFormatFrame, dmv, halveVertical);
		else
			_motionVector(d, d->pmv[0][0], d->dmvector, 0, 0, 0, d->fullPelForward);
	}
	if (d->fault)
		return 0;
	if (type & MACROBLOCK_MOTION_BACKWARD) {
		if (d->mpeg2)
			_motionVectors(d, 1, mvCount, mvFormatFrame, 0, halveVertical);
		else
			_motionVector(d, d->pmv[0][1], d->dmvector, 1, 0, 0, d->fullPelBackward);
	}
	if (d->fault)
		return 0;
	if ((type & MACROBLOCK_INTRA) && d->concealmentMotionVectors)
		_flushBuf(d, 1); /* marker_bit */
	if (type & (MACROBLOCK_INTRA | MACROBLOCK_PATTERN)) {
		waitIdle(d);
		_sendIpuCommand(d,
		    IPU_BDEC | ((type & MACROBLOCK_INTRA) << IPU_BDEC_MBI_SHIFT) | (d->resetDc << IPU_BDEC_DCR_SHIFT)
		        | (d->dctType << IPU_BDEC_DT_SHIFT) | (d->quantizerScale << IPU_BDEC_QSC_SHIFT));
	} else
		d->noResidual = 1;
	d->resetDc = 0;
	if (d->fault)
		return 0;
	if (!(type & MACROBLOCK_INTRA))
		d->resetDc = 1;
	else if (!d->concealmentMotionVectors) {
		/* An intra macroblock resets all the motion vector predictors */
		__asm__ volatile("sq $0,0(%0)\nsq $0,16(%0)" ::"r"(d->pmv));
	}
	if (d->pictureType == P_TYPE && !(type & (MACROBLOCK_INTRA | MACROBLOCK_MOTION_FORWARD))) {
		/* No forward motion in a P picture: a zero vector, and the forward predictors are reset */
		__asm__ volatile(".set push\n.set mips3\nsd $0,0(%0)\nsd $0,16(%0)\n.set pop" ::"r"(d->pmv));
		if (d->pictureStructure == FRAME_PICTURE)
			d->motionType = MC_FRAME;
		else {
			d->motionType = MC_FIELD;
			d->fieldSelect[0][0] = d->pictureStructure == BOTTOM_FIELD;
		}
	}
	return 1;
}

static int decodeSlice(MpegDecoder *d, int total)
{
	int result;

	d->mbAddress = 0;
	d->mbIncrement = 0;
	result = sliceA0(d);
	if (result)
		return result;
	d->fault = 0;
	for (;;) {
		if (d->mbAddress >= total)
			return SLICE_OK;
		d->noResidual = 0;
		if (!d->mbIncrement) {
			/* 23 zero bits end the slice */
			if (!_peepBit(d, 23) || d->fault) {
				d->fault = 0;
				return SLICE_NEXT;
			}
			d->mbIncrement = _mbAddressIncrement(d);
			if (d->fault) {
				d->fault = 0;
				return SLICE_ERROR;
			}
		}
		if (d->mbAddress >= total) {
			_Error(d, "Too many macroblocks in picture");
			return SLICE_ABORT;
		}
		if (d->mbIncrement == 1) {
			if (!decodeMacroblock(d)) {
				d->fault = 0;
				return SLICE_ERROR;
			}
		} else if (!skippedMacroblock(d)) {
			d->fault = 0;
			return SLICE_ABORT;
		}
		if (!reconstruct(d)) {
			d->fault = 0;
			return SLICE_ABORT;
		}
		if (!_waitBdecOut(d))
			return SLICE_ABORT;
		d->mbAddress++;
		d->mbIncrement--;
	}
}

/* Reads the motion vectors of direction dir (0 forward, 1 backward) of an MPEG-2 macroblock. */
void _motionVectors(MpegDecoder *d, int dir, int mvCount, int mvFormatFrame, int dmv, int halveVertical)
{
	if (mvCount == 1) {
		if (!mvFormatFrame && !dmv)
			d->fieldSelect[1][dir] = d->fieldSelect[0][dir] = _nextBit(d, 1);
		_motionVector(d, d->pmv[0][dir], d->dmvector, dir, dmv, halveVertical, 0);
		d->pmv[1][dir][0] = d->pmv[0][dir][0];
		d->pmv[1][dir][1] = d->pmv[0][dir][1];
	} else {
		d->fieldSelect[0][dir] = _nextBit(d, 1);
		_motionVector(d, d->pmv[0][dir], d->dmvector, dir, dmv, halveVertical, 0);
		d->fieldSelect[1][dir] = _nextBit(d, 1);
		_motionVector(d, d->pmv[1][dir], d->dmvector, dir, dmv, halveVertical, 0);
	}
}

#define DECODE_COMPONENT(p, size, fullPel) { \
	limit = 16 << (size); \
	vec = fullPel ? (*(p) >> 1) : *(p); \
	if (code > 0) { \
		vec += ((code - 1) << (size)) + residual + 1; \
		if (vec >= limit) \
			vec -= limit << 1; \
	} else if (code < 0) { \
		vec -= ((-code - 1) << (size)) + residual + 1; \
		if (vec < -limit) \
			vec += limit << 1; \
	} \
	*(p) = fullPel ? vec << 1 : vec; \
}

/*
 * Decodes one motion vector into its predictor pmv: motion_code and motion_residual of each component, wrapped
 * into the range of f_code. fullPel is the full_pel_vector of MPEG-1.
 */
void _motionVector(MpegDecoder *d, int *pmv, int *dmvector, int dir, int dmv, int halveVertical, int fullPel)
{
	int limit, vec;
	int hSize = d->rSize[dir][0], vSize = d->rSize[dir][1];
	int code = _ipuVdec(d, IPU_VDEC_MV);
	int residual = hSize && code ? _nextBit(d, hSize) : 0;

	if (fullPel) {
		DECODE_COMPONENT(pmv, hSize, 1);
	} else {
		DECODE_COMPONENT(pmv, hSize, 0);
	}
	if (dmv)
		dmvector[0] = _dmVector(d);
	code = _ipuVdec(d, IPU_VDEC_MV);
	residual = vSize && code ? _nextBit(d, vSize) : 0;
	if (halveVertical)
		pmv[1] >>= 1;
	{
		int *vertical = pmv + 1;
		if (fullPel) {
			DECODE_COMPONENT(vertical, vSize, 1);
		} else {
			DECODE_COMPONENT(vertical, vSize, 0);
		}
	}
	if (halveVertical)
		pmv[1] <<= 1;
	if (dmv)
		dmvector[1] = _dmVector(d);
}

#undef DECODE_COMPONENT

void _sendIpuCommand(MpegDecoder *d, unsigned cmd)
{
	sendCommand(d, cmd);
}

void _waitIpuIdle(MpegDecoder *d)
{
	waitIdle(d);
}

/*
 * Decodes one variable-length code with the IPU_VDEC table; returns its value (0 for an invalid code, which also
 * sets fault).
 */
int _ipuVdec(MpegDecoder *d, int table)
{
	int count = 0, busy, value;

	d->refreshBits = 1;
	waitIdle(d);
	sendCommand(d, IPU_VDEC | (table << IPU_VDEC_TBL_SHIFT));
	for (;;) {
		__asm__ volatile(
		    ".set push\n.set mips3\nld $8,0(%2)\ndsra32 %0,$8,0\ndsll32 %1,$8,0\ndsra32 %1,%1,0\n.set pop"
		    : "=&r"(busy), "=r"(value)
		    : "r"(ps2ipu_regs)
		    : "$8");
		if (busy >= 0)
			break;
		if (count++ > IPU_POLL_LIMIT) {
			if (!_dispatchMpegCbNodata(d->owner))
				break;
			count = 0;
		}
	}
	d->fault = value == 0;
	return (short)value;
}

static inline void readBits(MpegDecoder *d)
{
	unsigned status;

	writeCommand(IPU_FDEC);
	/*
	 * Sets refreshBits, then polls IPU_CMD until BUSY (bit 63) clears and
	 * stores its bits 31..0 in bitBuffer; an IPU error stops the poll too.
	 * After IPU_POLL_LIMIT polls the no-data callback is called: a zero
	 * result is stored as the window, otherwise the poll starts again.
	 */
	__asm__ volatile(".set push\n.set noreorder\n"
	                 "move $5,$0\n"
	                 "move $2,$0\n"
	                 "li %2,1\n"
	                 "sw %2,%0\n"
	                 ".p2align 3\n1: lw $4,ps2ipu_regs\n"
	                 ".set mips3\n"
	                 "ld $8,0($4)\n"
	                 "dsll32 $2,$8,0\n"
	                 "bgez $8,2f\n"
	                 "dsra32 $2,$2,0\n"
	                 ".set mips2\n"
	                 "lw %2,16($4)\n"
	                 "andi %2,%2,0x4000\n"
	                 "bnez %2,2f\n"
	                 "move %2,$5\n"
	                 "slti %2,%2,5001\n"
	                 "bnez %2,1b\n"
	                 "addiu $5,$5,1\n"
	                 "lw $4,%3\n"
	                 ".set reorder\n"
	                 "jal _dispatchMpegCbNodata\n"
	                 ".set noreorder\n"
	                 "bnez $2,1b\n"
	                 "move $5,$0\n"
	                 "2: sw $2,%1\n"
	                 ".set pop"
	    : "=m"(d->refreshBits), "=m"(d->bitBuffer), "=&r"(status)
	    : "m"(d->owner)
	    : CALL_CLOBBERS);
}

/* Returns the next bits (at most 32) of the bitstream without consuming them. */
unsigned _peepBit(MpegDecoder *d, int bits)
{
	if (d->refreshBits) {
		waitIdle(d);
		readBits(d);
	}
	return d->bitBuffer >> (32 - bits);
}

void _flushBuf(MpegDecoder *d, int bits)
{
	d->refreshBits = 1;
	waitIdle(d);
	sendCommand(d, IPU_FDEC | bits);
}

/* Returns the next bits (at most 32) of the bitstream and consumes them. */
unsigned _nextBit(MpegDecoder *d, int bits)
{
	unsigned value;

	d->refreshBits = 1;
	waitIdle(d);
	readBits(d);
	value = d->bitBuffer >> (32 - bits);
	sendCommand(d, IPU_FDEC | bits);
	return value;
}

void _nextStartCode(MpegDecoder *d)
{
	int skip;

	_waitIpuIdle(d);
	skip = (8 - (ps2ipu_regs[IPU_BP] & 7)) & 7; /* the bits up to the next byte */
	if (skip)
		_flushBuf(d, skip);
	while (_peepBit(d, 24) != START_CODE_PREFIX)
		_flushBuf(d, 8);
}

/* Reads the rest of the slice header; returns its slice_vertical_position_extension, which is never read (0). */
int _sliceB(MpegDecoder *d)
{
	d->quantizerScale = _nextBit(d, 5);
	if (_nextBit(d, 1)) { /* intra_slice_flag */
		_nextBit(d, 1);   /* intra_slice */
		_flushBuf(d, 7);  /* reserved_bits */
		_extrainfo(d);
	}
	return 0;
}

/*
 * Reads the headers up to the next picture; returns its picture_coding_type, 0 at sequence_end_code or -1 when
 * the decoding is ended.
 */
int _nextHeader(MpegDecoder *d)
{
	for (;;) {
		unsigned code;
		_nextStartCode(d);
		code = _nextBit(d, 32);
		if (d->end)
			return -1;
		switch (code) {
		case SEQUENCE_HEADER_CODE:
			_sequenceHeader(d);
			if (d->end)
				return -1;
			break;
		case GROUP_START_CODE:
			_groupOfPicturesHeader(d);
			break;
		case SEQUENCE_END_CODE:
			return 0;
		case PICTURE_START_CODE: {
			sceMpegCbData cb;
			_waitIpuIdle(d);
			cb.type = sceMpegCbTimeStamp;
			cb.payload.ts.pts = -1;
			cb.payload.ts.dts = -1;
			cb.payload.ts.filePos = -1;
			cb.payload.ts.index = 0;
			_dispatchMpegCallback(d->owner, &cb);
			d->pts = cb.payload.ts.pts;
			d->dts = cb.payload.ts.dts;
			d->filePos = cb.payload.ts.filePos;
			d->pictureIndex = cb.payload.ts.index;
			_pictureHeader(d);
			return d->pictureType;
		}
		}
	}
}

void _pictureHeader(MpegDecoder *d)
{
	_nextBit(d, 10); /* temporal_reference */
	d->pictureType = _nextBit(d, 3);
	_nextBit(d, 16); /* vbv_delay */
	if (d->pictureType == P_TYPE || d->pictureType == B_TYPE) {
		d->fullPelForward = _nextBit(d, 1);
		d->rSize[0][0] = d->rSize[0][1] = _nextBit(d, 3) - 1;
	}
	if (d->pictureType == B_TYPE) {
		d->fullPelBackward = _nextBit(d, 1);
		d->rSize[1][0] = d->rSize[1][1] = _nextBit(d, 3) - 1;
	}
	_extrainfo(d);
	_extensionAndUserData(d);
}

void _extensionAndUserData(MpegDecoder *d)
{
	unsigned code;

	_nextStartCode(d);
	while ((code = _peepBit(d, 32)) == EXTENSION_START_CODE || code == USER_DATA_START_CODE) {
		if (code == EXTENSION_START_CODE) {
			unsigned id;
			_flushBuf(d, 32);
			id = _nextBit(d, 4);
			id = id > PICTURE_TEMPORAL_SCALABLE_EXTENSION_ID ? 0 : id;
			extensions[id](d);
			_nextStartCode(d);
		} else {
			_flushBuf(d, 32);
			_nextStartCode(d);
		}
	}
}

void _pictureCodingExtension(MpegDecoder *d)
{
	unsigned value;

	d->rSize[0][0] = _nextBit(d, 4) - 1;
	d->rSize[0][1] = _nextBit(d, 4) - 1;
	d->rSize[1][0] = _nextBit(d, 4) - 1;
	d->rSize[1][1] = _nextBit(d, 4) - 1;
	value = _nextBit(d, 2); /* intra_dc_precision */
	ps2ipu_regs[IPU_CTRL] = (ps2ipu_regs[IPU_CTRL] & ~IPU_CTRL_IDP) | (value << IPU_CTRL_IDP_SHIFT);
	d->pictureStructure = _nextBit(d, 2);
	if (!d->firstField)
		d->firstField = d->pictureStructure;
	d->topFieldFirst = _nextBit(d, 1);
	d->framePredFrameDct = _nextBit(d, 1);
	d->concealmentMotionVectors = _nextBit(d, 1);
	value = _nextBit(d, 1); /* q_scale_type */
	ps2ipu_regs[IPU_CTRL] = (ps2ipu_regs[IPU_CTRL] & ~IPU_CTRL_QST) | (value << IPU_CTRL_QST_SHIFT);
	value = _nextBit(d, 1); /* intra_vlc_format */
	ps2ipu_regs[IPU_CTRL] = (ps2ipu_regs[IPU_CTRL] & ~IPU_CTRL_IVF) | (value << IPU_CTRL_IVF_SHIFT);
	value = _nextBit(d, 1); /* alternate_scan */
	ps2ipu_regs[IPU_CTRL] = (ps2ipu_regs[IPU_CTRL] & ~IPU_CTRL_AS) | (value << IPU_CTRL_AS_SHIFT);
	d->repeatFirstField = _nextBit(d, 1);
	_nextBit(d, 1); /* chroma_420_type */
	d->progressiveFrame = _nextBit(d, 1);
	if (_nextBit(d, 1)) { /* composite_display_flag */
		_nextBit(d, 1);   /* v_axis */
		_nextBit(d, 3);   /* field_sequence */
		_nextBit(d, 1);   /* sub_carrier */
		_nextBit(d, 7);   /* burst_amplitude */
		_nextBit(d, 8);   /* sub_carrier_phase */
	}
}

/* Skips extra_information: bytes each preceded by an extra_bit of 1. */
void _extrainfo(MpegDecoder *d)
{
	while (_nextBit(d, 1))
		_flushBuf(d, 8);
}

void _groupOfPicturesHeader(MpegDecoder *d)
{
	d->brokenLink = 0;
	/* time_code */
	_nextBit(d, 1); /* drop_frame_flag */
	_nextBit(d, 5); /* hours */
	_nextBit(d, 6); /* minutes */
	_nextBit(d, 1); /* marker_bit */
	_nextBit(d, 6); /* seconds */
	_nextBit(d, 6); /* pictures */
	d->closedGop = _nextBit(d, 1);
	d->brokenGop = _nextBit(d, 1);
	_extensionAndUserData(d);
}

void _quantMatrixExtension(MpegDecoder *d)
{
	d->loadIntra = _nextBit(d, 1);
	if (d->loadIntra) {
		_waitIpuIdle(d);
		_sendIpuCommand(d, IPU_SETIQ);
		_waitIpuIdle(d);
	}
	d->loadNonIntra = _nextBit(d, 1);
	if (d->loadNonIntra) {
		_waitIpuIdle(d);
		_sendIpuCommand(d, IPU_SETIQ | IPU_SETIQ_NON_INTRA);
		_waitIpuIdle(d);
	}
	if (_nextBit(d, 1))
		_Error(d, "load_chroma_intra_quantizer_matrix == 1");
	if (_nextBit(d, 1))
		_Error(d, "load_chroma_non_intra_quantizer_matrix == 1");
}

void _pictureDisplayExtension(MpegDecoder *d)
{
	int i, count;

	if (d->progressive) {
		if (d->repeatFirstField)
			count = d->topFieldFirst ? 3 : 2;
		else
			count = 1;
	} else if (d->pictureStructure != FRAME_PICTURE)
		count = 1;
	else
		count = d->repeatFirstField ? 3 : 2;
	for (i = 0; i < count; i++) {
		d->centerX[i] = _nextBit(d, 16);
		_nextBit(d, 1); /* marker_bit */
		d->centerY[i] = _nextBit(d, 16);
		_nextBit(d, 1); /* marker_bit */
	}
}

void _copyrightExtension(MpegDecoder *d)
{
	_nextBit(d, 1);  /* copyright_flag */
	_nextBit(d, 8);  /* copyright_identifier */
	_nextBit(d, 1);  /* original_or_copy */
	_nextBit(d, 7);  /* reserved */
	_nextBit(d, 1);  /* marker_bit */
	_nextBit(d, 20); /* copyright_number_1 */
	_nextBit(d, 1);  /* marker_bit */
	_nextBit(d, 22); /* copyright_number_2 */
	_nextBit(d, 1);  /* marker_bit */
	_nextBit(d, 22); /* copyright_number_3 */
}

int _decPicture(MpegDecoder *d)
{
	MpegRef *ref;
	int result;

	if (d->pictureStructure == FRAME_PICTURE && d->secondField) {
		_Error(d, "odd number of field pictures");
		d->secondField = 0;
	}
	switch (d->pictureStructure) {
	case FRAME_PICTURE:
		ref = d->refs[REFS_FRAME].target;
		break;
	case TOP_FIELD:
		ref = d->refs[TOP_FIELD].target;
		break;
	case BOTTOM_FIELD:
		ref = d->refs[BOTTOM_FIELD].target;
		break;
	default:
		ref = d->refs[REFS_FRAME].target;
		_Error(d, "unknown picture sutructure");
		break;
	}
	result = _pictureData0(d);
	if (result)
		ref->valid = 1;
	return result;
}

/*
 * The fields a frame is shown for, indexed by repeat_first_field, top_field_first, progressive_frame and
 * progressive_sequence (MPEG_FLAG_* bits 8..5).
 */
unsigned _showCount[16] = { 2, 0, 2, 0, 2, 3, 2, 3, 0, 0, 0, 0, 2, 4, 0, 6 };

/* Outputs the picture to show after the one just decoded: the B picture itself, or the previous reference. */
void _outputFrame(MpegDecoder *d, int frame, int display)
{
	if (display) {
		if (d->pictureStructure == FRAME_PICTURE) {
			MpegRef *ref =
			    d->pictureType == B_TYPE ? d->refs[REFS_FRAME].auxiliary : d->refs[REFS_FRAME].forward;
			_dispRefImage(d, ref, frame - 1);
		} else {
			MpegRef *top, *bottom;
			if (d->pictureType == B_TYPE) {
				top = d->refs[TOP_FIELD].auxiliary;
				bottom = d->refs[BOTTOM_FIELD].auxiliary;
			} else {
				top = d->refs[TOP_FIELD].forward;
				bottom = d->refs[BOTTOM_FIELD].forward;
			}
			_dispRefImageField(d, top, bottom, frame - 1);
		}
	}
	if (d->hasPtm == PTM_SET)
		d->hasPtm = PTM_PENDING;
}

/*
 * Chooses the buffer to decode the picture into (for the second field of a frame, the one of the first) and
 * stores the picture parameters in it. Returns 1 when the references it predicts from are valid.
 */
int _updateRefImage(MpegDecoder *d, int second)
{
	MpegRef *ref = 0;
	int threshold = d->pictureStructure == FRAME_PICTURE ? 2 : 4; /* two reference frames */
	int ok = 0;

	if (d->pictureType == B_TYPE) {
		d->refs[REFS_FRAME].target = d->refs[REFS_FRAME].auxiliary;
		d->refs[TOP_FIELD].target = d->refs[TOP_FIELD].auxiliary;
		d->refs[BOTTOM_FIELD].target = d->refs[BOTTOM_FIELD].auxiliary;
		if (d->countI + d->countP >= threshold)
			d->closedGop = d->brokenGop = d->brokenLink = 0;
		if ((d->brokenLink || d->brokenGop) && !d->closedGop) {
			d->refs[REFS_FRAME].forward->valid = 0;
			d->refs[TOP_FIELD].forward->valid = 0;
			d->refs[BOTTOM_FIELD].forward->valid = 0;
		}
		d->brokenGop = d->brokenLink = 0;
		if (d->pictureStructure == FRAME_PICTURE) {
			if ((d->refs[REFS_FRAME].forward->valid == 1 || d->closedGop)
			    && d->refs[REFS_FRAME].backward->valid == 1)
				ok = 1;
		} else if (((d->refs[TOP_FIELD].forward->valid == 1 && d->refs[BOTTOM_FIELD].forward->valid == 1)
		               || d->closedGop)
		    && d->refs[TOP_FIELD].backward->valid == 1 && d->refs[BOTTOM_FIELD].backward->valid == 1)
			ok = 1;
	} else {
		if (!second) {
			MpegRef *older;
			older = d->refs[REFS_FRAME].forward;
			d->refs[REFS_FRAME].forward = d->refs[REFS_FRAME].backward;
			d->refs[REFS_FRAME].backward = older;
			older = d->refs[TOP_FIELD].forward;
			d->refs[TOP_FIELD].forward = d->refs[TOP_FIELD].backward;
			d->refs[TOP_FIELD].backward = older;
			older = d->refs[BOTTOM_FIELD].forward;
			d->refs[BOTTOM_FIELD].forward = d->refs[BOTTOM_FIELD].backward;
			d->refs[BOTTOM_FIELD].backward = older;
		}
		d->refs[REFS_FRAME].target = d->refs[REFS_FRAME].backward;
		d->refs[TOP_FIELD].target = d->refs[TOP_FIELD].backward;
		d->refs[BOTTOM_FIELD].target = d->refs[BOTTOM_FIELD].backward;
		if (d->pictureStructure == FRAME_PICTURE) {
			if (d->pictureType != P_TYPE || d->refs[REFS_FRAME].forward->valid == 1)
				ok = 1;
		} else {
			MpegRef *other =
			    d->pictureStructure == TOP_FIELD ? d->refs[BOTTOM_FIELD].target : d->refs[TOP_FIELD].target;
			if (d->pictureType != P_TYPE || (second && other->valid == 1)
			    || (d->refs[TOP_FIELD].forward->valid == 1 && d->refs[BOTTOM_FIELD].forward->valid == 1))
				ok = 1;
		}
	}
	switch (d->pictureStructure) {
	case TOP_FIELD:
		ref = d->refs[TOP_FIELD].target;
		break;
	case BOTTOM_FIELD:
		ref = d->refs[BOTTOM_FIELD].target;
		break;
	case FRAME_PICTURE:
		ref = d->refs[REFS_FRAME].target;
		break;
	}
	ref->valid = 0;
	ref->pts = d->pts;
	ref->dts = d->dts;
	ref->filePos = d->filePos;
	ref->pictureIndex = d->pictureIndex;
	ref->pictureType = d->pictureType;
	ref->pictureStructure = d->pictureStructure;
	ref->progressive = d->progressive;
	ref->progressiveFrame = d->progressiveFrame;
	ref->topFieldFirst = d->topFieldFirst;
	ref->repeatFirstField = d->repeatFirstField;
	ref->centerX[0] = d->centerX[0];
	ref->centerX[1] = d->centerX[1];
	ref->centerX[2] = d->centerX[2];
	ref->centerY[0] = d->centerY[0];
	ref->centerY[1] = d->centerY[1];
	ref->centerY[2] = d->centerY[2];
	ref->displayHorizontal = d->displayHorizontal;
	ref->displayVertical = d->displayVertical;
	return ok;
}

static int checkImageSize(MpegDecoder *d, MpegRef *ref)
{
	int ok;
	char msg[256];

	if (d->imageHeight)
		ok = d->imageWidth >= ref->width && d->imageHeight >= ref->height;
	else
		ok = d->imageSize >= ref->mbWidth * ref->mbHeight;
	if (!ok) {
		sprintf(msg, "Too small buffer size for %dx%d picture\n", ref->width, ref->height);
		_Error(d, msg);
	}
	return ok;
}

/*
 * Copies the picture in the IPU format to the image, column of macroblocks by column. A field pair given an
 * image height is stored as two fields, the second imageSize half macroblocks after the first.
 */
void _cpr8(MpegDecoder *d, MpegRef *ref)
{
	unsigned char *src = ref->data, *base = d->image;
	int srcPitch, dstPitch, qwc, fields, i, x;

	if (d->pictureStructure == FRAME_PICTURE || !d->imageHeight) {
		srcPitch = ref->mbHeight * MB_BYTES;
		qwc = srcPitch >> QWORD_SHIFT;
		dstPitch = d->imageHeight ? (d->imageHeight >> MB_SHIFT) * MB_BYTES : srcPitch;
		fields = 1;
	} else {
		fields = 2;
		srcPitch = (ref->mbHeight >> 1) * MB_BYTES;
		dstPitch = (d->imageHeight >> MB_SHIFT) * (MB_BYTES / 2);
		qwc = srcPitch >> QWORD_SHIFT;
	}
	for (i = 0; i < fields; i++) {
		unsigned char *dst = base;
		for (x = 0; x < ref->mbWidth; x++) {
			memcpy(dst, src, qwc << QWORD_SHIFT);
			dst += dstPitch;
			src += srcPitch;
		}
		base += d->imageSize * (MB_BYTES / 2);
	}
}

static void outputReady(MpegDecoder *d)
{
	if (d->started != DECODE_OUTPUT) {
		d->started = DECODE_OUTPUT;
		d->firstFrame = d->frame;
	}
	d->outputReady = 1;
}

/*
 * Returns the time stamps, position and MPEG_FLAG_* of the picture. Without a pts, and with a default gap set,
 * the pts follows the last one by the fields it was shown for.
 */
static void pictureInfo(MpegDecoder *d, MpegRef *ref, long long *pts, long long *dts, long long *pos, int *index,
    unsigned long long *flags)
{
	if (d->usePtsGap && ref->pts < 0 && d->lastPts >= 0) {
		int count = d->showCount;
		int correction = (count & 1) * (d->ptsGap & 1) * (d->halfTicks & 1);
		*pts = d->lastPts + (int)((d->ptsGap * count >> 1) + correction);
		if ((count & 1) * (d->ptsGap & 1))
			d->halfTicks++;
	} else
		*pts = ref->pts;
	if (d->hasPtm == PTM_PENDING && d->ptm >= 0) {
		*pts = d->ptm;
		d->ptm = -1;
		d->hasPtm = PTM_NONE;
	}
	*dts = ref->dts;
	*pos = ref->filePos;
	*index = ref->pictureIndex;
	*flags = ((long long)ref->progressive << MPEG_FLAG_PROGRESSIVE_SEQUENCE_SHIFT)
	    | ((long long)ref->progressiveFrame << MPEG_FLAG_PROGRESSIVE_FRAME_SHIFT)
	    | ((long long)ref->topFieldFirst << MPEG_FLAG_TOP_FIELD_FIRST_SHIFT)
	    | ((long long)ref->repeatFirstField << MPEG_FLAG_REPEAT_FIRST_FIELD_SHIFT)
	    | ((long long)ref->pictureStructure << MPEG_FLAG_STRUCTURE_SHIFT) | ref->pictureType;
}

void _dispRefImage(MpegDecoder *d, MpegRef *ref, int frame)
{
	pictureInfo(d, ref, &d->owner->pts, &d->owner->dts, &d->owner->filePos, &d->owner->pictureIndex,
	    &d->owner->pictureFlags);
	d->lastPts = d->owner->pts;
	d->showCount = _showCount[(d->owner->pictureFlags >> MPEG_FLAG_REPEAT_FIRST_FIELD_SHIFT) & 15];
	d->dispWidth = ref->displayHorizontal;
	d->dispHeight = ref->displayVertical;
	d->dispCenterX[0] = ref->centerX[0];
	d->dispCenterX[1] = ref->centerX[1];
	d->dispCenterX[2] = ref->centerX[2];
	d->dispCenterY[0] = ref->centerY[0];
	d->dispCenterY[1] = ref->centerY[1];
	d->dispCenterY[2] = ref->centerY[2];
	if (checkImageSize(d, ref) && ref->valid == 1) {
		if (d->rgb)
			_csc_storeRefImage(d, ref);
		else
			_cpr8(d, ref);
		outputReady(d);
	}
}

/*
 * Outputs a field pair as one frame, the field decoded first giving pts and pictureFlags and the other the next*
 * values.
 */
void _dispRefImageField(MpegDecoder *d, MpegRef *top, MpegRef *bottom, int frame)
{
	unsigned topFirst = 0;
	MpegRef *first, *second;

	if (d->pictureStructure == BOTTOM_FIELD) {
		first = top;
		second = bottom;
		topFirst = MPEG_FLAG_TOP_FIELD_FIRST;
	} else {
		first = bottom;
		second = top;
	}
	pictureInfo(d, first, &d->owner->pts, &d->owner->dts, &d->owner->filePos, &d->owner->pictureIndex,
	    &d->owner->pictureFlags);
	d->lastPts = d->owner->pts;
	d->showCount = 1;
	pictureInfo(d, second, &d->owner->nextPts, &d->owner->nextDts, &d->owner->nextFilePos, &d->owner->nextIndex,
	    &d->owner->nextFlags);
	d->lastPts = d->owner->nextPts;
	d->showCount = 1;
	d->owner->pictureFlags |= topFirst;
	d->owner->nextFlags |= topFirst;
	d->dispWidth = first->displayHorizontal;
	d->dispHeight = first->displayVertical;
	d->dispCenterX[0] = first->centerX[0];
	d->dispCenterX[1] = second->centerX[1];
	d->dispCenterY[0] = first->centerY[0];
	d->dispCenterY[1] = second->centerY[1];
	if (checkImageSize(d, top) && top->valid == 1 && bottom->valid == 1) {
		top->mbHeight <<= 1; /* the top field view covers the whole buffer for the output */
		if (d->rgb)
			_csc_storeRefImage(d, top);
		else
			_cpr8(d, top);
		top->mbHeight >>= 1;
		outputReady(d);
	}
}
