/*
 * The libgraph names used by the fw framework: the video modes, the GIFtag, the LoadImage packet and the
 * sceGsSetDef* helpers. Their packets are the types of libps2dev's ps2gs.h, one {data, address}
 * register pair per qword; the helpers return the packet size in qwords.
 */

#ifndef FW_LIBGRAPH_H
#define FW_LIBGRAPH_H

#include "ps2gs.h"

/* Video modes (gs_env.videoMode): VESA<n><x> is a resolution n and a refresh rate x. */
#define SCE_GS_NTSC 0x02
#define SCE_GS_PAL 0x03
#define SCE_GS_VESA1A 0x1a /* 640x480, 60 Hz */
#define SCE_GS_VESA1B 0x1b /* 72 Hz */
#define SCE_GS_VESA1C 0x1c /* 75 Hz */
#define SCE_GS_VESA1D 0x1d /* 85 Hz */
#define SCE_GS_VESA2A 0x2a /* 800x600, 56 Hz */
#define SCE_GS_VESA2B 0x2b /* 60 Hz */
#define SCE_GS_VESA2C 0x2c /* 72 Hz */
#define SCE_GS_VESA2D 0x2d /* 75 Hz */
#define SCE_GS_VESA2E 0x2e /* 85 Hz */
#define SCE_GS_VESA3B 0x3b /* 1024x768, 60 Hz */
#define SCE_GS_VESA3C 0x3c /* 70 Hz */
#define SCE_GS_VESA3D 0x3d /* 75 Hz */
#define SCE_GS_VESA3E 0x3e /* 85 Hz */
#define SCE_GS_VESA4A 0x4a /* 1280x1024, 60 Hz */
#define SCE_GS_VESA4B 0x4b /* 75 Hz */
#define SCE_GS_DTV480P 0x50
#define SCE_GS_DTV1080I 0x51
#define SCE_GS_DTV720P 0x52

typedef unsigned int sceGsU128 __attribute__((mode(TI)));

typedef struct {
	unsigned long long NLOOP : 15;
	unsigned long long EOP : 1;
	unsigned long long pad16 : 16;
	unsigned long long id : 14;
	unsigned long long PRE : 1;
	unsigned long long PRIM : 11;
	unsigned long long FLG : 2;
	unsigned long long NREG : 4;
	unsigned long long REGS0 : 4;
	unsigned long long REGS1 : 4;
	unsigned long long REGS2 : 4;
	unsigned long long REGS3 : 4;
	unsigned long long REGS4 : 4;
	unsigned long long REGS5 : 4;
	unsigned long long REGS6 : 4;
	unsigned long long REGS7 : 4;
	unsigned long long REGS8 : 4;
	unsigned long long REGS9 : 4;
	unsigned long long REGS10 : 4;
	unsigned long long REGS11 : 4;
	unsigned long long REGS12 : 4;
	unsigned long long REGS13 : 4;
	unsigned long long REGS14 : 4;
	unsigned long long REGS15 : 4;
} sceGsGifTag;

#define SCEGS_CLEAR_TAG(tp)	(*(sceGsU128 *)(tp) = 0)

/* LoadImage packet: an A+D GIFtag, BITBLTBUF/TRXPOS/TRXREG/TRXDIR, then a GIFtag in
 * IMAGE mode with NLOOP = qwords of pixel data. */
typedef struct sceGsLoadImage1 {
	sceGsGifTag giftag0;
	ps2_gsreg_bitbltbuf bitbltbuf;
	ps2_gsreg_addr bitbltbufaddr;
	ps2_gsreg_trxpos trxpos;
	ps2_gsreg_addr trxposaddr;
	ps2_gsreg_trxreg trxreg;
	ps2_gsreg_addr trxregaddr;
	ps2_gsreg_trxdir trxdir;
	ps2_gsreg_addr trxdiraddr;
	sceGsGifTag giftag1;
} sceGsLoadImage1;

int sceGsSetDefLoadImage(sceGsLoadImage1 *p, short fbp, short fbw, short psm, short x, short y, short w, short h);
short sceGszbufaddr(int psm, short w, short h);
int sceGsSetDefDrawEnv(ps2_gs_drawenv1 *draw, short psm, short w, short h, short ztest, short zpsm);
int sceGsSetDefClear(ps2_gs_clear *cp, short ztest, short x, short y, short w, short h, unsigned char r,
    unsigned char g, unsigned char b, unsigned char a, unsigned int z);
int sceGsSetDefTexEnv(ps2_gs_texenv *tp, short flush, short tbp0, short tbw, short psm, short w2, short h2, short tfx,
    short cbp, short cpsm, short cld, short filter);
int sceGsSetDefAlphaEnv(ps2_gs_alphaenv *ap, short pabe);
void sceGsSetDefDispEnv(void *out, short psm, short w, short h, short dx, short dy);
void sceGsSetDefDispEnvV(void *out, short psm, short w, short h, short dx, short dy);

#endif /* FW_LIBGRAPH_H */
