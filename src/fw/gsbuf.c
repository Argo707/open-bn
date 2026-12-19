/*
 * GS frame buffer setup for the display modes (GsBufInit) and two full-screen
 * sprite effects built on it: defocus (blur by down/up-scaling) and a scaled
 * preview window. The effects build their packets but never send them.
 */

#include <linux/ps2/ee.h>
#include <linux/ps2/gs.h>
#include "fw.h"
#include "gsbuf.h"

/* The sprite packet: DMAtag with VIF DIRECT, then a PACKED GIFtag and one qword
 * for each register. */
#define SPRITE_NREG 6
#define SPRITE_QWC (1 + SPRITE_NREG)
#define SPRITE_GIFTAG PS2_GIFTAG_SET_TOPHALF(1, 1, 0, 0, PS2_GIFTAG_FLG_PACKED, SPRITE_NREG)
#define SPRITE_REGS                                                                                         \
	(PS2_GIFTAG_REGS_PRIM | PS2_GIFTAG_REGS_RGBAQ << 4 | PS2_GIFTAG_REGS_UV << 8 | PS2_GIFTAG_REGS_XYZ2 << 12 \
	    | PS2_GIFTAG_REGS_UV << 16 | PS2_GIFTAG_REGS_XYZ2 << 20)
#define SPRITE_PRIM                                                                                         \
	PS2_GS_SETREG_PRIM(PS2_GS_PRIM_PRIM_SPRITE, PS2_GS_PRIM_IIP_FLAT, PS2_GS_PRIM_TME_ON, PS2_GS_PRIM_FGE_OFF, \
	    PS2_GS_PRIM_ABE_OFF, PS2_GS_PRIM_AA1_OFF, PS2_GS_PRIM_FST_UV, PS2_GS_PRIM_CTXT_CONTEXT1,               \
	    PS2_GS_PRIM_FIX_NOFIXDDA)

/* A sprite packet built by gsOpBuild. */
typedef struct GsOp {
	int qw[1 + SPRITE_QWC][4];
} __attribute__((aligned(16))) GsOp;

int fbuf0;
int fbuf1;
int zbuf0;
int zbuf1;
int tbuf0;
int tbuf1;
int dispbuf; /* unused, but part of the layout */
static GsOp gsOp0, gsOp1, gsOp2, gsOp3, gsOp4;

/* Stores one GS qword, highest word first. */
static __inline__ void gsQwSet(int *p, int w, int z, int y, int x)
{
	p[3] = w;
	p[2] = z;
	p[1] = y;
	p[0] = x;
}

/* Builds in `op` a textured sprite that draws all of `tex` onto `fb`, `scale`
 * times the size of `fb`, at (x, y) from its top-left corner. `offset` moves the
 * vertices by 12/16 pixel (GS coordinates are in 1/16 pixel). */
static void gsOpBuild(int tex, int fb, GsOp *op, int x, int y, float scale, int offset)
{
	int width, height;
	int left, top;
	int gsX, gsY;
	int uMax, vMax;
	int w, h;
	int ofs = offset * 12;

	/* The center of `fb` is at FW_GS_ORIGIN. */
	w = fwGsGetBufWidth(fb);
	gsX = x + FW_GS_ORIGIN;
	left = gsX - (w >> 1);
	h = fwGsGetBufHeight(fb);
	gsY = y + FW_GS_ORIGIN;
	top = gsY - (h >> 1);
	width = (int)(fwGsGetBufWidth(fb) * scale);
	height = (int)(fwGsGetBufHeight(fb) * scale);

	gsQwSet(op->qw[0], PS2_VIF_SET_CODE(SPRITE_QWC, 0, PS2_VIF_DIRECT, 0), 0, 0,
	    DMA_TAG_ID(PS2_DMATAG_RET) | SPRITE_QWC);
	gsQwSet(op->qw[1], 0, SPRITE_REGS, (int)(SPRITE_GIFTAG >> 32), (int)SPRITE_GIFTAG);
	gsQwSet(op->qw[2], 0, 0, 0, (int)SPRITE_PRIM);
	gsQwSet(op->qw[3], 128, 128, 128, 128); /* RGBAQ: texture colors unchanged */
	gsQwSet(op->qw[4], 0, 0, 4, 4);         /* UV: a quarter texel inside the edges */
	gsQwSet(op->qw[5], 0, 0, (top << 4) + ofs, (left << 4) + ofs);
	vMax = (fwGsGetBufHeight(tex) << 4) - 4;
	uMax = (fwGsGetBufWidth(tex) << 4) - 4;
	gsQwSet(op->qw[6], 0, 0, vMax, uMax);
	gsQwSet(op->qw[7], 0, 0, (top << 4) + (height << 4) + ofs, (left << 4) + (width << 4) + ofs);
}

/* Sets `fb` as draw target and `tex` as texture, then restores both. The packet
 * `op` is never sent. */
static void gsOpExec(int tex, int fb, GsOp *op)
{
	fwGsPushDrawEnv(fb);
	fwGsPushTexEnv(tex);
	fwGsPopDrawEnv();
	fwGsPopTexEnv();
}

/* Like fwGsBufInit (fw_gsenv.c), with the handles in the globals above and four
 * modes. Each buffer starts where the previous ones end. */
void GsBufInit(int mode)
{
	long long dthe = FW_GS_DIMX; /* ignored by fwGsSetDthe */

	switch (mode) {
	case GSBUF_1024x768:
		fbuf0 = fwGsSetBufEnv(0, PS2_GS_PSMCT16, 1024, 768, FW_ZTEST_OFF, PS2_GS_PSMZ16, 1);
		fbuf1 = fwGsSetBufEnv(fwGsGetBufSize(fbuf0), PS2_GS_PSMCT16, 1024, 768, FW_ZTEST_OFF, PS2_GS_PSMZ16, 1);
		tbuf0 = fwGsSetBufEnv(fwGsGetBufSize(fbuf0) + fwGsGetBufSize(fbuf1), PS2_GS_PSMCT32, 512, 256,
		    FW_ZTEST_OFF, PS2_GS_PSMZ32, 1);
		tbuf1 = fwGsSetBufEnv(0, PS2_GS_PSMCT32, 1024, 768, FW_ZTEST_OFF, PS2_GS_PSMZ16, 1);
		zbuf0 = -1;
		zbuf1 = -1;
		fwGsSetDthe(fbuf0, &dthe);
		fwGsSetDthe(fbuf1, &dthe);
		fwGsSetVisibleBufEnv(fbuf0);
		fwGsSetVisibleBufEnv(fbuf1);
		break;
	case GSBUF_640x448:
		fbuf0 = fwGsSetBufEnv(0, PS2_GS_PSMCT32, 640, 448, FW_ZTEST_OFF, PS2_GS_PSMZ16, 1);
		fbuf1 = fwGsSetBufEnv(fwGsGetBufSize(fbuf0), PS2_GS_PSMCT32, 640, 448, FW_ZTEST_OFF, PS2_GS_PSMZ16, 1);
		zbuf0 = fwGsSetBufEnv(fwGsGetBufSize(fbuf0) + fwGsGetBufSize(fbuf1), PS2_GS_PSMCT16, 640, 448,
		    PS2_GS_ZGREATER, PS2_GS_PSMZ16S, 1);
		zbuf1 = fwGsSetBufEnv(fwGsGetBufSize(fbuf0) + fwGsGetBufSize(fbuf1), PS2_GS_PSMCT16, 640, 448,
		    FW_ZTEST_OFF, PS2_GS_PSMZ16S, 1);
		fwGsAttachZBuf(fbuf0, zbuf0);
		fwGsAttachZBuf(fbuf1, zbuf0);
		fwGsSetVisibleBufEnv(fbuf0);
		fwGsSetVisibleBufEnv(fbuf1);
		break;
	case GSBUF_896x512:
		fbuf0 = fwGsSetBufEnv(0, PS2_GS_PSMCT32, 896, 512, FW_ZTEST_OFF, PS2_GS_PSMZ16, 1);
		fbuf1 = fwGsSetBufEnv(fwGsGetBufSize(fbuf0), PS2_GS_PSMCT32, 896, 512, FW_ZTEST_OFF, PS2_GS_PSMZ16, 1);
		tbuf0 = fwGsSetBufEnv(fwGsGetBufSize(fbuf0) + fwGsGetBufSize(fbuf1), PS2_GS_PSMCT32, 512, 256,
		    FW_ZTEST_OFF, PS2_GS_PSMZ32, 1);
		tbuf1 = fwGsSetBufEnv(0, PS2_GS_PSMCT32, 1024, 768, FW_ZTEST_OFF, PS2_GS_PSMZ16, 1);
		zbuf0 = -1;
		zbuf1 = -1;
		fwGsSetDthe(fbuf0, &dthe);
		fwGsSetDthe(fbuf1, &dthe);
		fwGsSetVisibleBufEnv(fbuf0);
		fwGsSetVisibleBufEnv(fbuf1);
		fwGsSetCustomDispEnv(fbuf0, 0, PS2_GS_PSMCT32, 896, 512, 64, 128, 2, 1);
		fwGsSetCustomDispEnv(fbuf1, fwGsGetBufSize(fbuf0), PS2_GS_PSMCT32, 896, 512, 64, 128, 2, 1);
		break;
	case GSBUF_640x224:
	default:
		fbuf0 = fwGsSetBufEnv(0, PS2_GS_PSMCT32, 640, 224, FW_ZTEST_OFF, PS2_GS_PSMZ32, 1);
		fbuf1 = fwGsSetBufEnv(fwGsGetBufSize(fbuf0), PS2_GS_PSMCT32, 640, 224, FW_ZTEST_OFF, PS2_GS_PSMZ32, 1);
		zbuf0 = fwGsSetBufEnv(fwGsGetBufSize(fbuf0) + fwGsGetBufSize(fbuf1), PS2_GS_PSMCT16, 640, 224,
		    PS2_GS_ZGREATER, PS2_GS_PSMZ16S, 1);
		zbuf1 = -1;
		tbuf0 = fwGsSetBufEnv(fwGsGetBufSize(fbuf0) + fwGsGetBufSize(fbuf1) + fwGsGetBufSize(zbuf0),
		    PS2_GS_PSMCT16, 128, 128, FW_ZTEST_OFF, PS2_GS_PSMZ16, 1);
		tbuf1 = fwGsSetBufEnv(fwGsGetBufSize(fbuf0) + fwGsGetBufSize(fbuf1) + fwGsGetBufSize(zbuf0)
		        + fwGsGetBufSize(tbuf0),
		    PS2_GS_PSMCT32, 256, 192, FW_ZTEST_OFF, PS2_GS_PSMZ32, 1);
		fwGsAttachZBuf(fbuf0, zbuf0);
		fwGsAttachZBuf(fbuf1, zbuf0);
		fwGsSetVisibleBufEnv(fbuf0);
		fwGsSetVisibleBufEnv(fbuf1);
		break;
	}

	fwGsSetCrtBlendBufEnv(tbuf0);
	fwGsSetVisibleBufEnv(tbuf1);
	fwGsResetTexStack();
	fwGsResetTransStack();
	fwGsResetClearStack();
	fwGsResetDrawStack();
}

void DefocusInit(void)
{
	gsOpBuild(fbuf0, tbuf0, &gsOp0, 0, 0, 1.0f, 0);
	gsOpBuild(tbuf0, fbuf0, &gsOp1, 0, 0, 1.0f, 0);
	gsOpBuild(tbuf0, tbuf1, &gsOp2, 0, 0, 1.0f, 0);
	gsOpBuild(tbuf1, tbuf0, &gsOp3, 0, 0, 1.0f, 0);
}

/* Defocus steps: `target` into tbuf0, `passes` round trips through tbuf1, then
 * tbuf0 back onto `target`. */
void DefocusExec(int target, int passes)
{
	int i;

	gsOpExec(target, tbuf0, &gsOp0);
	for (i = 0; i < passes; i++) {
		gsOpExec(tbuf0, tbuf1, &gsOp2);
		gsOpExec(tbuf1, tbuf0, &gsOp3);
	}
	gsOpExec(tbuf0, target, &gsOp1);
}

void VisualWindowInit(void)
{
	gsOpBuild(tbuf0, fbuf0, &gsOp4, 355, 230, 0.3f, 0);
}

/* Preview steps: `target` into tbuf0, then tbuf0 onto `target` at 0.3 scale, at
 * (355, 230). */
void VisualWindowExec(int target)
{
	gsOpExec(target, tbuf0, &gsOp0);
	gsOpExec(tbuf0, target, &gsOp4);
}
