/*
 * Current GS state of the fw framework (frame counter, field flag odev, gs_env)
 * with its getters, and the setup of the framework GS buffers.
 */

#include <linux/ps2/gs.h>
#include "fw.h"
#include "fw_gsenv.h"
#include "fw_pk.h"

int frame;
int odev;
fwGsEnvState gs_env;

int fwGsGetZValue(void)
{
	return gs_env.visZpsm;
}

int fwGsGetFieldFrame(void)
{
	return gs_env.ffMode;
}

void fwGetScreenSize(int *w, int *h)
{
	*w = gs_env.visWidth;
	*h = gs_env.visHeight;
}

/* Field of the frame being drawn (1 = odd) in FRAME mode, 0 in FIELD mode. */
int fwGsGetOddEven(void)
{
	gs_env.multiBuffer = 1;
	if (gs_env.ffMode == FW_FF_FRAME) {
		if (fwHigIsAfterKick())
			return odev == 0;
		return odev;
	}
	return 0;
}

/* As fwGsGetOddEven, without polling the kick state. */
int fwGsGetOddEven_SingleBuffer(void)
{
	gs_env.multiBuffer = 0;
	if (gs_env.ffMode == FW_FF_FRAME)
		return odev;
	return 0;
}

/* Drawing origin offset in 12.4 fixed point, half a line lower on the odd
 * field. The multi-buffer variant polls fwHigIsAfterKick and sets
 * gs_env.multiBuffer afterwards, the single-buffer one clears it. */
void fwGetXYOffset(int *outX, int *outY, int *outOddEven)
{
	int oddEven;

	if (gs_env.ffMode == FW_FF_FRAME) {
		if (fwHigIsAfterKick() != 0)
			oddEven = (unsigned)gs_env.oddEven < 1;
		else
			oddEven = gs_env.oddEven;
	} else {
		oddEven = 0;
	}

	*outX = (gs_env.originX - (gs_env.visWidth >> 1)) << 4;
	*outY = ((gs_env.originY - (gs_env.visHeight >> 1)) << 4) + (oddEven << 3);

	*outOddEven = oddEven;
	gs_env.multiBuffer = 1;
}

void fwGetXYOffset_SingleBuffer(int *outX, int *outY, int *outOddEven)
{
	int oddEven = 0;
	int *p;
	int w, h, x, y;

	if (gs_env.ffMode == FW_FF_FRAME)
		oddEven = gs_env.oddEven;

	p = &gs_env.originX;
	w = p[-2]; /* visWidth */
	x = p[0];
	*outX = (x - (w >> 1)) << 4;

	h = p[-1]; /* visHeight */
	y = p[1];
	*outY = ((y - (h >> 1)) << 4) + (oddEven << 3);

	*outOddEven = oddEven;
	p[3] = 0; /* multiBuffer */
}

void fwGetFBPandZBP(int *fbp, int *fbp2, int *zbp)
{
	*fbp = gs_env.fbp;
	*fbp2 = gs_env.fbp2;
	*zbp = gs_env.zbp;
}

int fwGsGetFrameCounter(void)
{
	return frame;
}

/* Allocates the framework GS buffers for a FW_GSBUF_* layout (640x224 by default):
 * each buffer starts where the previous ones end. FW_GSBUF_1024x768 has no Z buffer
 * (*pZ = -1) and enables dithering instead; *pNone is always -1. pTexLarge (448x320)
 * and pTexSmall (256x192) are off-screen buffers after them. */
int fwGsBufInit(int mode, int *pDraw, int *pDisp, int *pZ, int *pNone, int *pTexLarge, int *pTexSmall)
{
	long long dthe = FW_GS_DIMX;

	switch (mode) {
	case FW_GSBUF_1024x768:
		*pDraw = fwGsSetBufEnv(0, PS2_GS_PSMCT16, 1024, 768, FW_ZTEST_OFF, PS2_GS_PSMZ16, 1);
		*pDisp =
		    fwGsSetBufEnv(fwGsGetBufSize(*pDraw), PS2_GS_PSMCT16, 1024, 768, FW_ZTEST_OFF, PS2_GS_PSMZ16, 1);
		*pZ = -1;
		*pNone = -1;
		*pTexLarge = fwGsSetBufEnv(fwGsGetBufSize(*pDraw) + fwGsGetBufSize(*pDisp), PS2_GS_PSMCT32, 448, 320,
		    FW_ZTEST_OFF, PS2_GS_PSMZ32, 1);
		*pTexSmall = fwGsSetBufEnv(fwGsGetBufSize(*pDraw) + fwGsGetBufSize(*pDisp) + fwGsGetBufSize(*pTexLarge),
		    PS2_GS_PSMCT32, 256, 192, FW_ZTEST_OFF, PS2_GS_PSMZ32, 1);
		fwGsSetDthe(*pDraw, &dthe);
		fwGsSetDthe(*pDisp, &dthe);
		break;
	case FW_GSBUF_640x448:
		*pDraw = fwGsSetBufEnv(0, PS2_GS_PSMCT32, 640, 448, FW_ZTEST_OFF, PS2_GS_PSMZ16, 1);
		*pDisp =
		    fwGsSetBufEnv(fwGsGetBufSize(*pDraw), PS2_GS_PSMCT32, 640, 448, FW_ZTEST_OFF, PS2_GS_PSMZ16, 1);
		*pZ = fwGsSetBufEnv(fwGsGetBufSize(*pDraw) + fwGsGetBufSize(*pDisp), PS2_GS_PSMCT16, 640, 448,
		    PS2_GS_ZGREATER, PS2_GS_PSMZ16S, 1);
		*pNone = -1;
		*pTexLarge = fwGsSetBufEnv(fwGsGetBufSize(*pDraw) + fwGsGetBufSize(*pDisp) + fwGsGetBufSize(*pZ),
		    PS2_GS_PSMCT32, 448, 320, FW_ZTEST_OFF, PS2_GS_PSMZ32, 1);
		*pTexSmall = fwGsSetBufEnv(fwGsGetBufSize(*pDraw) + fwGsGetBufSize(*pDisp) + fwGsGetBufSize(*pZ)
		        + fwGsGetBufSize(*pTexLarge),
		    PS2_GS_PSMCT32, 256, 192, FW_ZTEST_OFF, PS2_GS_PSMZ32, 1);
		fwGsAttachZBuf(*pDraw, *pZ);
		fwGsAttachZBuf(*pDisp, *pZ);
		break;
	case FW_GSBUF_640x224:
	default:
		*pDraw = fwGsSetBufEnv(0, PS2_GS_PSMCT32, 640, 224, FW_ZTEST_OFF, PS2_GS_PSMZ32, 1);
		*pDisp =
		    fwGsSetBufEnv(fwGsGetBufSize(*pDraw), PS2_GS_PSMCT32, 640, 224, FW_ZTEST_OFF, PS2_GS_PSMZ32, 1);
		*pZ = fwGsSetBufEnv(fwGsGetBufSize(*pDraw) + fwGsGetBufSize(*pDisp), PS2_GS_PSMCT32, 640, 224,
		    PS2_GS_ZGREATER, PS2_GS_PSMZ32, 1);
		*pNone = -1;
		*pTexLarge = fwGsSetBufEnv(fwGsGetBufSize(*pDraw) + fwGsGetBufSize(*pDisp) + fwGsGetBufSize(*pZ),
		    PS2_GS_PSMCT32, 448, 320, FW_ZTEST_OFF, PS2_GS_PSMZ32, 1);
		*pTexSmall = fwGsSetBufEnv(fwGsGetBufSize(*pDraw) + fwGsGetBufSize(*pDisp) + fwGsGetBufSize(*pZ)
		        + fwGsGetBufSize(*pTexLarge),
		    PS2_GS_PSMCT32, 256, 192, FW_ZTEST_OFF, PS2_GS_PSMZ32, 1);
		fwGsAttachZBuf(*pDraw, *pZ);
		fwGsAttachZBuf(*pDisp, *pZ);
		break;
	}

	fwGsSetVisibleBufEnv(*pDraw);
	fwGsSetVisibleBufEnv(*pDisp);
	fwGsResetTexStack();
	fwGsResetTransStack();
	fwGsResetClearStack();
	fwGsResetDrawStack();
}
