/*
 * Builders for the GS packets of the player: quadwords that hold a DMA tag, a VIF DIRECT code,
 * a GIF tag or an A+D register write, and the screen coordinates the packets use.
 */

#ifndef MOVIE_GIF_H
#define MOVIE_GIF_H
#include <linux/ps2/ee.h>
#include <linux/ps2/gs.h>
#include "fw/fw_libgraph.h"

typedef unsigned long long GsValue;
typedef union {
	sceGsU128 quad;
	unsigned word[4];
	unsigned short half[8];
	GsValue reg[2];
	sceGsGifTag gif;
} MovieQword;

/* A rectangle in GS units: position and size in 12.4 fixed point (see SCREEN_X). */
typedef struct {
	int x, y, w, h;
} MovieRect;

/* The ID field of a DMA tag, in the first word; the low half of that word is QWC. */
#define DMA_TAG_ID(id) ((id) << 28)
#define GIF_NLOOP_MASK 0x7fff

/*
 * Primitive coordinates are 12.4 fixed point, and the drawing offset puts the
 * center of the 640x448 screen at (2048, 2048).
 */
#define GS_XY_CENTER 2048
#define SCREEN_WIDTH 640
#define SCREEN_HEIGHT 448
#define SCREEN_LEFT (GS_XY_CENTER - SCREEN_WIDTH / 2)
#define SCREEN_TOP (GS_XY_CENTER - SCREEN_HEIGHT / 2)
#define GS_FIXED(v) ((v) * 16) /* to 12.4 fixed point */
#define SCREEN_X(x) GS_FIXED(SCREEN_LEFT + (x))
#define SCREEN_Y(y) GS_FIXED(SCREEN_TOP + (y))

#define GS_Q_ONE 0x3f800000 /* 1.0f, the Q of RGBAQ */
#define GS_ALPHA_ONE 128   /* 1.0 as an alpha or a FIX value */
#define GS_Z_FAR 0xffffffff

/* Texture sizes as the log2 of TEX0's TW and TH. */
#define GS_LOG2_64 6
#define GS_LOG2_256 8
#define GS_LOG2_1024 10

/* GS local memory: a page is 2048 words, a block 64 words. */
#define GS_BLOCKS_PER_PAGE 32
/* The width of a frame or texture buffer (FBW, TBW) is counted in units of 64 pixels. */
#define GS_BUFFER_UNIT_LOG2 6
#define GS_BUFFER_UNIT (1 << GS_BUFFER_UNIT_LOG2)
#define GS_BUFFER_WIDTH(pixels) (((pixels) + GS_BUFFER_UNIT - 1) / GS_BUFFER_UNIT)
/* The A+D writes that start an upload: BITBLTBUF and TRXREG, or TRXPOS and TRXDIR. */
#define UPLOAD_REGS 2

/* Register values shared by the packets. */
#define GS_CLAMP_REPEAT PS2_GS_SETREG_CLAMP(PS2_GS_CLAMP_REPEAT, PS2_GS_CLAMP_REPEAT, 0, 0, 0, 0)
#define GS_TEST_OFF \
	PS2_GS_SETREG_TEST(PS2_GS_TEST_ATE_OFF, PS2_GS_TEST_ATST_NEVER, 0, PS2_GS_TEST_AFAIL_KEEP, \
	    PS2_GS_TEST_DATE_OFF, PS2_GS_TEST_DATM_PASS0, PS2_GS_TEST_ZTE_OFF, PS2_GS_TEST_ZTST_NEVER)
#define GS_TEX1_NEAREST \
	PS2_GS_SETREG_TEX1(PS2_GS_TEX1_LCM_CALC, 0, PS2_GS_TEX1_MMAG_NEAREST, PS2_GS_TEX1_MMIN_NEAREST, \
	    PS2_GS_TEX1_MTBA_NOAUTO, 0, 0)
#define GS_TEX1_LINEAR \
	PS2_GS_SETREG_TEX1(PS2_GS_TEX1_LCM_CALC, 0, PS2_GS_TEX1_MMAG_LINEAR, PS2_GS_TEX1_MMIN_LINEAR, \
	    PS2_GS_TEX1_MTBA_NOAUTO, 0, 0)
/* A sprite primitive, flat shaded, in the first context. */
#define GS_SPRITE_PRIM(tme, abe, fst) \
	PS2_GS_SETREG_PRIM(PS2_GS_PRIM_PRIM_SPRITE, PS2_GS_PRIM_IIP_FLAT, tme, PS2_GS_PRIM_FGE_OFF, abe, \
	    PS2_GS_PRIM_AA1_OFF, fst, PS2_GS_PRIM_CTXT_CONTEXT1, PS2_GS_PRIM_FIX_NOFIXDDA)
#define GS_TRXDIR_UPLOAD PS2_GS_SETREG_TRXDIR(PS2_GS_TRXDIR_HOST_TO_LOCAL)

/* Each DIRECT, GIF tag or A+D register write occupies one quadword. */
#define CLEAR_QW(q) ((q)->quad = 0)
#define DIRECT(q, count) { CLEAR_QW(q); (q)->word[3] = PS2_VIF_SET_CODE(count, 0, PS2_VIF_DIRECT, 0); }
#define DMA_TAG(tag, q, id, count) { CLEAR_QW(q); tag = (q); tag->word[0] = DMA_TAG_ID(id); tag->half[0] = (count); }
#define SET_AD(q, data, addr) { CLEAR_QW(q); (q)->reg[0] = (data); (q)->reg[1] = (addr); }
#define AD_HEADER(tag, q, count, last) { \
 CLEAR_QW(q); tag = (q); \
 tag->gif.NLOOP = (count); \
 tag->gif.EOP = (last); \
 tag->gif.NREG = 1; \
 tag->gif.REGS0 = PS2_GIFTAG_REGS_AD; \
}
#define IMAGE_HEADER(tag, q, count) { \
 CLEAR_QW(q); tag = (q); \
 tag->word[0] = (count) & GIF_NLOOP_MASK; \
 tag->gif.PRE = 0; \
 tag->gif.PRIM = 0; \
 tag->gif.FLG = PS2_GIFTAG_FLG_IMAGE; \
 tag->gif.NREG = 0; \
}
/* UV and XYZ2 values; XYZ puts the vertex at the far depth. */
#define XY(x, y) PS2_GS_SETREG_UV(x, y)
#define XYZ(x, y) PS2_GS_SETREG_XYZ2(x, y, GS_Z_FAR)
#endif
