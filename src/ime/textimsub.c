/*
 * IME panel rendering: GS/GIF packets for panes, gradients and textured
 * sprites, the 16 keyboard textures and the TIM2 loader, and a service thread
 * that keeps a cache of 24 textured symbols.
 */

#include <pthread.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <string.h>
#include <linux/ps2/ee.h>
#include <linux/ps2/gs.h>

#include "textim_debug.h"
#include "textim_arg.h"
#include "textimsub.h"
#include "gfx/tim2.h"
#include "textim_glob.h"

#define TEX_DIR "/opt0/bn/data/skb/tex/"

/* The texture files, by TEXTIM_TEX_* (relative to TEX_DIR), loaded by textimsub_init. */
static const char *g_texFiles[TEXTIM_TEX_COUNT] = {
	"skb/skbBG.tm2",
	"skb/skbBtn.tm2",
	"skb/skbKey.tm2",
	"skb/fepbar.tm2",
	"skb/fepbar2.tm2",
	"skb/skbMdbar_fixed.tm2",
	"skb/tField.tm2",
	"help/skbHItem.tm2",
	"help/skbHJp.tm2",
	"help/skbHEng.tm2",
	"help/skbHFch.tm2",
	"help/skbHSp.tm2",
	"help/skbHGmn.tm2",
	"help/skbHDch.tm2",
	"help/skbHIta.tm2",
	"help/skbHPtg.tm2",
};

/* TIM2 pixel type to GS format (see TIM2_FORMAT), indexed by type - 1. */
static TIM2_FORMAT g_tim2Fmt[6] = {
	{ PS2_GS_PSMCT16, 2, 1 },
	{ PS2_GS_PSMCT24, 3, 1 },
	{ PS2_GS_PSMCT32, 4, 1 },
	{ PS2_GS_PSMT4, 1, 2 },
	{ PS2_GS_PSMT8, 1, 1 },
	{ -1, 0, 0 },
};

/* The packets, each a GIF tag (one loop, end of packet) and its registers. Coordinates are 12.4 fixed point,
 * with the center of the screen at (GS_XY_CENTER, GS_XY_CENTER). */
#define GS_XY_CENTER 2048
#define GIFTAG(flg, nreg) PS2_GIFTAG_SET_TOPHALF(1, 1, 0, 0, flg, nreg)

/* A flat sprite: PRIM, RGBAQ and the two corners. */
#define PANE_GIFTAG GIFTAG(PS2_GIFTAG_FLG_REGLIST, 4)
#define PANE_REGS                                                                                                    \
	(PS2_GIFTAG_REGS_PRIM | PS2_GIFTAG_REGS_RGBAQ << 4 | PS2_GIFTAG_REGS_XYZ2 << 8 | PS2_GIFTAG_REGS_XYZ2 << 12)
#define PANE_PRIM(abe)                                                                                          \
	PS2_GS_SETREG_PRIM(PS2_GS_PRIM_PRIM_SPRITE, PS2_GS_PRIM_IIP_FLAT, PS2_GS_PRIM_TME_OFF, PS2_GS_PRIM_FGE_OFF, \
	    abe, PS2_GS_PRIM_AA1_OFF, PS2_GS_PRIM_FST_STQ, PS2_GS_PRIM_CTXT_CONTEXT1, PS2_GS_PRIM_FIX_NOFIXDDA)

/* A Gouraud triangle strip of four vertices, two of each color; the eighth register slot is empty. */
#define GRAD_GIFTAG GIFTAG(PS2_GIFTAG_FLG_REGLIST, 7)
#define GRAD_REGS                                                                                           \
	(PS2_GIFTAG_REGS_PRIM | PS2_GIFTAG_REGS_RGBAQ << 4 | PS2_GIFTAG_REGS_XYZ2 << 8 | PS2_GIFTAG_REGS_XYZ2 << 12 \
	    | PS2_GIFTAG_REGS_RGBAQ << 16 | PS2_GIFTAG_REGS_XYZ2 << 20 | PS2_GIFTAG_REGS_XYZ2 << 24)
#define GRAD_PRIM                                                                                   \
	PS2_GS_SETREG_PRIM(PS2_GS_PRIM_PRIM_TRISTRIP, PS2_GS_PRIM_IIP_GOURAUD, PS2_GS_PRIM_TME_OFF, \
	    PS2_GS_PRIM_FGE_OFF, PS2_GS_PRIM_ABE_ON, PS2_GS_PRIM_AA1_OFF, PS2_GS_PRIM_FST_STQ,      \
	    PS2_GS_PRIM_CTXT_CONTEXT1, PS2_GS_PRIM_FIX_NOFIXDDA)

/* A textured sprite: PRIM, RGBAQ and a UV and an XYZ2 for each corner. */
#define SPRITE_GIFTAG GIFTAG(PS2_GIFTAG_FLG_REGLIST, 6)
#define SPRITE_REGS                                                                                         \
	(PS2_GIFTAG_REGS_PRIM | PS2_GIFTAG_REGS_RGBAQ << 4 | PS2_GIFTAG_REGS_UV << 8 | PS2_GIFTAG_REGS_XYZ2 << 12 \
	    | PS2_GIFTAG_REGS_UV << 16 | PS2_GIFTAG_REGS_XYZ2 << 20)
#define SPRITE_PRIM                                                                                         \
	PS2_GS_SETREG_PRIM(PS2_GS_PRIM_PRIM_SPRITE, PS2_GS_PRIM_IIP_FLAT, PS2_GS_PRIM_TME_ON, PS2_GS_PRIM_FGE_OFF, \
	    PS2_GS_PRIM_ABE_ON, PS2_GS_PRIM_AA1_ON, PS2_GS_PRIM_FST_UV, PS2_GS_PRIM_CTXT_CONTEXT1,                 \
	    PS2_GS_PRIM_FIX_NOFIXDDA)

/* Texture setup: TEXFLUSH, TEX0_1 and TEX1_1, PACKED; each qword also carries the register address. */
#define TEXTURE_GIFTAG GIFTAG(PS2_GIFTAG_FLG_PACKED, 3)
#define TEXTURE_REGS (PS2_GIFTAG_REGS_AD | PS2_GIFTAG_REGS_TEX0_1 << 4 | PS2_GIFTAG_REGS_AD << 8)

/* Drawing environment: CLAMP_1, ALPHA_1 and TEST_1, PACKED. */
#define ENV_GIFTAG GIFTAG(PS2_GIFTAG_FLG_PACKED, 3)
#define ENV_REGS (PS2_GIFTAG_REGS_CLAMP_1 | PS2_GIFTAG_REGS_AD << 4 | PS2_GIFTAG_REGS_AD << 8)

static int g_curPacketBuf = 0; /* index into g_packetBufs */
static int g_flushCount = 0;
static int g_symFd = -1;              /* fd of the raw symbol file */
static volatile int g_threadStop = 1; /* stops the service thread */
static volatile int g_texsymBase = 0; /* the cache holds the symbols from g_texsymBase - 8 */
static pthread_t g_threadId = -1;     /* service thread id (pthread_join) */

/* Mutex of the symbol cache. */
static pthread_mutex_t g_texsymMutex = PTHREAD_MUTEX_INITIALIZER;

static int g_texLoaded[TEXTIM_TEX_COUNT];
static int g_texRes[TEXTIM_TEX_COUNT]; /* resources of the texture files */

static int g_texsymTex; /* resource of the symbol drawn last, -1 for none */

/* Symbol cache, published as a block by the service thread. A symbol is a 304x22 texture at 4 bits per
 * pixel; skbSym4.raw holds them one after another. */
#define TEXSYM_CACHE_SIZE 24
#define TEXSYM_WIDTH 304
#define TEXSYM_HEIGHT 22

typedef struct {
	int key[TEXSYM_CACHE_SIZE];
} TexsymKeys;
typedef struct {
	unsigned char pix[TEXSYM_WIDTH * TEXSYM_HEIGHT / 2];
} TexsymPix;
typedef struct {
	TexsymPix pix[TEXSYM_CACHE_SIZE];
} TexsymTab;
static TexsymKeys g_texsymKey;
static TexsymTab g_texsymData;

/* Packet buffers, used in turn one per frame: g_flushCount counts the qwords queued since g_packetStart
 * (flushed at 512), g_packetCursor is the write cursor. */
static int g_packetBufs[2];
static int g_packetCursor;
static int g_packetStart;
static int g_symFileSize;
static unsigned char g_alphaPalette[16][4]; /* CLUT of the symbols: white, alpha i * 8 */

static __inline__ float textimsub_scale_x(void)
{
	return TextIM_arg.scaleX;
}
static __inline__ float textimsub_scale_y(void)
{
	return TextIM_arg.scaleY;
}

static __inline__ int tim2_psm(int type);
static __inline__ int textimsub_load_tim2(const char *path);
static __inline__ void textimsub_flush_now(void);
static __inline__ void textimsub_reserve(unsigned long long **pp, int nq);
static __inline__ void textimsub_put(unsigned long long **pp, unsigned long long v);
static __inline__ void texsym_copy_page(TexsymPix *dst, void *map, unsigned int off);
static void *textimsub_thread(void *arg);

static __inline__ int tim2_psm(int type)
{
	return g_tim2Fmt[type - 1].psm;
}

/* Same as textimsub_tim2, for textimsub_init. */
static __inline__ int textimsub_load_tim2(const char *path)
{
	int fd, size, r;
	void *map;

	fd = open(path, O_RDONLY);
	if (fd < 0)
		goto err;
	size = lseek(fd, 0, SEEK_END);
	lseek(fd, 0, SEEK_SET);
	if (size <= 0)
		goto err;
	map = mmap(0, size, PROT_READ, MAP_PRIVATE, fd, 0);
	if (map == (void *)-1) {
		close(fd);
err:
		return -1;
	}
	r = textimsub_parsetim2(map);
	munmap(map, size);
	close(fd);
	return r;
}

/* Same as textimsub_flush: used by textimsub_reserve when the queue is full and before a texture change. */
static __inline__ void textimsub_flush_now(void)
{
	int n = g_flushCount;
	if (n > 0)
		TextIM_arg.flush(g_packetStart, n);
	{
		int v = g_packetCursor;
		g_flushCount = 0;
		g_packetStart = v;
	}
}

static __inline__ void textimsub_reserve(unsigned long long **pp, int nq)
{
	if ((unsigned int)(g_flushCount + nq) >= 512)
		textimsub_flush_now();
	if (pp)
		*pp = (unsigned long long *)g_packetCursor;
	g_packetCursor += nq * 16;
	g_flushCount += nq;
}

/* Appends one 64-bit packet entry. */
static __inline__ void textimsub_put(unsigned long long **pp, unsigned long long v)
{
	unsigned long long *p = *pp;
	*p++ = v;
	*pp = p;
}

/* Copies one symbol from the mapped page into its cache slot. */
static __inline__ void texsym_copy_page(TexsymPix *dst, void *map, unsigned int off)
{
	*dst = *(TexsymPix *)((char *)map + (off & (getpagesize() - 1)));
}

int textimsub_parsetim2(void *buf)
{
	TIM2_FILE_HEAD *fh;
	TIM2_PIC_HEAD *p;
	unsigned char *pixel;
	unsigned char *clut;
	int fmt, clutFmt, type, w, h, r;

	fh = (TIM2_FILE_HEAD *)buf;
	if (fh->fileId != TIM2_MAGIC)
		goto err;
	if (fh->formatVersion >= 5U)
		goto err;
	if (fh->formatId >= 2U)
		goto err;
	p = (TIM2_PIC_HEAD *)((unsigned char *)buf + (fh->formatId == 1 ? 128 : 16));
	type = p->imageType;
	if (type > TIM2_IDTEX8)
		goto err;
	if (type == 0)
		goto err;

	fmt = tim2_psm(type);
	pixel = (unsigned char *)p + p->headerSize;
	w = p->width;
	h = p->height;
	if (type != TIM2_IDTEX4 && type != TIM2_IDTEX8) {
		clut = 0;
		clutFmt = -1;
	} else {
		clutFmt = tim2_psm(p->clutType);
		clut = pixel + p->imageSize;
	}
	r = TextIM_arg.setImage(w, h, fmt, clutFmt, pixel, clut);
	if (r < 0)
		return -1;
	return r;
err:
	return -1;
}

/* Service thread: keeps the cache of the symbols from g_texsymBase - 8 ready. Each round, under the mutex,
 * loads one symbol (from the previous cache if there, otherwise by mapping its pages of the raw file) and
 * publishes the local cache as a block when it is full. Stops when g_threadStop is set. */
static void *textimsub_thread(void *arg)
{
	struct {
		TexsymKeys keys;
		TexsymTab tab;
	} c;
	int lastBase;
	int lastArg;
	int n;
	int sym;
	int found;
	int i;
	unsigned int off;
	int len;
	void *map;

	lastBase = -1;
	g_threadStop = 0;
	lastArg = -1;
	n = 0;
	while (!g_threadStop) {
		pthread_mutex_lock(&g_texsymMutex);
		if (lastBase == g_texsymBase && lastArg == g_texsymBase) {
			pthread_mutex_unlock(&g_texsymMutex);
			usleep(100000);
			continue;
		}
		if (lastBase != g_texsymBase) {
			lastBase = g_texsymBase;
			n = 0;
		}
		sym = g_texsymBase + n - 8;
		if ((unsigned int)sym > 480) {
			TexsymPix *tp;

			c.keys.key[n] = -1;
			tp = c.tab.pix;
			memset(tp + n, 0, sizeof(TexsymPix));
		} else {
			found = -1;
			for (i = 0; i < TEXSYM_CACHE_SIZE; i++)
				if (sym == g_texsymKey.key[i])
					found = i;
			if (found < 0) {
				len = getpagesize() * 3;
				off = sym * sizeof(TexsymPix);
				map = mmap(0, len, PROT_READ, MAP_PRIVATE, g_symFd, off & -getpagesize());
				if (map != (void *)-1) {
					c.keys.key[n] = sym;
					texsym_copy_page(&c.tab.pix[n], map, off);
					munmap(map, getpagesize() * 2); /* NOTE: bug: leaves the third page mapped */
				}
			} else {
				c.keys.key[n] = g_texsymKey.key[found];
				c.tab.pix[n] = g_texsymData.pix[found];
			}
		}
		n++;
		if (n >= TEXSYM_CACHE_SIZE) {
			g_texsymKey = c.keys;
			g_texsymData = c.tab;
			lastArg = g_texsymBase;
		}
		pthread_mutex_unlock(&g_texsymMutex);
	}
}

int textimsub_init(void)
{
	pthread_attr_t attr;
	char buf[528];
	int policy;
	struct sched_param param;
	int i, r, ok, pmax;
	int k;
	unsigned char *pal;
	unsigned char c;

	for (i = 0; i < 2; i++) {
		g_packetBufs[i] = TextIM_arg.mem.alloc(16, 0x8000);
		if (g_packetBufs[i] == 0) {
			if (i == 1)
				TextIM_arg.mem.free(g_packetBufs[0]);
			return 0;
		}
	}
	for (i = 0; i < TEXSYM_CACHE_SIZE; i++)
		g_texsymKey.key[i] = -1;

	for (i = 0; i < sizeof(g_texFiles) / sizeof(g_texFiles[0]); i++) {
		memcpy(buf, TEX_DIR, sizeof(TEX_DIR));
		strcat(buf, g_texFiles[i]);
		if (g_texLoaded[i] == 0) {
			r = textimsub_load_tim2(buf);
			g_texRes[i] = r;
			if (r < 0)
				return 0;
			g_texLoaded[i] = 1;
		}
	}

	memcpy(buf, TEX_DIR, sizeof(TEX_DIR));
	strcat(buf, "skb/skbSym4.raw");
	/* Same as textimsub_raw_sym, with buf for the path. */
	if (g_symFd >= 0)
		goto sym_pal;
	g_symFd = open(buf, O_RDONLY);
	if (g_symFd < 0) {
		ok = 0;
		goto sym_done;
	}
	g_symFileSize = lseek(g_symFd, 0, SEEK_END);
	lseek(g_symFd, 0, SEEK_SET);
	if (g_symFileSize <= 0) {
		close(g_symFd);
		ok = 0;
		goto sym_done;
	}
sym_pal:
	k = 0;
	c = 255;
	pal = (unsigned char *)g_alphaPalette;
	for (; k < 16; k++) {
		pal[0] = c;
		pal[1] = c;
		pal[2] = c;
		pal[3] = (unsigned char)(k * 8);
		pal += 4;
	}
	ok = 1;
sym_done:
	if (ok == 0)
		return 0;

	g_curPacketBuf = 0;
	g_flushCount = 0;
	g_packetCursor = g_packetBufs[0];
	g_packetStart = g_packetBufs[0];
	pthread_mutex_init(&g_texsymMutex, 0);

	if (pthread_attr_init(&attr))
		return 0;
	pthread_attr_getschedpolicy(&attr, &policy);
	pthread_attr_getschedparam(&attr, &param);
	if (pthread_attr_setschedpolicy(&attr, SCHED_FIFO) == 0) {
		pmax = sched_get_priority_max(SCHED_FIFO);
		if (pmax != -1) {
			param.sched_priority = pmax;
			if (pthread_attr_setschedparam(&attr, &param))
				return -1;
		}
		if (pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED))
			return -1;
	}
	g_texsymTex = -1;
	g_texsymBase = 0;
	g_threadStop = 1;
	if (pthread_create(&g_threadId, &attr, textimsub_thread, 0))
		return -1;
	while (g_threadStop)
		usleep(30);
	return 1;
}

/* Black sprite over the usable width and, centered, the usable height less 120 lines. */
void textimsub_black(void)
{
	unsigned long long *p;
	int x0, y0, x1, y1;

	x0 = (GS_XY_CENTER - (TextIM_arg.screen.maxX >> 1)) << 4;
	y0 = (GS_XY_CENTER - ((TextIM_arg.screen.maxY - 120) >> (skb_interlace + 1))) << 4;
	textimsub_reserve(&p, 3);
	*p++ = PANE_GIFTAG;
	*p++ = PANE_REGS;
	*p++ = PANE_PRIM(PS2_GS_PRIM_ABE_OFF);
	*p++ = 0x80000000; /* black, opaque */
	*p++ = (unsigned long long)x0 | ((unsigned long long)y0 << 16);
	x1 = x0 + (TextIM_arg.screen.maxX << 4);
	y1 = y0 + (((TextIM_arg.screen.maxY - 120) << 4) >> skb_interlace);
	*p++ = (unsigned long long)x1 | ((unsigned long long)y1 << 16);
}

/* Blended rectangle of color `color`, in pixels from the top left corner of the usable screen. */
void textimsub_pane(unsigned int color, int x, int y, int w, int h)
{
	unsigned long long *p;
	int x0, y0;

	x0 = (GS_XY_CENTER - (TextIM_arg.screen.maxX >> 1)) << 4;
	y0 = (GS_XY_CENTER - (TextIM_arg.screen.maxY >> (skb_interlace + 1))) << 4;
	textimsub_reserve(&p, 3);
	*p++ = PANE_GIFTAG;
	*p++ = PANE_REGS;
	*p++ = PANE_PRIM(PS2_GS_PRIM_ABE_ON);
	*p++ = color;
	*p++ = (unsigned long long)(x0 + (x << 4)) | ((unsigned long long)(y0 + (y << 4)) << 16);
	*p++ = (unsigned long long)(x0 + ((x + w) << 4))
	    | ((unsigned long long)(y0 + ((y + h) << (skb_interlace + 4))) << 16);
}

/* Like textimsub_pane, in sixteenths of a pixel; the bottom edge is divided by the interlace factor, where
 * textimsub_pane multiplies it. */
void textimsub_pane16(unsigned int color, int x, int y, int w, int h)
{
	unsigned long long *p;
	int x0, y0;

	x0 = (GS_XY_CENTER - (TextIM_arg.screen.maxX >> 1)) << 4;
	y0 = (GS_XY_CENTER - (TextIM_arg.screen.maxY >> (skb_interlace + 1))) << 4;
	textimsub_reserve(&p, 3);
	*p++ = PANE_GIFTAG;
	*p++ = PANE_REGS;
	*p++ = PANE_PRIM(PS2_GS_PRIM_ABE_ON);
	*p++ = color;
	*p++ = (unsigned long long)(x0 + x) | ((unsigned long long)(y0 + y) << 16);
	*p++ = (unsigned long long)(x0 + (x + w)) | ((unsigned long long)(y0 + ((y + h) >> skb_interlace)) << 16);
}

/* Vertical gradient rectangle, color c0 at the top and c1 at the bottom, placed as textimsub_pane. */
void textimsub_grad(unsigned int c0, unsigned int c1, int x, int y, int w, int h)
{
	unsigned long long *p;
	int x0, y0;

	x0 = (GS_XY_CENTER - (TextIM_arg.screen.maxX >> 1)) << 4;
	y0 = (GS_XY_CENTER - (TextIM_arg.screen.maxY >> (skb_interlace + 1))) << 4;
	textimsub_reserve(&p, 5);
	*p++ = GRAD_GIFTAG;
	*p++ = GRAD_REGS;
	*p++ = GRAD_PRIM;
	*p++ = c0;
	*p++ = (unsigned long long)(x0 + (x << 4)) | ((unsigned long long)(y0 + (y << 4)) << 16);
	*p++ = (unsigned long long)(x0 + ((x + w) << 4)) | ((unsigned long long)(y0 + (y << 4)) << 16);
	*p++ = c1;
	*p++ =
	    (unsigned long long)(x0 + (x << 4)) | ((unsigned long long)(y0 + ((y + h) << (skb_interlace + 4))) << 16);
	*p++ = (unsigned long long)(x0 + ((x + w) << 4))
	    | ((unsigned long long)(y0 + ((y + h) << (skb_interlace + 4))) << 16);
	*p++ = 0;
}

/* Textured sprite of the current texture at dst, in 12.4 fixed point. */
void textimsub_tex_dir(unsigned int color, TexSprite *dst, const TexUv *uv, const TexSprite *src)
{
	unsigned long long *p;
	int x0, y0;

	x0 = (GS_XY_CENTER - (TextIM_arg.screen.maxX >> 1)) << 4;
	y0 = (GS_XY_CENTER - (TextIM_arg.screen.maxY >> (skb_interlace + 1))) << 4;
	textimsub_reserve(&p, 4);
	*p++ = SPRITE_GIFTAG;
	*p++ = SPRITE_REGS;
	*p++ = SPRITE_PRIM;
	*p++ = color;
	*p++ = (unsigned long long)uv->u | ((unsigned long long)uv->v << 16);
	*p++ = (unsigned long long)(x0 + dst->x) | ((unsigned long long)(y0 + (dst->y >> skb_interlace)) << 16);
	*p++ = (unsigned long long)(unsigned int)(uv->u + uv->w)
	    | ((unsigned long long)(unsigned int)(uv->v + uv->h) << 16);
	*p++ = (unsigned long long)(x0 + dst->x + dst->w)
	    | ((unsigned long long)(y0 + ((dst->y + dst->h) >> skb_interlace)) << 16);
}

/* Hit test of the pointer against the scaled rectangle `src`; returns 1 if
 * inside. */
int textimsub_mousecheck_opt(int baseX, int baseY, const TexSprite *src)
{
	TexSprite s;
	float v, rx, ry;
	int i, mx, my;

	s = *src;
	v = (float)baseX + (float)src->x * textimsub_scale_x();
	i = (int)(v + 0.5f);
	rx = v - (float)i;
	s.x = i;
	v = (float)baseY + (float)src->y * textimsub_scale_y();
	i = (int)(v + 0.5f);
	ry = v - (float)i;
	s.y = i;
	v = (float)s.w * textimsub_scale_x() + rx;
	s.w = (unsigned short)(int)(v + 0.5f);
	v = (float)s.h * textimsub_scale_y() + ry;
	s.h = (unsigned short)(int)(v + 0.5f);
	mx = skb_mouse_x();
	my = skb_mouse_y();
	return mx >= s.x && mx < s.x + s.w && my >= s.y && my < s.y + s.h;
}

/* Makes texture file idx (TEXTIM_TEX_*) the current texture. The queued packets are sent first, as they may
 * use the previous one. */
void textimsub_tex_use(int idx)
{
	unsigned long long tex0;
	unsigned long long *p;

	textimsub_flush_now();
	TextIM_arg.texUse(g_texRes[idx], &tex0);
	textimsub_reserve(&p, 4);
	*p++ = TEXTURE_GIFTAG;
	*p++ = TEXTURE_REGS;
	*p++ = 0;
	*p++ = PS2_GS_TEXFLUSH;
	*p++ = tex0;
	*p++ = PS2_GS_TEX0_1;
	*p++ = 0;
	*p++ = PS2_GS_TEX1_1;
}

/* Makes symbol sym the current texture, as textimsub_tex_use, and moves the cache to base. Returns 0 if the
 * cache is busy or does not hold the symbol. */
int textimsub_texsym_use(int sym, int base)
{
	unsigned long long tex0;
	unsigned long long *p;
	int i;

	if (pthread_mutex_trylock(&g_texsymMutex)) {
		usleep(5);
		if (pthread_mutex_trylock(&g_texsymMutex))
			return 0;
	}
	g_texsymBase = base;
	if (g_texsymTex >= 0)
		TextIM_arg.texRelease(g_texsymTex);
	g_texsymTex = -1;
	for (i = 0; i < TEXSYM_CACHE_SIZE; i++) {
		if (g_texsymKey.key[i] == sym)
			g_texsymTex = TextIM_arg.setImage(TEXSYM_WIDTH, TEXSYM_HEIGHT, PS2_GS_PSMT4, PS2_GS_PSMCT32,
			    g_texsymData.pix[i].pix, g_alphaPalette);
	}
	if (g_texsymTex < 0) {
		pthread_mutex_unlock(&g_texsymMutex);
		return 0;
	}
	textimsub_flush_now();
	TextIM_arg.texUse(g_texsymTex, &tex0);
	textimsub_reserve(&p, 4);
	*p++ = TEXTURE_GIFTAG;
	*p++ = TEXTURE_REGS;
	*p++ = 0;
	*p++ = PS2_GS_TEXFLUSH;
	*p++ = tex0;
	*p++ = PS2_GS_TEX0_1;
	*p++ = 0;
	*p++ = PS2_GS_TEX1_1;
	pthread_mutex_unlock(&g_texsymMutex);
	return 1;
}

/* Starts the frame: repeating textures, alpha blending, and alpha test that skips transparent pixels. */
void textimsub_exec_1(void)
{
	unsigned long long *p;

	textimsub_reserve(&p, 4);
	textimsub_put(&p, ENV_GIFTAG);
	textimsub_put(&p, ENV_REGS);
	textimsub_put(&p, 0);
	textimsub_put(&p, PS2_GS_CLAMP_1);
	textimsub_put(&p,
	    PS2_GS_SETREG_ALPHA(PS2_GS_ALPHA_A_CS, PS2_GS_ALPHA_B_CD, PS2_GS_ALPHA_C_AS, PS2_GS_ALPHA_D_CD, 0));
	textimsub_put(&p, PS2_GS_ALPHA_1);
	textimsub_put(&p, PS2_GS_SETREG_TEST(1, PS2_GS_TEST_ATST_GREATER, 0, 0, 0, 0, 1, PS2_GS_TEST_ZTST_ALWAYS));
	textimsub_put(&p, PS2_GS_TEST_1);
}

void textimsub_shutdown(void)
{
	void *ret;
	int i;

	g_threadStop = 1;
	pthread_join(g_threadId, &ret);

	g_threadId = -1;
	pthread_mutex_lock(&g_texsymMutex);

	if (g_texsymTex >= 0) {
		TextIM_arg.texRelease(g_texsymTex);
		g_texsymTex = -1;
	}

	for (i = 0; i < 2; i++) {
		TextIM_arg.mem.free(g_packetBufs[i]);
		g_packetBufs[i] = 0;
	}

	if (g_symFd >= 0) {
		close(g_symFd);
		g_symFd = -1;
	}
	pthread_mutex_unlock(&g_texsymMutex);
}

void textimsub_shutdown_noreuse(void)
{
	unsigned int i;

	pthread_mutex_lock(&g_texsymMutex);
	for (i = 0; i < TEXTIM_TEX_COUNT; i++) {
		if (g_texLoaded[i] != 0 && g_texRes[i] >= 0)
			TextIM_arg.texRelease(g_texRes[i]);
		g_texRes[i] = -1;
		g_texLoaded[i] = 0;
	}
	pthread_mutex_unlock(&g_texsymMutex);
}

void textimsub_tex_opt(unsigned int color, int baseX, int baseY, const TexSprite *src, const TexUv *uv)
{
	float v, rx, ry, sw, sh;
	int i, iw, ih;
	TexSprite buf;

	buf = *src;
	v = (float)baseX + (float)buf.x * TextIM_arg.scaleX;
	i = (int)(v + 0.5f);
	rx = v - (float)i;
	buf.x = i << 4;

	v = (float)baseY + (float)buf.y * TextIM_arg.scaleY;
	i = (int)(v + 0.5f);
	ry = v - (float)i;
	buf.y = i << 4;

	sw = (float)buf.w * TextIM_arg.scaleX;
	v = sw + rx;
	iw = (int)(v + 0.5f);

	sh = (float)buf.h * TextIM_arg.scaleY;
	v = sh + ry;
	ih = (int)(v + 0.5f);

	buf.w = (unsigned short)(iw << 4);
	buf.h = (unsigned short)(ih << 4);

	textimsub_tex_dir(color, &buf, uv, src);
}

void textimsub_calc_opt(const TexSprite *src, int *outX, int *outY, int *outX2, int *outY2)
{
	float v, rx, ry, sw, sh;
	int ix, iy, iw, ih;

	v = (float)src->x * TextIM_arg.scaleX;
	ix = (int)(v + 0.5f);
	*outX = ix;
	rx = v - (float)ix;

	v = (float)src->y * TextIM_arg.scaleY;
	iy = (int)(v + 0.5f);
	*outY = iy;

	sw = (float)src->w * TextIM_arg.scaleX;
	ry = v - (float)iy;
	v = sw + rx;
	iw = (int)(v + 0.5f);
	*outX2 = *outX + iw;

	sh = (float)src->h * TextIM_arg.scaleY;
	v = sh + ry;
	ih = (int)(v + 0.5f);
	*outY2 = *outY + ih;
}

/* Like mousecheck_opt but with the point given by the caller; also stores in
 * *outDist the squared distance from the center of the rectangle. */
int textimsub_poscheck_opt(int baseX, int baseY, const TexSprite *src, int px, int py, int *outDist)
{
	TexSprite s;
	float v, rx, ry;
	int i, x, dx, dy;

	s = *src;
	v = (float)baseX + (float)src->x * TextIM_arg.scaleX;
	i = (int)(v + 0.5f);
	x = i;
	rx = v - (float)x;
	s.x = x;
	v = (float)baseY + (float)src->y * TextIM_arg.scaleY;
	i = (int)(v + 0.5f);
	ry = v - (float)i;
	s.y = i;
	v = (float)s.w * TextIM_arg.scaleX + rx;
	s.w = (unsigned short)(int)(v + 0.5f);
	v = (float)s.h * TextIM_arg.scaleY + ry;
	s.h = (unsigned short)(int)(v + 0.5f);
	dy = s.y + (s.h >> 1) - py;
	dx = s.x + (s.w >> 1) - px;
	*outDist = dx * dx + dy * dy;
	if (px >= s.x && px < s.x + s.w && py >= s.y && py < s.y + s.h)
		return 1;
	return 0;
}

void textimsub_flush(void)
{
	int v;
	int n = g_flushCount;
	if (n > 0) {
		TextIM_arg.flush(g_packetStart, n);
	}
	v = g_packetCursor;
	g_flushCount = 0;
	g_packetStart = v;
}

void textimsub_exec_2(void)
{
	int old, b, val;
	int n = g_flushCount;
	if (n > 0)
		TextIM_arg.flush(g_packetStart, n);

	old = g_curPacketBuf;
	g_flushCount = 0;
	b = (old == 0);
	val = g_packetBufs[b];
	g_curPacketBuf = b;
	g_packetCursor = val;
	g_packetStart = val;
}

void textimsub_sound(int id)
{
	textim_SendBackSoundMessage(id);
}

void textimsub_settim2(TIM2_PIC_HEAD *p)
{
	unsigned char *pixel;
	int fmt, clutFmt;
	unsigned char *clut;
	int w, h;

	pixel = (unsigned char *)p + p->headerSize;
	fmt = g_tim2Fmt[p->imageType - 1].psm;
	w = p->width;
	h = p->height;
	if (p->imageType != TIM2_IDTEX4 && p->imageType != TIM2_IDTEX8) {
		clut = 0;
		clutFmt = -1;
	} else {
		clutFmt = g_tim2Fmt[p->clutType - 1].psm;
		clut = pixel + p->imageSize;
	}
	TextIM_arg.setImage(w, h, fmt, clutFmt, pixel, clut);
}

/* Loads a TIM2 file by mapping it into memory and passes it to parsetim2. */
int textimsub_tim2(const char *path)
{
	int fd, size, r;
	void *map;

	fd = open(path, O_RDONLY);
	if (fd < 0)
		goto err;
	size = lseek(fd, 0, SEEK_END);
	lseek(fd, 0, SEEK_SET);
	if (size <= 0)
		goto err;
	map = mmap(0, size, PROT_READ, MAP_PRIVATE, fd, 0);
	if (map == (void *)-1)
		goto err_close;
	r = textimsub_parsetim2(map);
	munmap(map, size);
	close(fd);
	return r;
err_close:
	close(fd);
err:
	return -1;
}

int textimsub_raw_sym(const char *path)
{
	int h, cnt, i;
	unsigned char *p;
	unsigned char c;

	h = g_symFd;
	if (h < 0) {
		h = open(path, O_RDONLY);
		g_symFd = h;
		if (h < 0)
			return 0;
		cnt = lseek(h, 0, SEEK_END);
		g_symFileSize = cnt;
		lseek(g_symFd, 0, SEEK_SET);
		if (g_symFileSize <= 0) {
			close(g_symFd);
			return 0;
		}
	}

	i = 0;
	c = 255;
	p = (unsigned char *)g_alphaPalette;
	for (; i < 16; i++) {
		p[0] = c;
		p[1] = c;
		p[2] = c;
		p[3] = (unsigned char)(i * 8);
		p += 4;
	}
	return 1;
}
