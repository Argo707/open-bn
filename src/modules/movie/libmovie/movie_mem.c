/*
 * DMA memory of the player (MPEG work area, input buffer, the three output pictures, packets
 * and DMA tags) and the DMA chains that upload a decoded picture to the GS and draw it.
 */

#include "movie_gif.h"
#include <stdio.h>
#include "movie_data.h"
#include "movie_mem.h"
#include "lib/ps2dev_ext.h"
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>

/*
 * GS memory: the Z buffer starts at page 280, after two 640x448 32-bit frame buffers (140 pages
 * each), and as a 32-bit buffer would take pages 280-419. The picture is uploaded at page 350
 * (PICTURE_FBP), inside that area: the packets of the movie set ZMSK and turn the depth test off,
 * so they never write the Z buffer.
 */
#define ZBUF_FBP 280
#define ZBUF_TBP (ZBUF_FBP * GS_BLOCKS_PER_PAGE) /* the Z buffer as a block address */
#define ZBUF_PSMZ32 0 /* PSMZ32 in the 4-bit PSM field of ZBUF */
#define PICTURE_FBP 350
#define PICTURE_TBP (PICTURE_FBP * GS_BLOCKS_PER_PAGE)

/* The sizes of the DMA areas, in pages. */
#define PACKET_PAGES 80
#define DMATAG_PAGES 64
#define VIBUF_PAGES 256

/* The registers of the A+D writes of makePacket. */
#define DRAW_REGS 11
#define TEST_REGS 8

MovieChain g_chain[VO_BUF_SIZE][CHAINS_PER_PICTURE];
int g_vodata_memFd[VO_BUF_SIZE], g_packet_memFd, g_dmatag_memFd, g_mpegWork_memFd, g_vibuf_memFd;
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
int dbg_alloc_flg = 0; /* lets allocDma use the allocation callback */

/*
 * Allocates size bytes of DMA memory, from the callback if there is one or from /dev/ps2mem,
 * and fills pages with the physical address of each page.
 */
static void *allocDma(int size, int *fd, unsigned *pages)
{
	void *p;

	if (g_dmaMemAllocCallback && dbg_alloc_flg)
		p = g_dmaMemAllocCallback(size, pages);
	else {
		*fd = open("/dev/ps2mem", O_RDWR);
		if (*fd < 0)
			return NULL;
		p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, *fd, 0);
		ioctl(*fd, PS2IOC_PHYSADDR, pages);
	}
	if (p == MAP_FAILED || p == NULL)
		return NULL;
	memset(p, 0, size);
	return p;
}

static int freeDma(void *p, int size, int fd)
{
	if (p) {
		if (g_dmaMemAllocCallback && dbg_alloc_flg) {
			if (g_dmaMemFreeCallback(p, size) >= 0)
				goto done;
			goto fail;
		} else {
			if (munmap(p, size) < 0)
				return -1;
			if (fd >= 0) {
				if (close(fd) >= 0)
					goto done;
				goto fail;
			}
		}
	}
	goto done;
fail:
	return -1;
done:
	return 0;
}

int memDmaMemAllocate(void)
{
	int i;

	dbg_alloc_flg = 1;
	g_mpegWork_memFd = -1;
	g_mpegWork_addr = allocDma(g_mpegWork_size, &g_mpegWork_memFd, g_mpegWork_physTable);
	if (!g_mpegWork_addr)
		return -1;
	dbg_alloc_flg = 1;
	g_vibuf_memFd = -1;
	g_vibuf_addr = allocDma(g_vibuf_size, &g_vibuf_memFd, g_vibuf_physTable);
	if (!g_vibuf_addr)
		return -1;
	dbg_alloc_flg = 1;
	for (i = 0; i < VO_BUF_SIZE; i++) {
		g_vodata_memFd[i] = -1;
		g_vodata_addr[i] = allocDma(g_vodata_size, &g_vodata_memFd[i], g_vodata_physTable[i]);
		if (!g_vodata_addr[i])
			return -1;
	}
	dbg_alloc_flg = 1;
	g_packet_addr = allocDma(g_packet_size, &g_packet_memFd, g_packet_physTable);
	if (!g_packet_addr)
		return -1;
	dbg_alloc_flg = 1;
	g_dmatag_addr = allocDma(g_dmatag_size, &g_dmatag_memFd, g_dmatag_physTable);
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

	dbg_alloc_flg = 1;
	if (freeDma(g_mpegWork_addr, g_mpegWork_size, g_mpegWork_memFd) < 0)
		return -1;
	g_mpegWork_addr = NULL;
	dbg_alloc_flg = 1;
	if (freeDma(g_vibuf_addr, g_vibuf_size, g_vibuf_memFd) < 0)
		return -1;
	g_vibuf_addr = NULL;
	dbg_alloc_flg = 1;
	for (i = 0; i < VO_BUF_SIZE; i++) {
		if (freeDma(g_vodata_addr[i], g_vodata_size, g_vodata_memFd[i]) < 0)
			return -1;
		g_vodata_addr[i] = NULL;
	}
	dbg_alloc_flg = 1;
	if (freeDma(g_packet_addr, g_packet_size, g_packet_memFd) < 0)
		return -1;
	g_packet_addr = NULL;
	dbg_alloc_flg = 1;
	if (freeDma(g_dmatag_addr, g_dmatag_size, g_dmatag_memFd) < 0)
		return -1;
	g_dmatag_addr = NULL;
	return 0;
}

unsigned memGetPhysAddrForVobufdata(void *p, int picture)
{
	int offset = (unsigned char *)p - g_vodata_addr[picture];

	return g_vodata_physTable[picture][offset / DMA_PAGE_SIZE] + (offset & (DMA_PAGE_SIZE - 1));
}

unsigned memGetPhysAddrForPacket(void *p)
{
	int offset = (unsigned char *)p - g_packet_addr;

	return g_packet_physTable[offset / DMA_PAGE_SIZE] + (offset & (DMA_PAGE_SIZE - 1));
}

unsigned memGetPhysAddrForDmaTag(void *p)
{
	int offset = (unsigned char *)p - g_dmatag_addr;

	return g_dmatag_physTable[offset / DMA_PAGE_SIZE] + (offset & (DMA_PAGE_SIZE - 1));
}

/*
 * Appends REF tags for size bytes at p, split at page boundaries, from an output picture (video) or from the
 * packet area. The tags fill a page from its start; the last quadword of a page holds a NEXT tag
 * to the start of the page before it.
 */
static void appendTags(unsigned char *p, int size, int video, int index)
{
	unsigned *tag = g_dmatag_pointer;

	while (size > 0) {
		int chunk;
		if (!((unsigned)(tag + QWORD_WORDS) & (DMA_PAGE_SIZE - 1))) {
			unsigned *next = tag + QWORD_WORDS - 2 * DMA_PAGE_WORDS;
			tag[0] = DMA_TAG_ID(PS2_DMATAG_NEXT);
			tag[1] = memGetPhysAddrForDmaTag(next);
			tag = next;
		}
		chunk = DMA_PAGE_SIZE - ((unsigned)p & (DMA_PAGE_SIZE - 1));
		if (size < chunk)
			chunk = size;
		size -= chunk;
		tag[0] = DMA_TAG_ID(PS2_DMATAG_REF) | (chunk / QWORD_SIZE);
		if (video)
			tag[1] = memGetPhysAddrForVobufdata(p, index);
		else
			tag[1] = memGetPhysAddrForPacket(p);
		tag += QWORD_WORDS;
		p += chunk;
	}
	g_dmatag_pointer = tag;
}

/*
 * Each macroblock of a picture is uploaded in two parts; the setup, the drawing and the end of a
 * packet take at most three more, and 13 are reserved.
 */
#define MAX_PARTS (VO_MAX_MACROBLOCKS * 2 + 13)

/* Builds the packets and the chains of g_chain for pictures of width x height. */
void memMakeDmaTag(int width, int height)
{
	int counts[VO_BUF_SIZE][CHAINS_PER_PICTURE];
	MovieQword *addresses[VO_BUF_SIZE][CHAINS_PER_PICTURE][MAX_PARTS];
	int lengths[VO_BUF_SIZE][CHAINS_PER_PICTURE][MAX_PARTS], video[VO_BUF_SIZE][CHAINS_PER_PICTURE][MAX_PARTS];
	int size, i, j, k;

	g_packet_pointer = (MovieQword *)g_packet_addr;
	g_dmatag_pointer = (unsigned *)(g_dmatag_addr + g_dmatag_size - DMA_PAGE_SIZE);
	for (i = 0; i < VO_BUF_SIZE; i++) {
		for (j = 0; j < CHAINS_PER_PICTURE; j++) {
			int mode = j;
			if (i == REDRAW_FILTERED && j == CHAIN_REDRAW)
				mode = PACKET_DRAW_FILTERED;
			makePacket(0, mode, g_packet_pointer, &size, &counts[i][j], addresses[i][j], video[i][j],
			    lengths[i][j], (MovieQword *)g_vodata_addr[i], width, height, MACROBLOCK_SIZE,
			    MACROBLOCK_SIZE);
			g_packet_pointer += size;
		}
	}
	for (i = 0; i < VO_BUF_SIZE; i++) {
		for (j = 0; j < CHAINS_PER_PICTURE; j++) {
			unsigned *tag;
			g_chain[i][j].start = g_dmatag_pointer;
			for (k = 0; k < counts[i][j]; k++) {
				if (lengths[i][j][k] > 0)
					appendTags((unsigned char *)addresses[i][j][k], lengths[i][j][k] * QWORD_SIZE,
					    video[i][j][k], i);
			}
			tag = g_dmatag_pointer;
			if (!((unsigned)(tag + QWORD_WORDS) & (DMA_PAGE_SIZE - 1))) {
				unsigned *next = tag + QWORD_WORDS - 2 * DMA_PAGE_WORDS;
				tag[0] = DMA_TAG_ID(PS2_DMATAG_NEXT);
				tag[1] = memGetPhysAddrForDmaTag(next);
				tag = next;
			}
			tag[0] = DMA_TAG_ID(PS2_DMATAG_RET);
			tag[1] = 0;
			tag += QWORD_WORDS;
			g_dmatag_pointer = tag;
		}
	}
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
 * screen. With dma, the packet carries its own CNT, REF and END tags.
 */
void makePacket(int dma, int mode, MovieQword *packet, int *size, int *parts, MovieQword **addresses, int *video,
    int *lengths, MovieQword *src, int width, int height, unsigned blockWidth, unsigned blockHeight)
{
	typedef struct {
		unsigned x, y;
	} __attribute__((aligned(8))) TransferPosition;
	unsigned bw = blockWidth, bh = blockHeight;
	int left, top, right, bottom; /* the blocks on the screen */
	int n = 0, pos, x, y;
	int blocksX, blocksY;
	int screenBlocksX, screenBlocksY;
	int base = PICTURE_TBP, zbp = ZBUF_FBP;
	int pitch = SCREEN_WIDTH, lines = SCREEN_HEIGHT;
	unsigned tbw = GS_BUFFER_WIDTH(pitch);
	MovieQword *tag, *dmaTag;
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
		if (dma) {
			DMA_TAG(dmaTag, QW, PS2_DMATAG_CNT, 1 + 1 + UPLOAD_REGS);
			NEXT_QW();
		}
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
					if (dma) {
						DMA_TAG(dmaTag, QW, PS2_DMATAG_CNT, 1 + 1 + UPLOAD_REGS + 1);
						NEXT_QW();
					}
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
					addresses[n] = QW;
					lengths[n] = 0;
					video[n] = 0;
					if (dma) {
						CLEAR_QW(QW);
						QW->word[0] = DMA_TAG_ID(PS2_DMATAG_REF);
						QW->half[0] = qwc;
						QW->word[1] = (unsigned)src;
						NEXT_QW();
					} else {
						addresses[n] = src;
						video[n] = 1;
						lengths[n] = qwc;
					}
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
	addresses[n] = QW;
	lengths[n] = 0;
	video[n] = 0;
	if (dma) {
		DMA_TAG(dmaTag, QW, PS2_DMATAG_CNT, 1 + 1 + DRAW_REGS);
		NEXT_QW();
	}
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
	addresses[n] = QW;
	lengths[n] = 0;
	video[n] = 0;
	if (dma) {
		DMA_TAG(dmaTag, QW, PS2_DMATAG_END, 0);
		NEXT_QW();
	}
	END_PART();
	*parts = n;
	*size = pos;
}
#undef QW

/* Draws an untextured green sprite of half the given size in the center of the screen. */
void makeTestPacketWithoutDmaTag(MovieQword *packet, int *size, int w, int h)
{
	unsigned base = ZBUF_TBP,
	         pitch = GS_BUFFER_WIDTH(SCREEN_WIDTH); /* TEX0 is not used: the sprite is untextured */
	MovieQword *tag;
	MovieRect rect;
	int pos = 0;

	rect.x = GS_FIXED(GS_XY_CENTER - w / 4);
	rect.y = GS_FIXED(GS_XY_CENTER - h / 4);
	rect.w = GS_FIXED(w / 2);
	rect.h = GS_FIXED(h / 2);
	DIRECT(&packet[pos], 1 + TEST_REGS);
	pos++;
	AD_HEADER(tag, &packet[pos], TEST_REGS, 1);
	pos++;
	SET_AD(&packet[pos], 0, PS2_GS_TEXFLUSH);
	pos++;
	SET_AD(&packet[pos], GS_TEX1_LINEAR, PS2_GS_TEX1_1);
	pos++;
	SET_AD(&packet[pos],
	    PS2_GS_SETREG_TEX0(base, pitch, PS2_GS_PSMCT32, GS_LOG2_1024, GS_LOG2_1024, PS2_GS_TEX_TCC_RGB,
	        PS2_GS_TEX_TFX_DECAL, 0, 0, 0, 0, 0),
	    PS2_GS_TEX0_1);
	pos++;
	SET_AD(&packet[pos], GS_SPRITE_PRIM(PS2_GS_PRIM_TME_OFF, PS2_GS_PRIM_ABE_OFF, PS2_GS_PRIM_FST_STQ),
	    PS2_GS_PRIM);
	pos++;
	SET_AD(&packet[pos], PS2_GS_SETREG_RGBAQ(0, 255, 0, GS_ALPHA_ONE, GS_Q_ONE), PS2_GS_RGBAQ);
	pos++;
	SET_AD(&packet[pos], XYZ(rect.x, rect.y), PS2_GS_XYZ2);
	pos++;
	SET_AD(&packet[pos], PS2_GS_SETREG_RGBAQ(0, 255, 0, GS_ALPHA_ONE, GS_Q_ONE), PS2_GS_RGBAQ);
	pos++;
	SET_AD(&packet[pos], XYZ(rect.x + rect.w, rect.y + rect.h), PS2_GS_XYZ2);
	pos++;
	*size = pos;
}

/* Writes count quadwords of DMA tags to the file name, one per line. */
void DbgPrintTag(const char *name, unsigned *tag, int count)
{
	int i, j;
	FILE *f = fopen(name, "wt");

	fprintf(f, "-------------- DbgPrintTag : tag = %x -------------\n", (unsigned)tag);
	for (i = 0; i < count; i++) {
		fprintf(f, "[%02d] ", i);
		fprintf(f, "\t");
		for (j = 0; j < QWORD_WORDS; j++, tag++)
			fprintf(f, "0x%08x, ", *tag);
		fprintf(f, "\n");
	}
	fclose(f);
}
