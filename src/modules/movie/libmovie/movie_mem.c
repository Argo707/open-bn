/*
 * DMA memory of the player (MPEG work area, input buffer, the three output pictures, packets
 * and DMA tags) and the DMA chains that upload a decoded picture to the GS and draw it.
 */

#include "movie_gif.h"
#include "movie_data.h"
#include "movie_mem.h"
#include <string.h>

/*
 * GS memory: the Z buffer starts at page 280, after two 640x448 32-bit frame buffers (140 pages
 * each), and as a 32-bit buffer would take pages 280-419. The picture is uploaded at page 350
 * (PICTURE_FBP), inside that area: the packets of the movie set ZMSK and turn the depth test off,
 * so they never write the Z buffer.
 */
#define ZBUF_FBP 280
#define ZBUF_PSMZ32 0 /* PSMZ32 in the 4-bit PSM field of ZBUF */
#define PICTURE_FBP 350
#define PICTURE_TBP (PICTURE_FBP * GS_BLOCKS_PER_PAGE)

/* The sizes of the DMA areas, in pages. */
#define PACKET_PAGES 80
#define DMATAG_PAGES 64
#define VIBUF_PAGES 256

#define DRAW_REGS 11 /* the A+D writes that draw the picture in makePacket */

/* What a packet of makePacket does; the first two follow the chains of a picture (CHAIN_*). */
enum {
	PACKET_UPLOAD_AND_DRAW,
	PACKET_DRAW,
	PACKET_DRAW_FILTERED
};

MovieChain g_chain[VO_BUF_SIZE][CHAINS_PER_PICTURE];
unsigned char *g_vodata_addr[VO_BUF_SIZE], *g_packet_addr, *g_dmatag_addr, *g_mpegWork_addr, *g_vibuf_addr;
/* The physical address of every page of each area. */
unsigned g_vodata_physTable[VO_BUF_SIZE][PAGES(VO_MAX_WIDTH * VO_MAX_HEIGHT * VO_PIXEL_BYTES)],
    g_packet_physTable[PACKET_PAGES], g_dmatag_physTable[DMATAG_PAGES], g_mpegWork_physTable[PAGES(MPEG_WORK_SIZE)],
    g_vibuf_physTable[VIBUF_PAGES];
int g_vodata_size = VO_MAX_WIDTH * VO_MAX_HEIGHT * VO_PIXEL_BYTES, g_packet_size = PACKET_PAGES * DMA_PAGE_SIZE,
    g_dmatag_size = DMATAG_PAGES * DMA_PAGE_SIZE, g_mpegWork_size = MPEG_WORK_SIZE,
    g_vibuf_size = VIBUF_PAGES * DMA_PAGE_SIZE;
MovieQword *g_packet_pointer = NULL;
unsigned *g_dmatag_pointer = NULL;

/* Allocates size bytes of DMA memory and fills pages with the physical address of each page. */
void *memAllocDma(int size, unsigned *pages)
{
	void *p = g_dmaMemAllocCallback(size, pages);

	if (p)
		memset(p, 0, size);
	return p;
}

int memFreeDma(void *p, int size)
{
	return p && g_dmaMemFreeCallback(p, size) < 0 ? -1 : 0;
}

int memDmaMemAllocate(void)
{
	int i;

	g_mpegWork_addr = memAllocDma(g_mpegWork_size, g_mpegWork_physTable);
	if (!g_mpegWork_addr)
		return -1;
	g_vibuf_addr = memAllocDma(g_vibuf_size, g_vibuf_physTable);
	if (!g_vibuf_addr)
		return -1;
	for (i = 0; i < VO_BUF_SIZE; i++) {
		g_vodata_addr[i] = memAllocDma(g_vodata_size, g_vodata_physTable[i]);
		if (!g_vodata_addr[i])
			return -1;
	}
	g_packet_addr = memAllocDma(g_packet_size, g_packet_physTable);
	if (!g_packet_addr)
		return -1;
	g_dmatag_addr = memAllocDma(g_dmatag_size, g_dmatag_physTable);
	if (!g_dmatag_addr)
		return -1;
	mpegWork = g_mpegWork_addr;
	viBufData = g_vibuf_addr;
	for (i = 0; i < VO_BUF_SIZE; i++)
		voBufData[i] = g_vodata_addr[i];
	return 0;
}

int memDmaMemFree(void)
{
	int i;

	if (memFreeDma(g_mpegWork_addr, g_mpegWork_size) < 0)
		return -1;
	g_mpegWork_addr = NULL;
	if (memFreeDma(g_vibuf_addr, g_vibuf_size) < 0)
		return -1;
	g_vibuf_addr = NULL;
	for (i = 0; i < VO_BUF_SIZE; i++) {
		if (memFreeDma(g_vodata_addr[i], g_vodata_size) < 0)
			return -1;
		g_vodata_addr[i] = NULL;
	}
	if (memFreeDma(g_packet_addr, g_packet_size) < 0)
		return -1;
	g_packet_addr = NULL;
	if (memFreeDma(g_dmatag_addr, g_dmatag_size) < 0)
		return -1;
	g_dmatag_addr = NULL;
	return 0;
}

/* The physical address of p, in the DMA area that starts at area and has these pages. */
unsigned memGetPhysAddr(const unsigned *pages, void *area, void *p)
{
	int offset = (unsigned char *)p - (unsigned char *)area;

	return pages[offset / DMA_PAGE_SIZE] + (offset & (DMA_PAGE_SIZE - 1));
}

unsigned memGetPhysAddrForDmaTag(void *p)
{
	return memGetPhysAddr(g_dmatag_physTable, g_dmatag_addr, p);
}

/*
 * Returns where the next tag goes: at tag, or, when it is the last quadword of its page, which gets
 * a NEXT tag, at the start of the page before.
 */
static unsigned *nextTag(unsigned *tag)
{
	unsigned *next = tag + QWORD_WORDS - 2 * DMA_PAGE_WORDS;

	if ((unsigned)(tag + QWORD_WORDS) & (DMA_PAGE_SIZE - 1))
		return tag;
	tag[0] = DMA_TAG_ID(PS2_DMATAG_NEXT);
	tag[1] = memGetPhysAddrForDmaTag(next);
	return next;
}

/*
 * Appends REF tags for size bytes at p, split at page boundaries, from an output picture (video) or from the
 * packet area.
 */
static void appendTags(unsigned char *p, int size, int video, int index)
{
	unsigned *tag = g_dmatag_pointer;

	while (size > 0) {
		int chunk;
		tag = nextTag(tag);
		chunk = DMA_PAGE_SIZE - ((unsigned)p & (DMA_PAGE_SIZE - 1));
		if (size < chunk)
			chunk = size;
		size -= chunk;
		tag[0] = DMA_TAG_ID(PS2_DMATAG_REF) | (chunk / QWORD_SIZE);
		if (video)
			tag[1] = memGetPhysAddr(g_vodata_physTable[index], g_vodata_addr[index], p);
		else
			tag[1] = memGetPhysAddr(g_packet_physTable, g_packet_addr, p);
		tag += QWORD_WORDS;
		p += chunk;
	}
	g_dmatag_pointer = tag;
}

/*
 * A packet is a list of parts: runs of quadwords in the packet area, or blocks of an output
 * picture (video[n] set) that the DMA chain references in place.
 */
#define BEGIN_PART() { addresses[n] = &packet[pos]; video[n] = 0; lengths[n] = 0; }
#define END_PART() { if (lengths[n] > 0) n++; }
#define NEXT_QW() { pos++; lengths[n]++; }
#define QW (&packet[pos])

/*
 * Builds the packet that draws a width x height picture centered on the screen, cut to the screen
 * size; with PACKET_UPLOAD_AND_DRAW it first uploads the blocks of the picture that are on the
 * screen.
 */
static void makePacket(int mode, MovieQword *packet, int *size, int *parts, MovieQword **addresses, int *video,
    int *lengths, MovieQword *src, int width, int height)
{
	typedef struct {
		unsigned x, y;
	} __attribute__((aligned(8))) TransferPosition;
	unsigned bw = MACROBLOCK_SIZE, bh = MACROBLOCK_SIZE;
	int left, top, right, bottom; /* the blocks on the screen */
	int n = 0, pos, x, y;
	int blocksX, blocksY;
	int screenBlocksX, screenBlocksY;
	int base = PICTURE_TBP, zbp = ZBUF_FBP;
	int pitch = SCREEN_WIDTH, lines = SCREEN_HEIGHT;
	unsigned tbw = GS_BUFFER_WIDTH(pitch);
	MovieQword *tag;
	MovieRect uv, screen;

	blocksX = width / bw;
	blocksY = height / bh;
	screenBlocksX = pitch / bw;
	screenBlocksY = lines / bh;
	left = (blocksX - screenBlocksX) / 2;
	top = (blocksY - screenBlocksY) / 2;
	right = left + screenBlocksX;
	bottom = top + screenBlocksY;
	n = pos = 0;
	if (mode == PACKET_UPLOAD_AND_DRAW) {
		BEGIN_PART();
		DIRECT(QW, 1 + UPLOAD_REGS);
		NEXT_QW();
		AD_HEADER(tag, QW, UPLOAD_REGS, 0);
		NEXT_QW();
		SET_AD(QW, PS2_GS_SETREG_BITBLTBUF(0, 0, 0, PICTURE_TBP, tbw, PS2_GS_PSMCT32), PS2_GS_BITBLTBUF);
		NEXT_QW();
		SET_AD(QW, PS2_GS_SETREG_TRXREG(bw, bh), PS2_GS_TRXREG);
		NEXT_QW();
		END_PART();
		/* The picture is stored block after block, column by column. */
		for (x = 0; x < blocksX; x++) {
			for (y = 0; y < blocksY; y++) {
				if (x >= left && x < right && y >= top && y < bottom) {
					TransferPosition dest;
					unsigned qwc;
					BEGIN_PART();
					qwc = bw * bh / (QWORD_SIZE / VO_PIXEL_BYTES);
					dest.x = bw * (x - left);
					dest.y = bh * (y - top);
					DIRECT(QW, 1 + UPLOAD_REGS + 1 + qwc); /* GIF tags, registers and the image */
					NEXT_QW();
					AD_HEADER(tag, QW, UPLOAD_REGS, 0);
					NEXT_QW();
					SET_AD(QW, PS2_GS_SETREG_TRXPOS(0, 0, dest.x, dest.y, PS2_GS_TRXPOS_DIR_LR_UD),
					    PS2_GS_TRXPOS);
					NEXT_QW();
					SET_AD(QW, GS_TRXDIR_UPLOAD, PS2_GS_TRXDIR);
					NEXT_QW();
					IMAGE_HEADER(tag, QW, qwc);
					NEXT_QW();
					END_PART();
					addresses[n] = src;
					video[n] = 1;
					lengths[n] = qwc;
					END_PART();
				}
				src = (MovieQword *)((unsigned char *)src + bw * bh * VO_PIXEL_BYTES);
			}
		}
	}
	{
		int w = width <= pitch ? width : pitch, h = height <= lines ? height : lines;
		/* Where the picture starts in the texture, plus half a texel. */
		uv.x = GS_FIXED(bw * (-left >= 0 ? -left : 0)) + GS_FIXED(1) / 2;
		uv.y = GS_FIXED(bh * (-top >= 0 ? -top : 0)) + GS_FIXED(1) / 2;
		uv.w = GS_FIXED(w);
		uv.h = GS_FIXED(h);
		screen.x = GS_FIXED(GS_XY_CENTER - w / 2);
		screen.y = GS_FIXED(GS_XY_CENTER - h / 2);
		screen.w = GS_FIXED(w);
		screen.h = GS_FIXED(h);
	}
	BEGIN_PART();
	DIRECT(QW, 1 + DRAW_REGS);
	NEXT_QW();
	AD_HEADER(tag, QW, DRAW_REGS, 1);
	NEXT_QW();
	SET_AD(QW, 0, PS2_GS_TEXFLUSH);
	NEXT_QW();
	SET_AD(QW, GS_CLAMP_REPEAT, PS2_GS_CLAMP_1);
	NEXT_QW();
	SET_AD(QW, GS_TEST_OFF, PS2_GS_TEST_1);
	NEXT_QW();
	SET_AD(QW, PS2_GS_SETREG_ZBUF(zbp, ZBUF_PSMZ32, PS2_GS_ZBUF_ZMSK_MASK), PS2_GS_ZBUF_1);
	NEXT_QW();
	CLEAR_QW(QW);
	if (mode == PACKET_UPLOAD_AND_DRAW || mode == PACKET_DRAW)
		QW->reg[0] = GS_TEX1_NEAREST;
	else
		QW->reg[0] = GS_TEX1_LINEAR;
	QW->reg[1] = PS2_GS_TEX1_1;
	NEXT_QW();
	SET_AD(QW,
	    PS2_GS_SETREG_TEX0(base, (unsigned)(pitch >> GS_BUFFER_UNIT_LOG2), PS2_GS_PSMCT32, GS_LOG2_1024,
	        GS_LOG2_1024, PS2_GS_TEX_TCC_RGB, PS2_GS_TEX_TFX_DECAL, 0, 0, 0, 0, 0),
	    PS2_GS_TEX0_1);
	NEXT_QW();
	SET_AD(QW, GS_SPRITE_PRIM(PS2_GS_PRIM_TME_ON, PS2_GS_PRIM_ABE_OFF, PS2_GS_PRIM_FST_UV), PS2_GS_PRIM);
	NEXT_QW();
	SET_AD(QW, XY(uv.x, uv.y), PS2_GS_UV);
	NEXT_QW();
	SET_AD(QW, XYZ(screen.x, screen.y), PS2_GS_XYZ2);
	NEXT_QW();
	SET_AD(QW, XY(uv.x + uv.w, uv.y + uv.h), PS2_GS_UV);
	NEXT_QW();
	SET_AD(QW, XYZ(screen.x + screen.w, screen.y + screen.h), PS2_GS_XYZ2);
	NEXT_QW();
	END_PART();
	*parts = n;
	*size = pos;
}
#undef QW

/*
 * Each macroblock of a picture is uploaded in two parts; the setup and the drawing of a packet
 * take at most three more, and 13 are reserved.
 */
#define MAX_PARTS (VO_MAX_MACROBLOCKS * 2 + 13)

/* Builds the packets and the chains of g_chain for pictures of width x height. */
void memMakeDmaTag(int width, int height)
{
	MovieQword *addresses[MAX_PARTS];
	int lengths[MAX_PARTS], video[MAX_PARTS];
	int size, count, i, j, k;

	g_packet_pointer = (MovieQword *)g_packet_addr;
	g_dmatag_pointer = (unsigned *)(g_dmatag_addr + g_dmatag_size - DMA_PAGE_SIZE);
	for (i = 0; i < VO_BUF_SIZE; i++) {
		for (j = 0; j < CHAINS_PER_PICTURE; j++) {
			unsigned *tag;
			int mode = j;
			if (i == REDRAW_FILTERED && j == CHAIN_REDRAW)
				mode = PACKET_DRAW_FILTERED;
			makePacket(mode, g_packet_pointer, &size, &count, addresses, video, lengths,
			    (MovieQword *)g_vodata_addr[i], width, height);
			g_packet_pointer += size;
			g_chain[i][j].start = g_dmatag_pointer;
			for (k = 0; k < count; k++)
				appendTags((unsigned char *)addresses[k], lengths[k] * QWORD_SIZE, video[k], i);
			tag = nextTag(g_dmatag_pointer);
			tag[0] = DMA_TAG_ID(PS2_DMATAG_RET);
			tag[1] = 0;
			g_dmatag_pointer = tag + QWORD_WORDS;
		}
	}
}
