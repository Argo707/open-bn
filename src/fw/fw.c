/*
 * Core of the fw graphics framework (Sony's "sample program framework" over libgraph): the table of
 * registered GS buffers with their five environments, the environment stacks and packet setters, and
 * the libgraph sceGsSetDef* helpers they call.
 */

#include <string.h>
#include <sys/ioctl.h>
#include <linux/ps2/gs.h>
#include <linux/ps2/dev.h>
#include <linux/ps2/ee.h>
#include "lib/ps2dev_ext.h"
#include "ps2sync.h"
#include "fw.h"
#include "fw_libgraph.h"
#include "fw_gsdev.h"
#include "fw_pk.h"
#include "dmem.h"

/* ---- Framework environments and buffer table ---- */
typedef unsigned long long fwGsReg64;

/* Buffer table: 32 entries for fwGsSetBufEnv, then the draw and disp kick base buffers. */
#define FW_BUF_USER 32
#define FW_BUF_KICK_DRAW 32
#define FW_BUF_KICK_DISP 33
#define FW_BUF_MAX 34
#define FW_BUF_NONE 0xffff  /* no buffer */

#define FW_ENV_STACK_DEPTH 32

/* Debug prints, compiled out. */
#define FW_DPRINTF(args)

/* Buffer width in 64-pixel units (FBW). */
#define FW_GS_FBW(w) ((((w) + 63) >> 6) & 0x3f)

/* First two qwords of an environment packet. The DMAtag is not sent: the
 * packet goes to the DMA chain from `vif` on, with the tag's QWC. */
typedef struct {
	/* 0x00 */ union {
		unsigned int tag;      /* DMAtag: QWC in bits 0-15, ID in bits 28-30 */
		unsigned short qwc;
	} dma;
	/* 0x04 */ unsigned int dmaAddr;
	/* 0x08 */ unsigned int tagVif[2];
	/* 0x10 */ unsigned int vif[4];  /* NOP, NOP, FLUSH, DIRECT */
} fwGsPacketHead;  /* size = 0x20 */

/* Draw environment: the eight registers of sceGsSetDefDrawEnv and DIMX. */
struct fwGsDrawPacket {
	/* 0x00 */ fwGsPacketHead head;
	/* 0x20 */ sceGsGifTag giftag;
	/* 0x30 */ ps2_gs_drawenv1 draw;
	/* 0xB0 */ fwGsReg64 dimx;      /* dither matrix */
	/* 0xB8 */ fwGsReg64 dimxAddr;
};  /* size = 0xC0 */

/* Clear environment: the six registers of sceGsSetDefClear. */
struct fwGsClearPacket {
	/* 0x00 */ fwGsPacketHead head;
	/* 0x20 */ sceGsGifTag giftag;
	/* 0x30 */ ps2_gs_clear clear;
};  /* size = 0x90 */

/* Texture environment: TEST, the alpha registers and the texture registers. */
struct fwGsTexPacket {
	/* 0x00 */ fwGsPacketHead head;
	/* 0x20 */ unsigned int giftag[4];
	/* 0x30 */ fwGsReg64 test;
	/* 0x38 */ fwGsReg64 testAddr;
	/* 0x40 */ ps2_gs_alphaenv alpha;
	/* 0x80 */ ps2_gs_texenv tex;
};  /* size = 0xC0 */

/* Host-to-GS transfer: the LoadImage registers, then a DMAtag ref to the
 * pixel data and a DMAtag ret. */
struct fwGsTransPacket {
	/* 0x00 */ fwGsPacketHead head;
	/* 0x20 */ sceGsLoadImage1 load;
	/* 0x80 */ unsigned int imageTag[4];  /* tag, pixel data address, VIF NOP x2 */
	/* 0x90 */ unsigned int imageVif[4];  /* NOP, NOP, NOP, DIRECT */
	/* 0xA0 */ unsigned int retTag[4];
};  /* size = 0xB0 */

/* Display environment (the crtBlend environment of a buffer), sent register
 * by register through the GS driver. */
struct sceGsDispEnv {
	/* 0x00 */ fwGsReg64 pmode;
	/* 0x08 */ fwGsReg64 smode2;
	/* 0x10 */ fwGsReg64 dispfb;
	/* 0x18 */ fwGsReg64 display;
	/* 0x20 */ fwGsReg64 bgcolor;
};  /* size = 0x28 */

/* Environment stack (trans/draw/clear/tex): count, handles and environment pointers. */
typedef struct {
	unsigned int count;
	int handle[FW_ENV_STACK_DEPTH];
	fwGsPacketHead *env[FW_ENV_STACK_DEPTH] __attribute__((aligned(16)));
} fwGsEnvStack;

/* Registered buffers, indexed by handle. */
typedef struct {
	/* 0x00 */ fwGsDrawPacket *drawEnv;
	/* 0x04 */ fwGsClearPacket *clearEnv;
	/* 0x08 */ fwGsTexPacket *texEnv;
	/* 0x0C */ sceGsDispEnv *crtBlendEnv;
	/* 0x10 */ fwGsTransPacket *transEnv;
	/* 0x14 */ short addr;   /* frame buffer base pointer */
	/* 0x16 */ short zaddr;  /* Z buffer base pointer, never set */
	/* 0x18 */ short size;   /* GS pages of the frame buffer */
	/* 0x1A */ short zsize;  /* GS pages of the Z buffer */
	/* 0x1C */ short psm;
	/* 0x1E */ short zpsm;
	/* 0x20 */ short width;
	/* 0x22 */ short height;
	/* 0x24 */ short ztest;
	/* 0x26 */ short clear;  /* nonzero: the clear packet draws a full-buffer clear */
} fwGsBufEnvEntry;  /* size = 0x28 */

/* Register list of fwGsPutDispEnvCB: 4 {value, register} pairs and their
 * header for PS2IOC_SGSSREG_VB. */
static struct ps2_gssreg g_fwGsCBPacket[4];
static struct ps2_gssreg_vb g_fwGsCBHeader;
/* One flag per table entry; the kick base entries are registered by fwGsInitBufEnv. */
static int g_fwGsBufEnvAlloc[FW_BUF_MAX];
/* The five environment pools carved out of one DMem block by fwGsInitBufEnv. */
static fwGsDrawPacket *g_fwGsDrawPool;
static fwGsClearPacket *g_fwGsClearPool;
static fwGsTexPacket *g_fwGsTexPool;
static sceGsDispEnv *g_fwGsDispPool;
static fwGsTransPacket *g_fwGsTransPool;
static fwGsBufEnvEntry g_fwGsBufEnv[FW_BUF_MAX];
static fwGsEnvStack g_fwGsDrawStack;
static fwGsEnvStack g_fwGsClearStack;
static fwGsEnvStack g_fwGsTexStack;
static fwGsEnvStack g_fwGsTransStack;

/* Offsets of the pools in their block, which ends 16 bytes after the last pool. */
#define FW_CLEAR_POOL (FW_BUF_MAX * sizeof(fwGsDrawPacket))
#define FW_TEX_POOL (FW_CLEAR_POOL + FW_BUF_MAX * sizeof(fwGsClearPacket))
#define FW_TRANS_POOL (FW_TEX_POOL + FW_BUF_MAX * sizeof(fwGsTexPacket))
#define FW_DISP_POOL (FW_TRANS_POOL + FW_BUF_MAX * sizeof(fwGsTransPacket))
#define FW_POOL_BLOCK (FW_DISP_POOL + FW_BUF_MAX * sizeof(sceGsDispEnv) + 16)

/* Environments copied as words by fwGsSetKickBase{Draw,Disp}Buf. */
typedef struct {
	int w[sizeof(fwGsDrawPacket) / 4];
} fwGsBlkDraw;
typedef struct {
	int w[sizeof(fwGsClearPacket) / 4];
} fwGsBlkClear;
typedef struct {
	int w[sizeof(sceGsDispEnv) / 4];
} fwGsBlkBlend;
typedef struct {
	int w[sizeof(fwGsTransPacket) / 4];
} fwGsBlkTrans;

/* Qwords of an environment packet after its DMAtag, and after its VIF codes (sent by DIRECT). */
#define FW_TAG_QWC(type) (sizeof(type) / 16 - 1)
#define FW_DIRECT_QWC(type) (sizeof(type) / 16 - 2)

/* DISPLAY1/2: picture start (dx in VCKs, dy in lines), magnifications - 1, size - 1 (dw in VCKs). */
#define FW_GS_DISPLAY(dx, dy, magh, magv, dw, dh) \
	(((long long)(magh) << 23) | ((long long)(magv) << 27) | ((long long)(dh) << 44) | ((long long)(dx) & 0xfff) \
	    | ((long long)((dy) & 0xfff) << 12) | ((long long)(dw) << 32))

/* DISPFB1/2: base pointer, width in 64-pixel units and format of the displayed buffer. */
#define FW_GS_DISPFB(fbp, fbw, psm) (((long long)(psm) << 15) | ((long long)(fbw) << 9) | (long long)(fbp))

/* SMODE2: interlace and field/frame mode. */
#define FW_GS_SMODE2(inter, ffmd) ((inter) | ((ffmd) << 1))

/* DISPLAY per video mode: picture start (DX in VCKs, DY in lines) and display width in VCKs. The
 * NTSC and PAL DY are the interlaced ones, halved without interlace. */
#define FW_SD_DW 2560  /* NTSC and PAL */
#define FW_NTSC_DX 636
#define FW_NTSC_DY 50
#define FW_PAL_DX 656
#define FW_PAL_DY 72
#define FW_VESA3B_DX 580
#define FW_VESA3B_DY 34
#define FW_VESA3B_DW 2048
#define FW_DTV720P_DX 302
#define FW_DTV720P_DY 24
#define FW_DTV720P_DW 1280

static int fwGs_setBufEnvImpl(int idx, int addr, short psm, short w, short h, short ztest, short zpsm, short clear);
static int fwGs_putSreg(int reg, long long value);

/* Clears the allocation flags, carves the five environment pools out of one DMem block and registers
 * the kick base buffers. */
int fwGsInitBufEnv(void)
{
	int i;
	char *p;

	for (i = FW_BUF_USER - 1; i >= 0; i--)
		g_fwGsBufEnvAlloc[i] = 0;

	p = DMemAlloc(FW_POOL_BLOCK);
	g_fwGsClearPool = (fwGsClearPacket *)(p + FW_CLEAR_POOL);
	g_fwGsTexPool = (fwGsTexPacket *)(p + FW_TEX_POOL);
	g_fwGsDrawPool = (fwGsDrawPacket *)p;
	g_fwGsTransPool = (fwGsTransPacket *)(p + FW_TRANS_POOL);
	g_fwGsDispPool = (sceGsDispEnv *)(p + FW_DISP_POOL);

	fwGs_setBufEnvImpl(FW_BUF_KICK_DISP, 0, PS2_GS_PSMCT32, 256, 256, FW_ZTEST_OFF, PS2_GS_PSMZ16S & 0xf, 1);
	fwGs_setBufEnvImpl(FW_BUF_KICK_DRAW, 0, PS2_GS_PSMCT32, 256, 256, FW_ZTEST_OFF, PS2_GS_PSMZ16S & 0xf, 1);
}

/* Frees the environment pools, clears the buffer table and the allocation flags
 * and resets the four environment stacks. Always returns 0. */
int fwGsReleaseBufEnv(void)
{
	int i;

	DMemFree(g_fwGsDrawPool);
	memset(g_fwGsBufEnv, 0, sizeof(g_fwGsBufEnv));

	for (i = FW_BUF_USER - 1; i >= 0; i--)
		g_fwGsBufEnvAlloc[i] = 0;

	fwGsResetTexStack();
	fwGsResetTransStack();
	fwGsResetClearStack();
	fwGsResetDrawStack();
	return 0;
}

/* Writes one GS special register (PS2_GSSREG_*) through the GS driver. */
static int fwGs_putSreg(int reg, long long value)
{
	struct ps2_gssreg arg;

	arg.val = value;
	arg.reg = reg;
	return ioctl(g_fd_gs, PS2IOC_SGSSREG, &arg);
}

/* Sends PMODE, DISPFB2, DISPLAY2 and BGCOLOR from the crtBlend environment of the buffer, if it has
 * one. */
void fwGsPutDispEnv(int handle)
{
	sceGsDispEnv *env;

	if (g_fwGsBufEnv[handle].crtBlendEnv) {
		env = g_fwGsBufEnv[handle].crtBlendEnv;
		fwGs_putSreg(PS2_GSSREG_PMODE, env->pmode);
		env = g_fwGsBufEnv[handle].crtBlendEnv;
		fwGs_putSreg(PS2_GSSREG_DISPFB2, env->dispfb);
		env = g_fwGsBufEnv[handle].crtBlendEnv;
		fwGs_putSreg(PS2_GSSREG_DISPLAY2, env->display);
		env = g_fwGsBufEnv[handle].crtBlendEnv;
		fwGs_putSreg(PS2_GSSREG_BGCOLOR, env->bgcolor);
	}
}

/* Sends PMODE with read circuit 1 on (EN1), DISPFB1, DISPLAY1 and BGCOLOR from the crtBlend
 * environment of the buffer, if it has one. */
void fwGsPutCrtBlendEnv(int handle)
{
	sceGsDispEnv *env = g_fwGsBufEnv[handle].crtBlendEnv;

	if (env) {
		fwGs_putSreg(PS2_GSSREG_PMODE, env->pmode | 1);
		env = g_fwGsBufEnv[handle].crtBlendEnv;
		fwGs_putSreg(PS2_GSSREG_DISPFB1, env->dispfb);
		env = g_fwGsBufEnv[handle].crtBlendEnv;
		fwGs_putSreg(PS2_GSSREG_DISPLAY1, env->display);
		env = g_fwGsBufEnv[handle].crtBlendEnv;
		fwGs_putSreg(PS2_GSSREG_BGCOLOR, env->bgcolor);
	}
}

/* Same registers as fwGsPutDispEnv, sent in one ioctl for the next vertical blank. */
void fwGsPutDispEnvCB(int handle)
{
	sceGsDispEnv *env = g_fwGsBufEnv[handle].crtBlendEnv;

	if (env) {
		g_fwGsCBPacket[0].val = env->pmode;
		g_fwGsCBPacket[0].reg = PS2_GSSREG_PMODE;
		g_fwGsCBPacket[1].val = env->dispfb;
		g_fwGsCBPacket[1].reg = PS2_GSSREG_DISPFB2;
		g_fwGsCBPacket[2].val = env->display;
		g_fwGsCBPacket[2].reg = PS2_GSSREG_DISPLAY2;
		g_fwGsCBPacket[3].val = env->bgcolor;
		g_fwGsCBPacket[3].reg = PS2_GSSREG_BGCOLOR;
		g_fwGsCBHeader.num = 4;
		g_fwGsCBHeader.data = g_fwGsCBPacket;
		ioctl(g_fd_gs, PS2IOC_SGSSREG_VB, &g_fwGsCBHeader);
	}
}

/* Reads the buffer back from the GS into host memory at `buf` (rounded up to
 * 16). Returns -1 if the driver transferred more than the buffer size (w*h*4
 * bytes). */
int _fwGsStoreImage(int handle, int buf)
{
	struct ps2_image img;
	fwGsBufEnvEntry *e;
	short w, h;
	int ret;

	img.ptr = (void *)((buf + 15) >> 4 << 4);
	e = g_fwGsBufEnv + handle;
	img.fbp = e->addr << 5;
	w = e->width;
	img.fbw = FW_GS_FBW(w);
	img.psm = e->psm;
	img.x = 0;
	img.y = 0;
	h = e->height;
	img.w = w;
	img.h = h;
	ret = ps2_gs_store_image(&img);
	return (w * h * 4 < ret) ? -1 : ret;
}

/* The last three arguments are unused. In frame mode the half-pixel offset of the field being drawn is
 * applied to the buffer draw environment and stored in gs_env.oddEven; otherwise oddEven is cleared. */
void fwGsSetHalfOffset(int handle, int unused1, int unused2, int unused3)
{
	int flag;
	fwGsDrawPacket *env;

	if (gs_env.ffMode == FW_FF_FRAME) {
		if (fwPkCheckBufMode() == 0) {
			flag = odev;
		} else {
			flag = (unsigned)odev < 1;
		}
		env = g_fwGsBufEnv[handle].drawEnv;
		gs_env.oddEven = flag;
		ps2_gs_set_half_offset((ps2_gs_drawenv1 *)&env->draw, flag);
	} else {
		gs_env.oddEven = 0;
	}
}

/* Makes `handle` the draw / disp kick base buffer: copies its five environments and its fields into
 * the kick base entry. Only the first sizeof(fwGsClearPacket) bytes of the texture environment are
 * copied, without TEX1_1, TEX0_1 and CLAMP_1. */
int fwGsSetKickBaseDrawBuf(int handle)
{
	if (handle == FW_BUF_KICK_DRAW)
		return -1;

	*(fwGsBlkDraw *)g_fwGsBufEnv[FW_BUF_KICK_DRAW].drawEnv = *(fwGsBlkDraw *)g_fwGsBufEnv[handle].drawEnv;
	*(fwGsBlkClear *)g_fwGsBufEnv[FW_BUF_KICK_DRAW].clearEnv = *(fwGsBlkClear *)g_fwGsBufEnv[handle].clearEnv;
	*(fwGsBlkBlend *)g_fwGsBufEnv[FW_BUF_KICK_DRAW].crtBlendEnv = *(fwGsBlkBlend *)g_fwGsBufEnv[handle].crtBlendEnv;
	*(fwGsBlkClear *)g_fwGsBufEnv[FW_BUF_KICK_DRAW].texEnv = *(fwGsBlkClear *)g_fwGsBufEnv[handle].texEnv;
	*(fwGsBlkTrans *)g_fwGsBufEnv[FW_BUF_KICK_DRAW].transEnv = *(fwGsBlkTrans *)g_fwGsBufEnv[handle].transEnv;

	g_fwGsBufEnv[FW_BUF_KICK_DRAW].addr = g_fwGsBufEnv[handle].addr;
	g_fwGsBufEnv[FW_BUF_KICK_DRAW].zaddr = g_fwGsBufEnv[handle].zaddr;
	g_fwGsBufEnv[FW_BUF_KICK_DRAW].size = g_fwGsBufEnv[handle].size;
	g_fwGsBufEnv[FW_BUF_KICK_DRAW].zsize = g_fwGsBufEnv[handle].zsize;
	g_fwGsBufEnv[FW_BUF_KICK_DRAW].psm = g_fwGsBufEnv[handle].psm;
	g_fwGsBufEnv[FW_BUF_KICK_DRAW].zpsm = g_fwGsBufEnv[handle].zpsm;
	g_fwGsBufEnv[FW_BUF_KICK_DRAW].width = g_fwGsBufEnv[handle].width;
	g_fwGsBufEnv[FW_BUF_KICK_DRAW].height = g_fwGsBufEnv[handle].height;
	g_fwGsBufEnv[FW_BUF_KICK_DRAW].ztest = g_fwGsBufEnv[handle].ztest;
	g_fwGsBufEnv[FW_BUF_KICK_DRAW].clear = g_fwGsBufEnv[handle].clear;
	return handle;
}

int fwGsSetKickBaseDispBuf(int handle)
{
	if (handle == FW_BUF_KICK_DISP)
		return -1;

	*(fwGsBlkDraw *)g_fwGsBufEnv[FW_BUF_KICK_DISP].drawEnv = *(fwGsBlkDraw *)g_fwGsBufEnv[handle].drawEnv;
	*(fwGsBlkClear *)g_fwGsBufEnv[FW_BUF_KICK_DISP].clearEnv = *(fwGsBlkClear *)g_fwGsBufEnv[handle].clearEnv;
	*(fwGsBlkBlend *)g_fwGsBufEnv[FW_BUF_KICK_DISP].crtBlendEnv = *(fwGsBlkBlend *)g_fwGsBufEnv[handle].crtBlendEnv;
	*(fwGsBlkClear *)g_fwGsBufEnv[FW_BUF_KICK_DISP].texEnv = *(fwGsBlkClear *)g_fwGsBufEnv[handle].texEnv;
	*(fwGsBlkTrans *)g_fwGsBufEnv[FW_BUF_KICK_DISP].transEnv = *(fwGsBlkTrans *)g_fwGsBufEnv[handle].transEnv;

	g_fwGsBufEnv[FW_BUF_KICK_DISP].addr = g_fwGsBufEnv[handle].addr;
	g_fwGsBufEnv[FW_BUF_KICK_DISP].zaddr = g_fwGsBufEnv[handle].zaddr;
	g_fwGsBufEnv[FW_BUF_KICK_DISP].size = g_fwGsBufEnv[handle].size;
	g_fwGsBufEnv[FW_BUF_KICK_DISP].zsize = g_fwGsBufEnv[handle].zsize;
	g_fwGsBufEnv[FW_BUF_KICK_DISP].psm = g_fwGsBufEnv[handle].psm;
	g_fwGsBufEnv[FW_BUF_KICK_DISP].zpsm = g_fwGsBufEnv[handle].zpsm;
	g_fwGsBufEnv[FW_BUF_KICK_DISP].width = g_fwGsBufEnv[handle].width;
	g_fwGsBufEnv[FW_BUF_KICK_DISP].height = g_fwGsBufEnv[handle].height;
	g_fwGsBufEnv[FW_BUF_KICK_DISP].ztest = g_fwGsBufEnv[handle].ztest;
	g_fwGsBufEnv[FW_BUF_KICK_DISP].clear = g_fwGsBufEnv[handle].clear;
	return handle;
}

/* Fixed handles of the kick base buffers. */
int fwGsGetKickBaseDrawBuf(void)
{
	return FW_BUF_KICK_DRAW;
}

int fwGsGetKickBaseDispBuf(void)
{
	return FW_BUF_KICK_DISP;
}

/* Copies FRAME / ZBUF of the draw environment of the current buffer to `out`. */
int fwGsGetValueFRAME(void *out)
{
	int disp, draw, idx;
	fwGsDrawPacket *env;

	if (fwGsCheckRegDBuf(&disp, &draw) == 1)
		idx = draw;
	else
		idx = disp;

	env = g_fwGsBufEnv[idx].drawEnv;
	*(long long *)out = *(long long *)&env->draw.frame1;
	return 1;
}

int fwGsGetValueZBUF(void *out)
{
	int disp, draw, idx;
	fwGsDrawPacket *env;

	if (fwGsCheckRegDBuf(&disp, &draw) == 1)
		idx = draw;
	else
		idx = disp;

	env = g_fwGsBufEnv[idx].drawEnv;
	*(long long *)out = *(long long *)&env->draw.zbuf1;
	return 1;
}

/* GS pages taken by a w x h buffer in format psm (pages of 64 lines when bit 1
 * of psm is set, else 32); same as sceGszbufaddr but returning int. */
int _getBufSize(int psm, short w, short h)
{
	int wpages = (w + 63) / 64;
	int hpages;

	if (psm & 2)
		hpages = (h + 63) / 64;
	else
		hpages = (h + 31) / 32;

	return wpages * hpages;
}

/* Sets the address of the pixel data sent by the buffer trans environment. */
void fwGsSetTransData(int handle, int value)
{
	fwGsTransPacket *e = g_fwGsBufEnv[handle].transEnv;

	e->imageTag[1] = value;
}

/* Builds a host-to-GS image transfer packet in `env`. The size in qwords
 * depends on psm; above 32767 qwords nothing is written. The GS part comes from
 * sceGsSetDefLoadImage, then the DMA tags and VIF codes around it are written
 * from the NLOOP counts of its two GIFtags. */
void fwGsSetTransEnv(fwGsTransPacket *env, short tbp, short bw, short psm, short x, short y, short w, short h)
{
	int qwc = 0;

	switch (psm) {
	case PS2_GS_PSMCT32:
	case PS2_GS_PSMZ32:
		qwc = (w * h) >> 2;
		break;
	case PS2_GS_PSMCT24:
	case PS2_GS_PSMZ24:
		qwc = (w * h * 3) >> 4;
		break;
	case PS2_GS_PSMCT16:
	case PS2_GS_PSMCT16S:
	case PS2_GS_PSMZ16:
	case PS2_GS_PSMZ16S:
		qwc = (w * h) >> 3;
		break;
	case PS2_GS_PSMT8:
	case PS2_GS_PSMT8H:
		qwc = (w * h) >> 4;
		break;
	case PS2_GS_PSMT4:
	case PS2_GS_PSMT4HL:
	case PS2_GS_PSMT4HH:
		qwc = (w * h) >> 5;
		break;
	}

	if (qwc > 32767)
		return;

	sceGsSetDefLoadImage(&env->load, tbp << 5, bw / 64, psm, x, y, w, h);

	/* DMAtag cnt (qwc of the first A+D packet + 3) */
	qwc = env->load.giftag0.NLOOP;
	env->head.dma.tag = (qwc + 3) | DMA_TAG_ID(PS2_DMATAG_CNT);
	env->head.tagVif[1] = 0;
	env->head.tagVif[0] = 0;
	env->head.dmaAddr = 0;
	env->head.vif[1] = 0;
	env->head.vif[0] = 0;
	env->head.vif[2] = PS2_VIF_SET_CODE(0, 0, PS2_VIF_FLUSH, 0);
	env->head.vif[3] = PS2_VIF_SET_CODE(qwc + 2, 0, PS2_VIF_DIRECT, 0);
	/* DMAtag ref to the pixels (qwc = NLOOP of the IMAGE GIFtag + 1) */
	qwc = env->load.giftag1.NLOOP;
	env->imageTag[0] = (qwc + 1) | DMA_TAG_ID(PS2_DMATAG_REF);
	env->imageTag[3] = 0;
	env->imageTag[2] = 0;
	env->imageTag[1] = 0;
	env->imageVif[2] = 0;
	env->imageVif[1] = 0;
	env->imageVif[0] = 0;
	env->imageVif[3] = PS2_VIF_SET_CODE(qwc, 0, PS2_VIF_DIRECT, 0);
	/* DMAtag ret */
	env->retTag[0] = DMA_TAG_ID(PS2_DMATAG_RET);
	env->retTag[3] = 0;
	env->retTag[2] = 0;
	env->retTag[1] = 0;
}

void fwGsSetCustomDrawEnv(int handle, int fbp, short psm, short w, short h, short ztest, short zpsm)
{
	fwGsDrawPacket *env = g_fwGsBufEnv[handle].drawEnv;

	fwGsSetDrawEnv(env, fbp, psm, w, h, ztest, zpsm);
}

/* Builds a draw environment packet: sceGsSetDefDrawEnv, then FRAME_1, ZBUF_1 (ZBP = fbp + 2 * buffer
 * size) and TEST_1 are rewritten and DIMX added. */
void fwGsSetDrawEnv(fwGsDrawPacket *env, int fbp, short psm, short w, short h, short ztest, short zpsm)
{
	int nloop = sizeof(ps2_gs_drawenv1) / 16 + 1;  /* A+D registers: those of sceGsSetDefDrawEnv and DIMX */
	int size = _getBufSize(psm, w, h);

	sceGsSetDefDrawEnv(&env->draw, psm, w, h, ztest, zpsm);

	*(fwGsReg64 *)&env->draw.frame1 = PS2_GS_SETREG_FRAME((unsigned)(fbp & 0x1ff), FW_GS_FBW(w), psm & 0xf, 0);
	*(fwGsReg64 *)&env->draw.zbuf1 =
	    PS2_GS_SETREG_ZBUF((unsigned)(fbp + 2 * size), zpsm & 0xf, PS2_GS_ZBUF_ZMSK_MASK);
	*(fwGsReg64 *)&env->draw.test1 =
	    PS2_GS_SETREG_TEST(0, 0, 0, 0, 0, 0, PS2_GS_TEST_ZTE_OFF, PS2_GS_TEST_ZTST_ALWAYS);
	SCEGS_CLEAR_TAG(&env->giftag);
	env->giftag.NREG = 1;
	env->giftag.REGS0 = PS2_GIFTAG_REGS_AD;
	env->head.vif[2] = PS2_VIF_SET_CODE(0, 0, PS2_VIF_FLUSH, 0);
	env->head.tagVif[1] = 0;
	env->head.tagVif[0] = 0;
	env->head.dmaAddr = 0;
	env->head.vif[1] = 0;
	env->head.vif[0] = 0;
	env->head.dma.tag = DMA_TAG_ID(PS2_DMATAG_RET) | FW_TAG_QWC(fwGsDrawPacket);
	env->head.vif[3] = PS2_VIF_SET_CODE(FW_DIRECT_QWC(fwGsDrawPacket), 0, PS2_VIF_DIRECT, 0);
	env->giftag.NLOOP = nloop;
	env->giftag.EOP = 1;
	env->dimxAddr = PS2_GS_DIMX;
	env->dimx = FW_GS_DIMX;
}

void fwGsSetCustomClearEnv(int handle, short unused, short w, short h, short ztest, short clear)
{
	fwGsClearPacket *env = g_fwGsBufEnv[handle].clearEnv;

	fwGsSetClearEnv(env, unused, w, h, ztest, clear);
}

/* Builds a clear packet: DMAtag ret, VIF FLUSH/DIRECT, an A+D GIFtag, then the ps2_gs_clear.
 * TEST_1 and RGBAQ are rewritten after sceGsSetDefClear. */
void fwGsSetClearEnv(fwGsClearPacket *env, int unused, short w, short h, short ztest, short clear)
{
	if (clear != 0) {
		int x = FW_GS_ORIGIN - (w >> 1);
		int y = FW_GS_ORIGIN - (h >> 1);
		sceGsSetDefClear(&env->clear, ztest, x, y, w, h, 0, 0, 0, 0, 0);
	}

	*(fwGsReg64 *)&env->clear.testb =
	    PS2_GS_SETREG_TEST(0, 0, 0, 0, 0, 0, PS2_GS_TEST_ZTE_OFF, PS2_GS_TEST_ZTST_ALWAYS);
	SCEGS_CLEAR_TAG(&env->giftag);
	env->giftag.NLOOP = sizeof(ps2_gs_clear) / 16;
	env->giftag.EOP = 1;
	env->giftag.NREG = 1;
	env->giftag.REGS0 = PS2_GIFTAG_REGS_AD;
	*(fwGsReg64 *)&env->clear.rgbaq = PS2_GS_SETREG_RGBAQ(0, 0, 0, 0x80, 0x3f800000);
	env->head.tagVif[1] = 0;
	env->head.tagVif[0] = 0;
	env->head.dmaAddr = 0;
	env->head.dma.tag = DMA_TAG_ID(PS2_DMATAG_RET) | FW_TAG_QWC(fwGsClearPacket);
	env->head.vif[3] = PS2_VIF_SET_CODE(FW_DIRECT_QWC(fwGsClearPacket), 0, PS2_VIF_DIRECT, 0);
	env->head.vif[2] = PS2_VIF_SET_CODE(0, 0, PS2_VIF_FLUSH, 0);
	env->head.vif[1] = 0;
	env->head.vif[0] = 0;
}

void fwGsSetCustomTexEnv(int handle, int tbp, short psm, short w, short h, short ztest)
{
	fwGsTexPacket *env = g_fwGsBufEnv[handle].texEnv;

	fwGsSetTexEnv(env, tbp, psm, w, h, ztest);
}

/* Builds a texture environment packet: the texture registers for w and h rounded up to powers of two,
 * the alpha registers and TEST. */
void fwGsSetTexEnv(fwGsTexPacket *env, int tbp, short psm, short w, short h, short ztest)
{
	int lw = 0, lh = 0;
	int nw = 1, nh = 1;

	while (nw < w) {
		nw <<= 1;
		lw++;
	}
	while (nh < h) {
		nh <<= 1;
		lh++;
	}

	sceGsSetDefTexEnv(&env->tex, 1, tbp << 5, w / 64, psm, lw, lh, 0, 0, 0, 0, 1);

	env->giftag[3] = 0;
	env->giftag[0] = 9 | (1 << PS2_GIFTAG_EOP_THOFFSET);  /* NLOOP 9 registers, EOP */
	env->giftag[1] = 1 << (PS2_GIFTAG_NREG_THOFFSET - 32); /* NREG 1 */
	env->giftag[2] = PS2_GIFTAG_REGS_AD;

	sceGsSetDefAlphaEnv(&env->alpha, 0);

	*(fwGsReg64 *)&env->alpha.alpha1 = PS2_GS_SETREG_ALPHA(PS2_GS_ALPHA_A_CS, PS2_GS_ALPHA_B_CD, PS2_GS_ALPHA_C_AS,
	    PS2_GS_ALPHA_D_CD, 0);  /* redundant as written */
	env->test = ztest != FW_ZTEST_OFF
	    ? PS2_GS_SETREG_TEST(0, 0, 0, 0, 0, 0, PS2_GS_TEST_ZTE_ON, ztest & 3)
	    : PS2_GS_SETREG_TEST(0, 0, 0, 0, 0, 0, PS2_GS_TEST_ZTE_OFF, PS2_GS_TEST_ZTST_ALWAYS);
	*(int *)&env->testAddr = PS2_GS_TEST_1;
	env->head.tagVif[1] = 0;
	env->head.tagVif[0] = 0;
	env->head.dmaAddr = 0;
	env->head.dma.tag = DMA_TAG_ID(PS2_DMATAG_RET) | FW_TAG_QWC(fwGsTexPacket);
	env->head.vif[3] = PS2_VIF_SET_CODE(FW_DIRECT_QWC(fwGsTexPacket), 0, PS2_VIF_DIRECT, 0);
	env->head.vif[2] = PS2_VIF_SET_CODE(0, 0, PS2_VIF_FLUSH, 0);
	env->head.vif[1] = 0;
	env->head.vif[0] = 0;
}

/* Sets the crtBlend environment of the buffer with fwGsSetDispEnv, then DISPLAY with the
 * magnifications magh/magv (1-based, MAGH limited to the display width of the mode). */
void fwGsSetCustomDispEnv(int handle, int fbp, short psm, int w, int h, int dx, int dy, int magh, int magv)
{
	int mh, mv, vt, dwt;

	fwGsSetDispEnv(g_fwGsBufEnv[handle].crtBlendEnv, fbp, psm, w, h);
	mh = magh < 1 ? 0 : magh - 1;
	mv = magv < 1 ? 0 : magv - 1;

	if (gs_env.videoMode == SCE_GS_NTSC) {
		if (FW_SD_DW < mh * w + w)
			mh = (w + FW_SD_DW - 1) / w - 1;
		vt = mv * h + h;
		dwt = w * (mh + 1);
		if (gs_env.interlace == 1)
			g_fwGsBufEnv[handle].crtBlendEnv->display =
			    FW_GS_DISPLAY((long long)(dx * (mh + 1)) + FW_NTSC_DX, dy + FW_NTSC_DY, mh, mv, dwt - 1,
			        (gs_env.ffMode ? vt * 2 : vt) - 1);
		else
			g_fwGsBufEnv[handle].crtBlendEnv->display = FW_GS_DISPLAY(
			    (long long)(dx * (mh + 1)) + FW_NTSC_DX, dy + FW_NTSC_DY / 2, mh, mv, dwt - 1, vt - 1);
	} else if (gs_env.videoMode == SCE_GS_PAL) {
		if (FW_SD_DW < mh * w + w)
			mh = (w + FW_SD_DW - 1) / w - 1;
		vt = mv * h + h;
		dwt = w * (mh + 1);
		if (gs_env.interlace == 1)
			g_fwGsBufEnv[handle].crtBlendEnv->display =
			    FW_GS_DISPLAY((long long)(dx * (mh + 1)) + FW_PAL_DX, dy + FW_PAL_DY, mh, mv, dwt - 1,
			        (gs_env.ffMode ? vt * 2 : vt) - 1);
		else /* DX scaled by the magnification that fills the line, not by mh + 1 */
			g_fwGsBufEnv[handle].crtBlendEnv->display =
			    FW_GS_DISPLAY((long long)(dx * ((dwt + FW_SD_DW - 1) / dwt)) + FW_PAL_DX,
			        dy + FW_PAL_DY / 2, mh, mv, dwt - 1, vt - 1);
	} else if (gs_env.videoMode == SCE_GS_VESA3B) {
		if (FW_VESA3B_DW < mh * w + w)
			mh = (w + FW_VESA3B_DW - 1) / w - 1;
		vt = h * (mv + 1);
		dwt = w * (mh + 1);
		g_fwGsBufEnv[handle].crtBlendEnv->display = FW_GS_DISPLAY((long long)(dx * (mh + 1)) + FW_VESA3B_DX,
		    dy * (mv + 1) + FW_VESA3B_DY, mh, mv, dwt - 1, vt - 1);
	} else if (gs_env.videoMode == SCE_GS_DTV720P) {
		if (FW_DTV720P_DW < mh * w + w)
			mh = (w + FW_DTV720P_DW - 1) / w - 1;
		vt = h * (mv + 1);
		dwt = w * (mh + 1);
		g_fwGsBufEnv[handle].crtBlendEnv->display = FW_GS_DISPLAY((long long)(dx * (mh + 1)) + FW_DTV720P_DX,
		    dy * (mv + 1) + FW_DTV720P_DY, mh, mv, dwt - 1, vt - 1);
	}
}

/* Fills a display environment with sceGsSetDefDispEnv (sceGsSetDefDispEnvV for the VESA and DTV
 * modes), then sets FBP, FBW and PSM of DISPFB. */
void fwGsSetDispEnv(sceGsDispEnv *env, int fbp, short psm, short w, short h)
{
	if (gs_env.videoMode >= SCE_GS_VESA1A)
		sceGsSetDefDispEnvV(env, psm, w, h, 0, 0);
	else
		sceGsSetDefDispEnv(env, psm, w, h, 0, 0);

	env->dispfb = FW_GS_DISPFB(fbp & 0x1ff, FW_GS_FBW(w), psm & 0xf);
}

int fwGsGetBufWidth(int bufId)
{
	fwGsBufEnvEntry *p;

	if (bufId == FW_BUF_NONE)
		return -1;
	p = g_fwGsBufEnv + bufId;
	return p->width;
}

int fwGsGetBufHeight(int bufId)
{
	fwGsBufEnvEntry *p;

	if (bufId == FW_BUF_NONE)
		return -1;
	p = g_fwGsBufEnv + bufId;
	return p->height;
}

int fwGsGetBufAddr(int bufId)
{
	fwGsBufEnvEntry *p;

	if (bufId == FW_BUF_NONE)
		return -1;
	p = g_fwGsBufEnv + bufId;
	return p->addr;
}

/* Allocates slot `idx`, fills its fields and sets up its five GS environments
 * from the pools. */
static int fwGs_setBufEnvImpl(int idx, int addr, short psm, short w, short h, short ztest, short zpsm, short clear)
{
	fwGsBufEnvEntry *p;

	p = g_fwGsBufEnv + idx;
	g_fwGsBufEnvAlloc[idx] = 1;
	p->addr = addr;
	p->psm = psm;
	p->zpsm = zpsm;
	p->width = w;
	p->height = h;
	p->size = _getBufSize(psm, w, h);
	p->zsize = _getBufSize(zpsm, w, h);
	p->ztest = ztest;
	p->clear = clear;
	p->clearEnv = &g_fwGsClearPool[idx];
	p->transEnv = &g_fwGsTransPool[idx];
	p->crtBlendEnv = &g_fwGsDispPool[idx];
	p->drawEnv = &g_fwGsDrawPool[idx];
	p->texEnv = &g_fwGsTexPool[idx];
	fwGsSetDrawEnv(p->drawEnv, addr, psm, w, h, ztest, zpsm);
	fwGsSetClearEnv(p->clearEnv, psm, w, h, ztest, clear);
	fwGsSetTexEnv(p->texEnv, addr, psm, w, h, ztest);
	fwGsSetTransEnv(p->transEnv, addr, w, psm, 0, 0, w, h);
	return idx;
}

/* Registers a buffer in the first free entry; -1 if the table is full. */
int fwGsSetBufEnv(int addr, short psm, short w, short h, short ztest, short zpsm, short clear)
{
	int idx = 0;

	if (g_fwGsBufEnvAlloc[0] == 1) {
		do {
			if (idx >= FW_BUF_USER)
				return -1;
			idx++;
		} while (g_fwGsBufEnvAlloc[idx] == 1);
	}
	return fwGs_setBufEnvImpl(idx, addr, psm, w, h, ztest, zpsm, clear);
}

void fwGsDelBufEnv(int handle)
{
	g_fwGsBufEnvAlloc[handle] = 0;
}

/* Makes `handle` the visible buffer: points its crtBlend environment into the display pool, fills it
 * and copies psm, Z psm, ztest, width and height into gs_env. */
void fwGsSetVisibleBufEnv(int handle)
{
	fwGsBufEnvEntry *e;

	g_fwGsBufEnv[handle].crtBlendEnv = &g_fwGsDispPool[handle];

	e = g_fwGsBufEnv + handle;
	fwGsSetDispEnv(g_fwGsBufEnv[handle].crtBlendEnv, e->addr, e->psm, e->width, e->height);

	gs_env.visPsm = e->psm;
	gs_env.visZpsm = e->zpsm;
	gs_env.visZtest = e->ztest;
	gs_env.visWidth = e->width;
	gs_env.visHeight = e->height;
}

/* Sets DISPLAY of the buffer crtBlend environment for a w x h picture shown from a dw x dh area of the
 * buffer (the whole buffer when out of range). Returns -1 for an unknown video mode; DTV 720P
 * writes nothing. */
int fwGsSetCrtBlendDisplay(int handle, int dx, int dy, int w, int h, int dw, int dh)
{
	sceGsDispEnv *p = g_fwGsBufEnv[handle].crtBlendEnv;

	if (dw <= 0 || g_fwGsBufEnv[handle].width < dw)
		dw = g_fwGsBufEnv[handle].width;
	if (dh <= 0 || g_fwGsBufEnv[handle].height < dh)
		dh = g_fwGsBufEnv[handle].height;
	w = 0 < w ? w : 1;
	h = 0 < h ? h : 1;

	if (gs_env.videoMode == SCE_GS_NTSC) {
		if (gs_env.interlace == 1)
			p->display = FW_GS_DISPLAY((long long)(dx * ((w + FW_SD_DW - 1) / w)) + FW_NTSC_DX,
			    dy + FW_NTSC_DY, (w + FW_SD_DW - 1) / dw - 1, h / dh - 1, (w + FW_SD_DW - 1) / w * w - 1,
			    (gs_env.ffMode ? h * 2 : h) - 1);
		else
			p->display =
			    FW_GS_DISPLAY((long long)(dx * ((w + FW_SD_DW - 1) / w)) + FW_NTSC_DX, dy + FW_NTSC_DY / 2,
			        (w + FW_SD_DW - 1) / dw - 1, h / dh - 1, (w + FW_SD_DW - 1) / w * w - 1, h - 1);
	} else if (gs_env.videoMode == SCE_GS_PAL) {
		if (gs_env.interlace == 1)
			p->display = FW_GS_DISPLAY((long long)(dx * ((w + FW_SD_DW - 1) / w)) + FW_PAL_DX,
			    dy + FW_PAL_DY, (w + FW_SD_DW - 1) / dw - 1, h / dh - 1, (w + FW_SD_DW - 1) / w * w - 1,
			    (gs_env.ffMode ? h * 2 : h) - 1);
		else
			p->display =
			    FW_GS_DISPLAY((long long)(dx * ((w + FW_SD_DW - 1) / w)) + FW_PAL_DX, dy + FW_PAL_DY / 2,
			        (w + FW_SD_DW - 1) / dw - 1, h / dh - 1, (w + FW_SD_DW - 1) / w * w - 1, h - 1);
	} else if (gs_env.videoMode == SCE_GS_VESA3B) {
		int dwt = w * 2;
		p->display = FW_GS_DISPLAY((long long)(dx * 2) + FW_VESA3B_DX, dy + FW_VESA3B_DY,
		    (0 < dwt / dw ? dwt / dw : 1) - 1, (0 < h / dh ? h / dh : 1) - 1, dwt - 1, h - 1);
	} else if (gs_env.videoMode != SCE_GS_DTV720P) {
		return -1;
	}

	return 0;
}

/* SLBG (PMODE bit 7) from flag, and BGCOLOR. */
void fwGsSetCrtBlendBgColor(int handle, int color, int flag)
{
	unsigned int bit = (flag & 1) << 7;

	g_fwGsBufEnv[handle].crtBlendEnv->pmode &= ~0x80ULL;
	g_fwGsBufEnv[handle].crtBlendEnv->pmode |= bit;
	g_fwGsBufEnv[handle].crtBlendEnv->bgcolor = (unsigned int)(color & 0x00ffffff);
}

/* ALP (bits 8-15) and MMOD (bit 5) of PMODE in the crtBlend environment. */
void fwGsSetCrtBlendAlpha(int handle, int alpha, int flag)
{
	g_fwGsBufEnv[handle].crtBlendEnv->pmode &= ~0xff20ULL;
	g_fwGsBufEnv[handle].crtBlendEnv->pmode |= (unsigned int)(((alpha & 0xff) << 8) | ((flag & 1) << 5));
}

/* Points crtBlendEnv into the display pool, sets PMODE and DISPFB, and DISPLAY to the whole buffer. */
void fwGsSetCrtBlendBufEnv(int handle)
{
	fwGsBufEnvEntry *e;
	sceGsDispEnv *env;

	g_fwGsBufEnv[handle].crtBlendEnv = &g_fwGsDispPool[handle];
	env = g_fwGsBufEnv[handle].crtBlendEnv;
	env->pmode = 0xff23;  /* both read circuits, MMOD, ALP 255 */

	e = g_fwGsBufEnv + handle;
	g_fwGsBufEnv[handle].crtBlendEnv->dispfb =
	    (long long)e->addr | ((long long)(short)(e->width / 64) << 9) | ((long long)e->psm << 15);

	fwGsSetCrtBlendDisplay(handle, 0, 0, e->width, e->height, e->width, e->height);
}

/* Pushes the buffer environment and appends its packet to the DMA chain. Returns the previous handle,
 * or -1. */
int fwGsPushTransEnv(int handle)
{
	unsigned int c = g_fwGsTransStack.count;

	if (c >= FW_ENV_STACK_DEPTH)
		goto fail;
	g_fwGsTransStack.handle[c] = handle;
	if (handle != FW_BUF_NONE) {
		fwGsPacketHead *env = &g_fwGsBufEnv[handle].transEnv->head;
		g_fwGsTransStack.env[g_fwGsTransStack.count++] = env;
		fwPkAddDmaChain_withRef(env->vif, env->dma.qwc);
	} else {
		g_fwGsTransStack.env[g_fwGsTransStack.count++] = 0;
	}
	{
		unsigned int e = g_fwGsTransStack.count;
		if (e < 2) {
fail:
			return -1;
		}
		return g_fwGsTransStack.handle[e - 2];
	}
}

/* Pops the buffer environment and appends its packet to the DMA chain. Returns the popped handle,
 * FW_BUF_NONE for an empty slot, -1 on underflow. */
int fwGsPopTransEnv(void)
{
	fwGsEnvStack *s = &g_fwGsTransStack;
	fwGsPacketHead *env;

	if (s->count == 0)
		return -1;
	s->count = s->count - 1;
	env = s->env[s->count];
	if (env) {
		fwPkAddDmaChain_withRef(env->vif, env->dma.tag); /* the whole tag, not its QWC as in the push */
		return s->handle[s->count];
	}
	return FW_BUF_NONE;
}

void fwGsResetTransStack(void)
{
	g_fwGsTransStack.count = 0;
}

/* The draw environment also copies the buffer width/height into gs_env. */
int fwGsPushDrawEnv(int handle)
{
	unsigned int c = g_fwGsDrawStack.count;

	if (c >= FW_ENV_STACK_DEPTH)
		goto fail;
	g_fwGsDrawStack.handle[c] = handle;
	if (handle != FW_BUF_NONE) {
		fwGsBufEnvEntry *e = &g_fwGsBufEnv[handle];
		fwGsPacketHead *env = &e->drawEnv->head;
		g_fwGsDrawStack.env[g_fwGsDrawStack.count++] = env;
		fwPkAddDmaChain_withRef(env->vif, env->dma.qwc);
		gs_env.visWidth = e->width;
		gs_env.visHeight = e->height;
	} else {
		g_fwGsDrawStack.env[g_fwGsDrawStack.count++] = 0;
	}
	{
		unsigned int e2 = g_fwGsDrawStack.count;
		if (e2 < 2) {
fail:
			return -1;
		}
		return g_fwGsDrawStack.handle[e2 - 2];
	}
}

int fwGsPopDrawEnv(void)
{
	fwGsEnvStack *s = &g_fwGsDrawStack;
	fwGsPacketHead *env;
	int handle;
	int *o;
	fwGsBufEnvEntry *e;

	if (s->count == 0)
		return -1;
	s->count = s->count - 1;
	env = s->env[s->count];
	if (env) {
		fwPkAddDmaChain_withRef(env->vif, env->dma.tag); /* the whole tag, not its QWC as in the push */
		handle = s->handle[s->count];
		o = &gs_env.visWidth;
		e = g_fwGsBufEnv + handle;
		o[0] = e->width;
		o[1] = e->height;
		return handle;
	}
	return FW_BUF_NONE;
}

void fwGsResetDrawStack(void)
{
	g_fwGsDrawStack.count = 0;
}

int fwGsPushClearBuf(int handle)
{
	unsigned int c = g_fwGsClearStack.count;

	if (c >= FW_ENV_STACK_DEPTH)
		goto fail;
	g_fwGsClearStack.handle[c] = handle;
	if (handle != FW_BUF_NONE) {
		fwGsPacketHead *env = &g_fwGsBufEnv[handle].clearEnv->head;
		g_fwGsClearStack.env[g_fwGsClearStack.count++] = env;
		fwPkAddDmaChain_withRef(env->vif, env->dma.qwc);
	} else {
		g_fwGsClearStack.env[g_fwGsClearStack.count++] = 0;
	}
	{
		unsigned int e = g_fwGsClearStack.count;
		if (e < 2) {
fail:
			return -1;
		}
		return g_fwGsClearStack.handle[e - 2];
	}
}

int fwGsPopClearBuf(void)
{
	fwGsEnvStack *s = &g_fwGsClearStack;
	fwGsPacketHead *env;

	if (s->count == 0)
		return -1;
	s->count = s->count - 1;
	env = s->env[s->count];
	if (env) {
		fwPkAddDmaChain_withRef(env->vif, env->dma.tag); /* the whole tag, not its QWC as in the push */
		return s->handle[s->count];
	}
	return FW_BUF_NONE;
}

void fwGsResetClearStack(void)
{
	g_fwGsClearStack.count = 0;
}

int fwGsPushTexEnv(int handle)
{
	unsigned int c = g_fwGsTexStack.count;

	if (c >= FW_ENV_STACK_DEPTH)
		goto fail;
	g_fwGsTexStack.handle[c] = handle;
	if (handle != FW_BUF_NONE) {
		fwGsPacketHead *env = &g_fwGsBufEnv[handle].texEnv->head;
		g_fwGsTexStack.env[g_fwGsTexStack.count++] = env;
		fwPkAddDmaChain_withRef(env->vif, env->dma.qwc);
	} else {
		g_fwGsTexStack.env[g_fwGsTexStack.count++] = 0;
	}
	{
		unsigned int e = g_fwGsTexStack.count;
		if (e < 2) {
fail:
			return -1;
		}
		return g_fwGsTexStack.handle[e - 2];
	}
}

int fwGsPopTexEnv(void)
{
	fwGsEnvStack *s = &g_fwGsTexStack;
	fwGsPacketHead *env;

	if (s->count == 0)
		return -1;
	s->count = s->count - 1;
	env = s->env[s->count];
	if (env) {
		fwPkAddDmaChain_withRef(env->vif, env->dma.tag); /* the whole tag, not its QWC as in the push */
		return s->handle[s->count];
	}
	return FW_BUF_NONE;
}

void fwGsResetTexStack(void)
{
	g_fwGsTexStack.count = 0;
}

/* Attaches the Z buffer of entry `zhandle` to the draw and clear environments of `handle`, if both
 * buffers have the same size (width and height compared as one word). */
void fwGsAttachZBuf(int handle, int zhandle)
{
	fwGsBufEnvEntry *d = &g_fwGsBufEnv[handle];
	fwGsBufEnvEntry *z = &g_fwGsBufEnv[zhandle];

	if (*(int *)&d->width != *(int *)&z->width)
		return;

	if (z->ztest == FW_ZTEST_OFF)
		*(fwGsReg64 *)&d->drawEnv->draw.zbuf1 =
		    PS2_GS_SETREG_ZBUF(z->addr, z->zpsm & 0xf, PS2_GS_ZBUF_ZMSK_MASK);
	else
		*(fwGsReg64 *)&d->drawEnv->draw.zbuf1 =
		    PS2_GS_SETREG_ZBUF(z->addr, z->zpsm & 0xf, PS2_GS_ZBUF_ZMSK_NOMASK);

	if (z->ztest != FW_ZTEST_OFF)
		*(fwGsReg64 *)&d->drawEnv->draw.test1 =
		    PS2_GS_SETREG_TEST(0, 0, 0, 0, 0, 0, PS2_GS_TEST_ZTE_ON, z->ztest & 3);
	else
		*(fwGsReg64 *)&d->drawEnv->draw.test1 =
		    PS2_GS_SETREG_TEST(0, 0, 0, 0, 0, 0, PS2_GS_TEST_ZTE_OFF, PS2_GS_TEST_ZTST_ALWAYS);

	if (z->ztest != FW_ZTEST_OFF)
		*(fwGsReg64 *)&d->clearEnv->clear.testb =
		    PS2_GS_SETREG_TEST(0, 0, 0, 0, 0, 0, PS2_GS_TEST_ZTE_ON, z->ztest & 3);
	else
		*(fwGsReg64 *)&d->clearEnv->clear.testb =
		    PS2_GS_SETREG_TEST(0, 0, 0, 0, 0, 0, PS2_GS_TEST_ZTE_OFF, PS2_GS_TEST_ZTST_ALWAYS);

	PS2_DMA_SYNC();
}

/* Prints the environments of the buffer (debug prints, compiled out). */
void fwGsDumpBufEnv(int handle)
{
	int i;
	sceGsDispEnv *env;

	for (i = 0; i < 11; i++)
		FW_DPRINTF(("draw %d\n", i));
	for (i = 0; i < 9; i++)
		FW_DPRINTF(("clear %d\n", i));
	for (i = 0; i < 12; i++)
		FW_DPRINTF(("tex %d\n", i));
	for (i = 0; i < 8; i++)
		FW_DPRINTF(("trans %d\n", i));

	env = g_fwGsBufEnv[handle].crtBlendEnv;
	if (env) {
		for (i = 0; i < 5; i++)
			FW_DPRINTF(("disp %d\n", i));
	}
}

/* GS pages of the frame buffer, or 0 for a free entry. */
int fwGsGetBufSize(int handle)
{
	fwGsBufEnvEntry *p;

	if (!g_fwGsBufEnvAlloc[handle])
		return 0;
	p = g_fwGsBufEnv + handle;
	return p->size;
}

/* Enables dithering in the DTHE register of the buffer draw environment. `tmpl` is not used. */
void fwGsSetDthe(int handle, long long *tmpl)
{
	fwGsBufEnvEntry *p = g_fwGsBufEnv + handle;
	int *reg = (int *)&p->drawEnv->draw.dthe;

	*reg = *reg | 1;
}

/* ==== libgraph sceGsSetDef* ==== */

/* LoadImage packet: GIFtag (A+D, NLOOP 4) + BITBLTBUF + TRXPOS + TRXREG +
 * TRXDIR + GIFtag (IMAGE, NLOOP = qwords of pixel data for psm). */
int sceGsSetDefLoadImage(sceGsLoadImage1 *p, short fbp, short fbw, short psm, short x, short y, short w, short h)
{
	int n = 0;

	switch (psm) {
	case PS2_GS_PSMCT32:
	case PS2_GS_PSMZ32:
		n = (w * h) >> 2;
		break;
	case PS2_GS_PSMCT24:
	case PS2_GS_PSMZ24:
		n = (w * h * 3) >> 4;
		break;
	case PS2_GS_PSMCT16:
	case PS2_GS_PSMCT16S:
	case PS2_GS_PSMZ16:
	case PS2_GS_PSMZ16S:
		n = (w * h) >> 3;
		break;
	case PS2_GS_PSMT8:
	case PS2_GS_PSMT8H:
		n = (w * h) >> 4;
		break;
	case PS2_GS_PSMT4:
	case PS2_GS_PSMT4HL:
	case PS2_GS_PSMT4HH:
		n = (w * h) >> 5;
		break;
	}

	if (n > 32767)
		return 0;

	SCEGS_CLEAR_TAG(&p->giftag0);
	p->giftag0.NLOOP = 4;
	p->giftag0.NREG = 1;
	p->giftag0.REGS0 = PS2_GIFTAG_REGS_AD;

	*(__u64 *)&p->bitbltbuf = PS2_GS_SETREG_BITBLTBUF(0, 0, 0, fbp, fbw, psm);
	p->bitbltbufaddr = PS2_GS_BITBLTBUF;

	*(__u64 *)&p->trxpos = PS2_GS_SETREG_TRXPOS(0, 0, x, y, 0);
	p->trxposaddr = PS2_GS_TRXPOS;

	*(__u64 *)&p->trxreg = PS2_GS_SETREG_TRXREG(w, h);
	p->trxregaddr = PS2_GS_TRXREG;

	p->trxdiraddr = PS2_GS_TRXDIR;
	*(__u64 *)&p->trxdir = PS2_GS_SETREG_TRXDIR(PS2_GS_TRXDIR_HOST_TO_LOCAL);

	SCEGS_CLEAR_TAG(&p->giftag1);
	p->giftag1.NLOOP = n;
	p->giftag1.EOP = 1;
	p->giftag1.FLG = PS2_GIFTAG_FLG_IMAGE;

	PS2_DMA_SYNC();
	return sizeof(sceGsLoadImage1) / 16;
}

short sceGszbufaddr(int psm, short w, short h)
{
	int wpages = (w + 63) / 64;
	int hpages;

	if (psm & 2)
		hpages = (h + 63) / 64;
	else
		hpages = (h + 31) / 32;

	return (short)(wpages * hpages);
}

/* Draw environment: FRAME_1, ZBUF_1, XYOFFSET_1, SCISSOR_1, PRMODECONT,
 * COLCLAMP, DTHE, TEST_1 (as ps2_gs_set_drawenv of libps2dev). */
int sceGsSetDefDrawEnv(ps2_gs_drawenv1 *draw, short psm, short w, short h, short ztest, short zpsm)
{
	draw->frame1addr = PS2_GS_FRAME_1;
	*(__u64 *)&draw->frame1 = PS2_GS_SETREG_FRAME(0, FW_GS_FBW(w), psm & 0xf, 0);

	draw->zbuf1addr = PS2_GS_ZBUF_1;
	if (ztest == FW_ZTEST_OFF)
		*(__u64 *)&draw->zbuf1 =
		    PS2_GS_SETREG_ZBUF(sceGszbufaddr(psm, w, h), zpsm & 0xf, PS2_GS_ZBUF_ZMSK_MASK);
	else
		*(__u64 *)&draw->zbuf1 =
		    PS2_GS_SETREG_ZBUF(sceGszbufaddr(psm, w, h), zpsm & 0xf, PS2_GS_ZBUF_ZMSK_NOMASK);

	draw->xyoffset1addr = PS2_GS_XYOFFSET_1;
	*(__u64 *)&draw->xyoffset1 = PS2_GS_SETREG_XYOFFSET((FW_GS_ORIGIN - (__u64)(short)(w >> 1)) << 4,
	    (FW_GS_ORIGIN - (__u64)(short)(h >> 1)) << 4);

	draw->scissor1addr = PS2_GS_SCISSOR_1;
	*(__u64 *)&draw->scissor1 = PS2_GS_SETREG_SCISSOR(0, w - 1, 0, h - 1);

	draw->prmodecontaddr = PS2_GS_PRMODECONT;
	draw->prmodecont.AC = PS2_GS_PRMODECONT_REFPRIM;

	draw->colclampaddr = PS2_GS_COLCLAMP;
	draw->colclamp.CLAMP = PS2_GS_COLCLAMP_CLAMP;

	draw->dtheaddr = PS2_GS_DTHE;
	if (psm & 0x2)
		draw->dthe.DTHE = PS2_GS_DTHE_ON;
	else
		draw->dthe.DTHE = PS2_GS_DTHE_OFF;

	draw->test1addr = PS2_GS_TEST_1;
	if (ztest != FW_ZTEST_OFF)
		*(__u64 *)&draw->test1 = PS2_GS_SETREG_TEST(0, 0, 0, 0, 0, 0, PS2_GS_TEST_ZTE_ON, ztest & 3);
	else
		*(__u64 *)&draw->test1 =
		    PS2_GS_SETREG_TEST(0, 0, 0, 0, 0, 0, PS2_GS_TEST_ZTE_ON, PS2_GS_TEST_ZTST_ALWAYS);

	PS2_DMA_SYNC();
	return sizeof(ps2_gs_drawenv1) / 16;
}

/* Clear packet: TEST_1, PRIM, RGBAQ, two XYZ2 and TEST_1, a full-screen sprite
 * that clears the frame and Z buffers (as ps2_gs_set_clear of libps2dev). */
int sceGsSetDefClear(ps2_gs_clear *cp, short ztest, short x, short y, short w, short h, unsigned char r,
    unsigned char g, unsigned char b, unsigned char a, __u32 z)
{
	cp->testaaddr = PS2_GS_TEST_1;
	*(__u64 *)&cp->testa = PS2_GS_SETREG_TEST(0, 0, 0, 0, 0, 0, PS2_GS_TEST_ZTE_ON, PS2_GS_TEST_ZTST_ALWAYS);

	*(__u64 *)&cp->prim = PS2_GS_SETREG_PRIM(PS2_GS_PRIM_PRIM_SPRITE, 0, 0, 0, 0, 0, 0, 0, 0);
	cp->primaddr = PS2_GS_PRIM;

	*(__u64 *)&cp->rgbaq = PS2_GS_SETREG_RGBAQ(r, g, b, a, 0x3f800000);
	cp->rgbaqaddr = PS2_GS_RGBAQ;

	*(__u64 *)&cp->xyz2a = PS2_GS_SETREG_XYZ(x << 4, y << 4, z);
	cp->xyz2aaddr = PS2_GS_XYZ2;

	*(__u64 *)&cp->xyz2b = PS2_GS_SETREG_XYZ((x + w) << 4, (y + h) << 4, z);
	cp->xyz2baddr = PS2_GS_XYZ2;

	cp->testbaddr = PS2_GS_TEST_1;
	if (ztest != FW_ZTEST_OFF)
		*(__u64 *)&cp->testb =
		    PS2_GS_SETREG_TEST(PS2_GS_TEST_ATE_OFF, PS2_GS_TEST_ATST_NEVER, 0, PS2_GS_TEST_AFAIL_KEEP,
		        PS2_GS_TEST_DATE_OFF, PS2_GS_TEST_DATM_PASS0, PS2_GS_TEST_ZTE_ON, ztest & 3);
	else
		*(__u64 *)&cp->testb =
		    PS2_GS_SETREG_TEST(PS2_GS_TEST_ATE_OFF, PS2_GS_TEST_ATST_NEVER, 0, PS2_GS_TEST_AFAIL_KEEP,
		        PS2_GS_TEST_DATE_OFF, PS2_GS_TEST_DATM_PASS0, PS2_GS_TEST_ZTE_ON, PS2_GS_TEST_ZTST_ALWAYS);

	PS2_DMA_SYNC();
	return sizeof(ps2_gs_clear) / 16;
}

/* Texture environment: TEXFLUSH, TEX1_1, TEX0_1, CLAMP_1 (as
 * ps2_gs_set_texenv of libps2dev). */
int sceGsSetDefTexEnv(ps2_gs_texenv *tp, short flush, short tbp0, short tbw, short psm, short w2, short h2, short tfx,
    short cbp, short cpsm, short cld, short filter)
{
	if (flush)
		tp->texflushaddr = PS2_GS_TEXFLUSH;
	else
		tp->texflushaddr = PS2_GS_NOP;
	*(__u64 *)&tp->texflush = 0;

	tp->tex01addr = PS2_GS_TEX0_1;
	*(__u64 *)&tp->tex01 = PS2_GS_SETREG_TEX0(tbp0, tbw, psm, w2, h2, PS2_GS_TEX_TCC_RGBA, tfx, cbp, cpsm,
	    PS2_GS_TEX_CSM_CSM1, 0, cld);

	tp->tex11addr = PS2_GS_TEX1_1;
	*(__u64 *)&tp->tex11 =
	    PS2_GS_SETREG_TEX1(PS2_GS_TEX1_LCM_CALC, 0, filter & 1, filter, PS2_GS_TEX1_MTBA_NOAUTO, 0, 0);

	tp->clamp1addr = PS2_GS_CLAMP_1;
	*(__u64 *)&tp->clamp1 = PS2_GS_SETREG_CLAMP(PS2_GS_CLAMP_CLAMP, PS2_GS_CLAMP_CLAMP, 0, 0, 0, 0);

	PS2_DMA_SYNC();
	return sizeof(ps2_gs_texenv) / 16;
}

/* Alpha environment: ALPHA_1, PABE, TEXA, FBA_1 (as ps2_gs_set_alphaenv of
 * libps2dev). */
int sceGsSetDefAlphaEnv(ps2_gs_alphaenv *ap, short pabe)
{
	ap->alpha1addr = PS2_GS_ALPHA_1;
	*(__u64 *)&ap->alpha1 =
	    PS2_GS_SETREG_ALPHA(PS2_GS_ALPHA_A_CS, PS2_GS_ALPHA_B_CD, PS2_GS_ALPHA_C_AS, PS2_GS_ALPHA_D_CD, 0);

	ap->pabeaddr = PS2_GS_PABE;
	*(__u64 *)&ap->pabe = pabe;

	ap->texaaddr = PS2_GS_TEXA;
	*(__u64 *)&ap->texa = PS2_GS_SETREG_TEXA(127, 1, 129);

	ap->fba1addr = PS2_GS_FBA_1;
	*(__u64 *)&ap->fba1 = PS2_GS_SETREG_FBA(0);

	PS2_DMA_SYNC();
	return sizeof(ps2_gs_alphaenv) / 16;
}

/* Display environment of the NTSC and PAL modes: PMODE, SMODE2 from gs_env, DISPFB without base
 * pointer, DISPLAY at (dx, dy) with the magnification that fills the line, BGCOLOR 0. Other modes
 * leave DISPLAY unwritten. */
void sceGsSetDefDispEnv(void *out, short psm, short w, short h, short dx, short dy)
{
	sceGsDispEnv *env = (sceGsDispEnv *)out;

	env->pmode = 0x66;  /* read circuit 2, CRTMD 1, MMOD, AMOD */

	if (gs_env.interlace) {
		if (gs_env.ffMode)
			env->smode2 = FW_GS_SMODE2(PS2_GS_SMODE2_INT_INTERLACE, PS2_GS_SMODE2_FFMD_FRAME);
		else
			env->smode2 = FW_GS_SMODE2(PS2_GS_SMODE2_INT_INTERLACE, PS2_GS_SMODE2_FFMD_FIELD);
	} else {
		env->smode2 = FW_GS_SMODE2(PS2_GS_SMODE2_INT_NOINTERLACE, PS2_GS_SMODE2_FFMD_FRAME);
	}

	env->dispfb = FW_GS_DISPFB(0, FW_GS_FBW(w), psm & 0xf);

	if (gs_env.videoMode == SCE_GS_NTSC) {
		if (gs_env.interlace == 1)
			env->display = FW_GS_DISPLAY((long long)(dx * ((w + FW_SD_DW - 1) / w)) + FW_NTSC_DX,
			    dy + FW_NTSC_DY, (w + FW_SD_DW - 1) / w - 1, 0, (w + FW_SD_DW - 1) / w * w - 1,
			    (gs_env.ffMode ? h * 2 : h) - 1);
		else
			env->display = FW_GS_DISPLAY((long long)(dx * ((w + FW_SD_DW - 1) / w)) + FW_NTSC_DX,
			    dy + FW_NTSC_DY / 2, (w + FW_SD_DW - 1) / w - 1, 0, (w + FW_SD_DW - 1) / w * w - 1, h - 1);
	} else if (gs_env.videoMode == SCE_GS_PAL) {
		if (gs_env.interlace == 1)
			env->display = FW_GS_DISPLAY((long long)(dx * ((w + FW_SD_DW - 1) / w)) + FW_PAL_DX,
			    dy + FW_PAL_DY, (w + FW_SD_DW - 1) / w - 1, 0, (w + FW_SD_DW - 1) / w * w - 1,
			    (gs_env.ffMode ? h * 2 : h) - 1);
		else
			env->display = FW_GS_DISPLAY((long long)(dx * ((w + FW_SD_DW - 1) / w)) + FW_PAL_DX,
			    dy + FW_PAL_DY / 2, (w + FW_SD_DW - 1) / w - 1, 0, (w + FW_SD_DW - 1) / w * w - 1, h - 1);
	}

	env->bgcolor = 0;
}

/* VESA and DTV variant of sceGsSetDefDispEnv: DISPLAY at (dx, dy) with the magnification and size of
 * the mode. Other modes leave DISPLAY unwritten. */
void sceGsSetDefDispEnvV(void *out, short psm, short w, short h, short dx, short dy)
{
	sceGsDispEnv *env = (sceGsDispEnv *)out;

	env->pmode = 0x66;  /* read circuit 2, CRTMD 1, MMOD, AMOD */

	if (gs_env.interlace) {
		if (gs_env.ffMode)
			env->smode2 = FW_GS_SMODE2(PS2_GS_SMODE2_INT_INTERLACE, PS2_GS_SMODE2_FFMD_FRAME);
		else
			env->smode2 = FW_GS_SMODE2(PS2_GS_SMODE2_INT_INTERLACE, PS2_GS_SMODE2_FFMD_FIELD);
	} else {
		env->smode2 = FW_GS_SMODE2(PS2_GS_SMODE2_INT_NOINTERLACE, PS2_GS_SMODE2_FFMD_FRAME);
	}

	env->dispfb = FW_GS_DISPFB(0, FW_GS_FBW(w), psm & 0xf);

	if (gs_env.videoMode == SCE_GS_VESA1A)
		env->display = FW_GS_DISPLAY((long long)(dx * 2) + 276, dy + 34, 1, 0, 1279, 479);
	else if (gs_env.videoMode == SCE_GS_VESA1B)
		env->display = FW_GS_DISPLAY((long long)(dx * 2) + 324, dy + 30, 1, 0, 1279, 479);
	else if (gs_env.videoMode == SCE_GS_VESA1C)
		env->display = FW_GS_DISPLAY((long long)(dx * 2) + 356, dy + 18, 1, 0, 1279, 479);
	else if (gs_env.videoMode == SCE_GS_VESA1D)
		env->display = FW_GS_DISPLAY((long long)(dx * 2) + 260, dy + 27, 1, 0, 1279, 479);
	else if (gs_env.videoMode == SCE_GS_VESA2A)
		env->display = FW_GS_DISPLAY((long long)(dx * 2) + 388, dy + 23, 1, 0, 1599, 599);
	else if (gs_env.videoMode == SCE_GS_VESA2B)
		env->display = FW_GS_DISPLAY((long long)(dx * 2) + 420, dy + 26, 1, 0, 1599, 599);
	else if (gs_env.videoMode == SCE_GS_VESA2C)
		env->display = FW_GS_DISPLAY((long long)(dx * 2) + 356, dy + 28, 1, 0, 1599, 599);
	else if (gs_env.videoMode == SCE_GS_VESA2D)
		env->display = FW_GS_DISPLAY((long long)(dx * 2) + 468, dy + 23, 1, 0, 1599, 599);
	else if (gs_env.videoMode == SCE_GS_VESA2E)
		env->display = FW_GS_DISPLAY((long long)(dx * 2) + 420, dy + 29, 1, 0, 1599, 599);
	else if (gs_env.videoMode == SCE_GS_VESA3B)
		env->display =
		    FW_GS_DISPLAY((long long)(dx * 2) + FW_VESA3B_DX, dy + FW_VESA3B_DY, 1, 0, FW_VESA3B_DW - 1, 767);
	else if (gs_env.videoMode == SCE_GS_VESA3C)
		env->display = FW_GS_DISPLAY((long long)dx + 268, dy + 34, 0, 0, 1023, 767);
	else if (gs_env.videoMode == SCE_GS_VESA3D)
		env->display = FW_GS_DISPLAY((long long)dx + 260, dy + 30, 0, 0, 1023, 767);
	else if (gs_env.videoMode == SCE_GS_VESA3E)
		env->display = FW_GS_DISPLAY((long long)dx + 292, dy + 38, 0, 0, 1023, 767);
	else if (gs_env.videoMode == SCE_GS_VESA4A)
		env->display = FW_GS_DISPLAY((long long)dx + 348, dy + 40, 0, 0, 1279, 1023);
	else if (gs_env.videoMode == SCE_GS_VESA4B)
		env->display = FW_GS_DISPLAY((long long)dx + 380, dy + 40, 0, 0, 1279, 1023);
	else if (gs_env.videoMode == SCE_GS_DTV480P)
		env->display = FW_GS_DISPLAY((long long)(dx * 2) + 232, dy + 35, 1, 0, 1439, 479);
	else if (gs_env.videoMode == SCE_GS_DTV1080I)
		env->display = FW_GS_DISPLAY((long long)dx + 238, dy + 40, 0, 0, 1919, 1079);
	else if (gs_env.videoMode == SCE_GS_DTV720P)
		env->display =
		    FW_GS_DISPLAY((long long)dx + FW_DTV720P_DX, dy + FW_DTV720P_DY, 0, 0, FW_DTV720P_DW - 1, 719);

	env->bgcolor = 0;
}
