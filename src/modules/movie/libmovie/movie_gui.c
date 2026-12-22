/*
 * The control panel of the player (see movie_gui.h). Its three TIM2 textures are uploaded once;
 * every change rebuilds the packet of the panel and the DMA chain that sends it.
 */

#include "movie_gif.h"
#include "movie_data.h"
#include "movie_tim2.h"
#include "movie_gui.h"
#include "movie_mem.h"
#include "lib/ps2dev_ext.h"
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>

/* The color of a button; level scales the FIX of its shading layers (GS_ALPHA_ONE = 1.0). */
typedef struct {
	float r, g, b, a, level;
} GuiColor;
typedef MovieRect GuiRect;
/* A rectangle of a texture, in texels. */
typedef struct {
	int u, v, u2, v2;
} GuiUV;
/* A texture and its GS block addresses. */
typedef struct {
	MovieTexture image;
	int base, clut;
} GuiTexture;
typedef struct {
	unsigned char *tag;
} GuiChain;

/*
 * The textures: a white one drawn with its alpha, and the concave and convex shadings that are
 * subtracted from and added to the frame to make the buttons look raised (swapped when pressed).
 */
enum {
	GUI_TEX_WHITE,
	GUI_TEX_CONCAVE,
	GUI_TEX_CONVEX,
	GUI_TEX_COUNT
};
/* The first GS block of the textures; each takes GUI_TEX_BLOCKS blocks, starting with its CLUT. */
#define GUI_CLUT_TBP 15680
#define GUI_CLUT_BLOCKS 4
#define GUI_TEX_BLOCKS 160

/* The two uploads of a texture, in order. */
enum {
	PLANE_CLUT,
	PLANE_IMAGE,
	PLANE_COUNT
};

/* The controls of the progress bar and the clock. */
enum {
	GUI_CONTROL_TRACK,
	GUI_CONTROL_TRACK_LEFT,
	GUI_CONTROL_TRACK_RIGHT,
	GUI_CONTROL_COLON1,
	GUI_CONTROL_COLON2,
	GUI_CONTROL_COUNT
};
#define TRACK_X 176 /* the left end of the track on the screen */
#define TRACK_WIDTH 288

/* The fade of the whole panel: panelAlpha moves by PANEL_FADE_STEP up to GS_ALPHA_ONE. */
enum {
	FADE_NONE,
	FADE_IN,
	FADE_OUT
};
#define PANEL_FADE_STEP 8

/* The flash of a button: its color goes to FlashColor, then back to its state color. */
enum {
	FLASH_NONE,
	FLASH_DOWN,
	FLASH_BACK
};

/* The limits of the panel packet, in quadwords, and of its DMA segments. */
#define GUI_PACKET_QWORDS 1024
#define GUI_MAX_SEGMENTS 256

/* The DMA areas: two packet and tag buffers used in turn, and one buffer per texture, in pages. */
#define GUI_BUFFERS 2
#define GUI_PACKET_PAGES 4
#define GUI_DMATAG_PAGES 1
#define GUI_TEX_PAGES 8

/* The chains: g_gui_chain[GUI_CHAIN_FULL] uploads the textures first, GUI_CHAIN_DRAW only draws. */
enum {
	GUI_CHAIN_FULL,
	GUI_CHAIN_DRAW,
	GUI_CHAIN_COUNT
};

#define CLOCK_FIELDS 3 /* hours, minutes, seconds */

/*
 * The A+D registers of the packet: the texture state (TEXFLUSH, TEX1_1, ALPHA_1, TEX0_1), a
 * textured sprite, a two-digit number (two sprites), an untextured sprite, the drawing setup
 * (CLAMP_1, TEST_1) and the setup of an upload (BITBLTBUF and TRXREG, or TRXPOS and TRXDIR).
 */
#define TEXTURE_REGS 4
#define SPRITE_REGS 7
#define NUMBER_REGS (2 * SPRITE_REGS)
#define RECT_REGS 5
#define SETUP_REGS 2

/* Colors of the controls: the bar on the white texture, the clock, full intensity. */
#define TRACK_GRAY 96
#define CLOCK_R 30
#define CLOCK_G 75
#define CLOCK_B 113
#define GUI_WHITE 255
const GuiColor FlashColor = { 0, 0, 0, 0, 0 };
const GuiColor EnableColor = { 60, 150, 227, GS_ALPHA_ONE, GS_ALPHA_ONE },
               DisableColor = { 64, 64, 64, GS_ALPHA_ONE, GS_ALPHA_ONE / 2 };
const int FlushMSec = 300; /* the length of a flash */
#define FRAMES_PER_SECOND 60.0f
#define FLASH_HALF_FRAMES ((float)FlushMSec * FRAMES_PER_SECOND / 1000.0f * 0.5f) /* each half of a flash */
const int BUTTON_POSX[] = { 166, 204, 250, 299, 353, 396, 439 };
/* g_gui_packet_index and g_gui_dmatag_index select the packet and tag buffers in use. */
unsigned char *g_gui_packet_addr[GUI_BUFFERS];
int g_gui_packet_memFd[GUI_BUFFERS];
unsigned g_gui_packet_physTable[GUI_BUFFERS][GUI_PACKET_PAGES];
unsigned char *g_gui_dmatag_addr[GUI_BUFFERS];
int g_gui_dmatag_memFd[GUI_BUFFERS];
unsigned g_gui_dmatag_physTable[GUI_BUFFERS][GUI_DMATAG_PAGES];
unsigned char *g_gui_tex_addr[GUI_TEX_COUNT];
int g_gui_tex_memFd[GUI_TEX_COUNT];
unsigned g_gui_tex_physTable[GUI_TEX_COUNT][GUI_TEX_PAGES];
GuiTexture g_gui_texinfo[GUI_TEX_COUNT];
GuiChain g_gui_chain[GUI_CHAIN_COUNT];
static GuiRect buttons[GUI_BUTTON_COUNT], controls[GUI_CONTROL_COUNT], digits[CLOCK_FIELDS];
static GuiColor fadeStep;
static int buttonEnabled[GUI_BUTTON_COUNT], buttonPressed[GUI_BUTTON_COUNT];
static GuiColor buttonColors[GUI_BUTTON_COUNT];
char strFileName[GUI_TEX_COUNT][256] = {
	"/opt0/bn/script/movie/texture/white9.tm2", /* GUI_TEX_WHITE */
	"/opt0/bn/script/movie/texture/ou9.tm2", /* GUI_TEX_CONCAVE */
	"/opt0/bn/script/movie/texture/totu9.tm2", /* GUI_TEX_CONVEX */
};
int g_gui_packet_size = GUI_PACKET_PAGES * DMA_PAGE_SIZE;
unsigned char *g_gui_packet_pointer[GUI_BUFFERS] = { NULL, NULL };
int g_gui_packet_index = 0;
int g_gui_dmatag_size = GUI_DMATAG_PAGES * DMA_PAGE_SIZE;
unsigned *g_gui_dmatag_pointer[GUI_BUFFERS] = { NULL, NULL };
int g_gui_dmatag_index = 0;
int g_gui_tex_size = GUI_TEX_PAGES * DMA_PAGE_SIZE;
static int chainIndex = 0; /* GUI_CHAIN_FULL until the first frame is sent, then GUI_CHAIN_DRAW */
static int firstDrawSegment = 0;
GuiUV iNumberUVTable[] = {
	{ 1, 1, 17, 17 }, /* 0 */
	{ 18, 1, 35, 17 }, /* 1 */
	{ 36, 1, 53, 17 }, /* 2 */
	{ 54, 1, 71, 17 }, /* 3 */
	{ 72, 1, 89, 17 }, /* 4 */
	{ 90, 1, 107, 17 }, /* 5 */
	{ 108, 1, 125, 17 }, /* 6 */
	{ 126, 1, 143, 17 }, /* 7 */
	{ 144, 1, 161, 17 }, /* 8 */
	{ 162, 1, 179, 17 }, /* 9 */
};
GuiUV iBtnUVTable[] = {
	{ 1, 21, 31, 39 }, /* GUI_BUTTON_SLOW_REVERSE */
	{ 32, 21, 62, 39 }, /* GUI_BUTTON_SLOW_FORWARD */
	{ 339, 1, 385, 46 }, /* GUI_BUTTON_FAST_REVERSE */
	{ 386, 1, 432, 46 }, /* GUI_BUTTON_FAST_FORWARD */
	{ 198, 1, 244, 46 }, /* GUI_BUTTON_PLAY */
	{ 245, 1, 291, 46 }, /* GUI_BUTTON_PAUSE */
	{ 292, 1, 338, 46 }, /* GUI_BUTTON_STOP */
};
GuiUV iObjUVTable[] = {
	{ 455, 18, 457, 25 }, /* GUI_CONTROL_TRACK */
	{ 434, 18, 454, 25 }, /* GUI_CONTROL_TRACK_LEFT */
	{ 458, 18, 478, 25 }, /* GUI_CONTROL_TRACK_RIGHT */
	{ 180, 1, 197, 17 }, /* GUI_CONTROL_COLON1 */
	{ 180, 1, 197, 17 }, /* GUI_CONTROL_COLON2 */
};
static int cursor = 0, shown = 0;
static unsigned clockTime[CLOCK_FIELDS] = { 0, 0, 0 };
static float progress = 0; /* 0 to 1 */
static int panelAlpha = 0, panelFade = 0, dirty = 0, flashPhase = 0, flashButton = 0;
static GuiColor flashTarget = { 255, 0, 0, GS_ALPHA_ONE, GS_ALPHA_ONE };

static void resetGui(int rebuild);
static int startAnim(int i);
static int loadTexture(int i, void *data);
/* Allocates DMA memory as movie_mem.c does, always from the callback when there is one. */
static void *allocDma(int size, int *fd, unsigned *pages)
{
	void *p;

	if (g_dmaMemAllocCallback)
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
		if (g_dmaMemAllocCallback) {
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

static unsigned packetPhys(unsigned char *p, int i)
{
	int offset = p - g_gui_packet_addr[i];

	return g_gui_packet_physTable[i][offset / DMA_PAGE_SIZE] + (offset & (DMA_PAGE_SIZE - 1));
}

static unsigned tagPhys(unsigned char *p, int i)
{
	int offset = p - g_gui_dmatag_addr[i];

	return g_gui_dmatag_physTable[i][offset / DMA_PAGE_SIZE] + (offset & (DMA_PAGE_SIZE - 1));
}

static unsigned texturePhys(unsigned char *p, int i)
{
	int offset = p - g_gui_tex_addr[i];

	return g_gui_tex_physTable[i][offset / DMA_PAGE_SIZE] + (offset & (DMA_PAGE_SIZE - 1));
}

int movieguiDmaMemAllocate(void)
{
	int i, base, clut, invalidFd;

	for (i = 0; i < GUI_BUFFERS; i++) {
		g_gui_packet_addr[i] = allocDma(g_gui_packet_size, &g_gui_packet_memFd[i], g_gui_packet_physTable[i]);
		if (!g_gui_packet_addr[i])
			return -1;
	}
	for (i = 0; i < GUI_BUFFERS; i++) {
		g_gui_dmatag_addr[i] = allocDma(g_gui_dmatag_size, &g_gui_dmatag_memFd[i], g_gui_dmatag_physTable[i]);
		if (!g_gui_dmatag_addr[i])
			return -1;
	}
	for (i = 0, invalidFd = -1, base = GUI_CLUT_TBP + GUI_CLUT_BLOCKS, clut = GUI_CLUT_TBP; i < GUI_TEX_COUNT;
	    i++) {
		g_gui_tex_memFd[i] = invalidFd;
		g_gui_tex_addr[i] = allocDma(g_gui_tex_size, &g_gui_tex_memFd[i], g_gui_tex_physTable[i]);
		if (!g_gui_tex_addr[i])
			return -1;
		loadTexture(i, g_gui_tex_addr[i]);
		g_gui_texinfo[i].base = base;
		g_gui_texinfo[i].clut = clut;
		base += GUI_TEX_BLOCKS;
		clut += GUI_TEX_BLOCKS;
	}
	/* The two slow buttons are smaller. */
	for (i = 0; i < GUI_BUTTON_COUNT; i++) {
		buttons[i].x = SCREEN_X(BUTTON_POSX[i]);
		if (i < GUI_BUTTON_FAST_REVERSE) {
			buttons[i].y = SCREEN_Y(383);
			buttons[i].w = GS_FIXED(31);
			buttons[i].h = GS_FIXED(19);
		} else {
			buttons[i].y = SCREEN_Y(370);
			buttons[i].w = GS_FIXED(47);
			buttons[i].h = GS_FIXED(46);
		}
		buttonEnabled[i] = 1;
		buttonColors[i] = EnableColor;
		buttonPressed[i] = 0;
	}
	controls[GUI_CONTROL_TRACK].x = SCREEN_X(TRACK_X);
	controls[GUI_CONTROL_TRACK].y = SCREEN_Y(366);
	controls[GUI_CONTROL_TRACK].w = GS_FIXED(TRACK_WIDTH);
	controls[GUI_CONTROL_TRACK].h = GS_FIXED(8);
	controls[GUI_CONTROL_TRACK_LEFT].x = SCREEN_X(155);
	controls[GUI_CONTROL_TRACK_LEFT].y = SCREEN_Y(366);
	controls[GUI_CONTROL_TRACK_LEFT].w = GS_FIXED(21);
	controls[GUI_CONTROL_TRACK_LEFT].h = GS_FIXED(8);
	controls[GUI_CONTROL_TRACK_RIGHT].x = SCREEN_X(464);
	controls[GUI_CONTROL_TRACK_RIGHT].y = SCREEN_Y(366);
	controls[GUI_CONTROL_TRACK_RIGHT].w = GS_FIXED(21);
	controls[GUI_CONTROL_TRACK_RIGHT].h = GS_FIXED(8);
	controls[GUI_CONTROL_COLON1].x = SCREEN_X(284);
	controls[GUI_CONTROL_COLON1].y = SCREEN_Y(338);
	controls[GUI_CONTROL_COLON1].w = GS_FIXED(18);
	controls[GUI_CONTROL_COLON1].h = GS_FIXED(18);
	controls[GUI_CONTROL_COLON2].x = SCREEN_X(338);
	controls[GUI_CONTROL_COLON2].y = SCREEN_Y(338);
	controls[GUI_CONTROL_COLON2].w = GS_FIXED(18);
	controls[GUI_CONTROL_COLON2].h = GS_FIXED(18);
	/* Hours, minutes and seconds, two digits each. */
	digits[0].x = SCREEN_X(248);
	digits[0].y = SCREEN_Y(338);
	digits[0].w = GS_FIXED(36);
	digits[0].h = GS_FIXED(18);
	digits[1].x = SCREEN_X(302);
	digits[1].y = SCREEN_Y(338);
	digits[1].w = GS_FIXED(36);
	digits[1].h = GS_FIXED(18);
	digits[2].x = SCREEN_X(356);
	digits[2].y = SCREEN_Y(338);
	digits[2].w = GS_FIXED(36);
	digits[2].h = GS_FIXED(18);
	resetGui(1);
	chainIndex = GUI_CHAIN_FULL;
	panelAlpha = 0;
	cursor = GUI_BUTTON_PLAY;
	return 0;
}

int movieguiDmaMemFree(void)
{
	int i;

	for (i = 0; i < GUI_BUFFERS; i++) {
		if (freeDma(g_gui_packet_addr[i], g_gui_packet_size, g_gui_packet_memFd[i]) < 0)
			return -1;
		g_gui_packet_addr[i] = NULL;
	}
	for (i = 0; i < GUI_BUFFERS; i++) {
		if (freeDma(g_gui_dmatag_addr[i], g_gui_dmatag_size, g_gui_dmatag_memFd[i]) < 0)
			return -1;
		g_gui_dmatag_addr[i] = NULL;
	}
	for (i = 0; i < GUI_TEX_COUNT; i++) {
		if (freeDma(g_gui_tex_addr[i], g_gui_tex_size, g_gui_tex_memFd[i]) < 0)
			return -1;
		g_gui_tex_addr[i] = NULL;
	}
	return 0;
}

/* Returns the physical address of the chain of the panel, 0 when it is hidden, and swaps the buffers. */
unsigned movieguiGetPhysDmaTagOfGui(void)
{
	unsigned result = 0;
	GuiChain *chain = NULL;

	if (!shown)
		return 0;
	if (chainIndex == GUI_CHAIN_FULL)
		chain = &g_gui_chain[GUI_CHAIN_FULL];
	else if (chainIndex == GUI_CHAIN_DRAW)
		chain = &g_gui_chain[GUI_CHAIN_DRAW];
	if (chain)
		result = tagPhys(chain->tag, g_gui_dmatag_index);
	chainIndex = GUI_CHAIN_DRAW;
	g_gui_packet_index = !g_gui_packet_index;
	g_gui_dmatag_index = !g_gui_dmatag_index;
	return result;
}

/* Moves a component of the flashing button's color by a step, stopping at the target. */
#define ADVANCE_COLOR(target, field) \
 buttonColors[flashButton].field = \
  abs((int)((target).field - buttonColors[flashButton].field)) > abs((int)fadeStep.field) \
  ? buttonColors[flashButton].field + fadeStep.field : (target).field
/* Applies an action (GUI_ACTION_*), advances the fade and the flash, and rebuilds the panel. */
int movieguiUpdate(int action, int button)
{
	int i;

	for (i = 0; i < GUI_BUTTON_COUNT; i++)
		buttonPressed[i] = 0;
	switch (action) {
	case GUI_ACTION_HIDE:
		panelFade = FADE_OUT;
		break;
	case GUI_ACTION_SHOW:
		shown = 1;
		panelFade = FADE_IN;
		break;
	case GUI_ACTION_CURSOR_RIGHT:
		if (cursor < GUI_BUTTON_COUNT - 1 && !flashPhase) {
			cursor++;
			dirty = 1;
		}
		break;
	case GUI_ACTION_CURSOR_LEFT:
		if (cursor > 0 && !flashPhase) {
			cursor--;
			dirty = 1;
		}
		break;
	case GUI_ACTION_FLASH:
		if (!flashPhase)
			startAnim(button);
		break;
	case GUI_ACTION_PRESS:
		buttonPressed[button] = 1;
		dirty = 1;
		break;
	case GUI_ACTION_NONE:
	case GUI_ACTION_NOP:
		break;
	}
	switch (panelFade) {
	case FADE_NONE:
		break;
	case FADE_IN:
		if (panelAlpha < GS_ALPHA_ONE) {
			panelAlpha += PANEL_FADE_STEP;
			dirty = 1;
		} else
			panelFade = FADE_NONE;
		break;
	case FADE_OUT:
		if (panelAlpha > 0) {
			panelAlpha -= PANEL_FADE_STEP;
			dirty = 1;
		} else {
			panelFade = FADE_NONE;
			shown = 0;
		}
		break;
	}
	if (flashPhase) {
		if (flashPhase == FLASH_DOWN) {
			ADVANCE_COLOR(FlashColor, r);
			ADVANCE_COLOR(FlashColor, g);
			ADVANCE_COLOR(FlashColor, b);
			ADVANCE_COLOR(FlashColor, a);
			ADVANCE_COLOR(FlashColor, level);
			if (buttonColors[flashButton].r == FlashColor.r && buttonColors[flashButton].g == FlashColor.g
			    && buttonColors[flashButton].b == FlashColor.b
			    && buttonColors[flashButton].a == FlashColor.a
			    && buttonColors[flashButton].level == FlashColor.level) {
				float frames = FLASH_HALF_FRAMES;
				flashTarget = buttonEnabled[flashButton] != 1 ? DisableColor : EnableColor;
				fadeStep.r = (flashTarget.r - buttonColors[flashButton].r) / frames;
				fadeStep.g = (flashTarget.g - buttonColors[flashButton].g) / frames;
				fadeStep.b = (flashTarget.b - buttonColors[flashButton].b) / frames;
				fadeStep.a = (flashTarget.a - buttonColors[flashButton].a) / frames;
				fadeStep.level = (flashTarget.level - buttonColors[flashButton].level) / frames;
				flashPhase = FLASH_BACK;
			}
		} else if (flashPhase == FLASH_BACK) {
			ADVANCE_COLOR(flashTarget, r);
			ADVANCE_COLOR(flashTarget, g);
			ADVANCE_COLOR(flashTarget, b);
			ADVANCE_COLOR(flashTarget, a);
			ADVANCE_COLOR(flashTarget, level);
			if (buttonColors[flashButton].r == flashTarget.r && buttonColors[flashButton].g == flashTarget.g
			    && buttonColors[flashButton].b == flashTarget.b
			    && buttonColors[flashButton].a == flashTarget.a
			    && buttonColors[flashButton].level == flashTarget.level) {
				flashPhase = FLASH_NONE;
			}
		}
	}
	if (dirty == 1 && shown == 1)
		resetGui(1);
	dirty = 1; /* never cleared: the panel is rebuilt on every update while it is shown */
	return 0;
}
#undef ADVANCE_COLOR

int movieguiGetCursorOfGui(void)
{
	return cursor;
}

int movieguiIsShow(void)
{
	return shown;
}

/* Enables or disables a button; returns 1 if its state changed. */
int movieguiSetBtnState(int i, int state)
{
	if (i < 0 || i >= GUI_BUTTON_COUNT)
		return 0;
	if (buttonEnabled[i] != state) {
		if (!state) {
			buttonEnabled[i] = 0;
			buttonColors[i] = DisableColor;
		} else {
			buttonEnabled[i] = 1;
			buttonColors[i] = EnableColor;
		}
		dirty = 1;
		return 1;
	}
	return 0;
}

int movieguiIsEnable(int i)
{
	return buttonEnabled[i];
}

int movieguiIsAnim(void)
{
	int result = 0;

	if (flashPhase)
		result |= GUI_ANIM_FLASH;
	if (panelFade)
		result |= GUI_ANIM_FADE;
	return result;
}

/* Starts the flash of a button unless one is running; returns 1 if it started. */
int movieguiSetAnim(int button)
{
	if (!flashPhase) {
		startAnim(button);
		return 1;
	}
	return 0;
}

void movieguiSetTime(long long elapsed, long long duration)
{
	unsigned remaining, seconds = elapsed / MOVIE_CLOCK_HZ;

	progress = (float)elapsed / (float)duration;
	progress = progress < 0 ? 0 : progress;
	progress = progress > 1 ? 1 : progress;
	clockTime[0] = seconds / 3600;
	remaining = seconds % 3600;
	clockTime[1] = remaining / 60;
	clockTime[2] = remaining % 60;
}

static int makeGuiPacket(unsigned char *packet, int *size, int *count, unsigned char **addr, int *indices,
    int *lengths);
static void appendTags(unsigned char *p, int size, int texture);

/*
 * Builds the packet of the panel in the current buffer and, with rebuild, its DMA chain: a REF tag
 * for each segment (the texture data in place in its texture buffer), then RET. The chain
 * starts at g_gui_chain[GUI_CHAIN_FULL]; g_gui_chain[GUI_CHAIN_DRAW] starts at the first drawing segment, after the
 * texture uploads.
 */
static void resetGui(int rebuild)
{
	unsigned char *addr[GUI_MAX_SEGMENTS];
	int lengths[GUI_MAX_SEGMENTS], indices[GUI_MAX_SEGMENTS], size, count, i;
	unsigned *tag;

	g_gui_packet_pointer[g_gui_packet_index] = g_gui_packet_addr[g_gui_packet_index];
	g_gui_dmatag_pointer[g_gui_dmatag_index] =
	    (unsigned *)(g_gui_dmatag_addr[g_gui_dmatag_index] + g_gui_dmatag_size - DMA_PAGE_SIZE);
	if (!makeGuiPacket(g_gui_packet_pointer[g_gui_packet_index], &size, &count, addr, indices, lengths)) {
		shown = 0;
		return;
	}
	if (rebuild) {
		g_gui_chain[GUI_CHAIN_FULL].tag = (unsigned char *)g_gui_dmatag_pointer[g_gui_dmatag_index];
		for (i = 0; i < count; i++) {
			if (lengths[i] > 0) {
				if (firstDrawSegment == i) {
					g_gui_chain[GUI_CHAIN_DRAW].tag =
					    (unsigned char *)g_gui_dmatag_pointer[g_gui_dmatag_index];
				}
				appendTags(addr[i], lengths[i] * QWORD_SIZE, indices[i]);
			}
		}
		tag = g_gui_dmatag_pointer[g_gui_dmatag_index];
		if (!((unsigned)(tag + QWORD_WORDS) & (DMA_PAGE_SIZE - 1))) {
			unsigned *next = tag + QWORD_WORDS - 2 * DMA_PAGE_WORDS;
			tag[0] = DMA_TAG_ID(PS2_DMATAG_NEXT);
			/*
			 * Never reached: the panel's tags fit in their page. memGetPhysAddrForDmaTag translates in the
			 * movie's tag area, not in tagPhys.
			 */
			tag[1] = memGetPhysAddrForDmaTag(next);
			tag = next;
		}
		tag[0] = DMA_TAG_ID(PS2_DMATAG_RET);
		tag[1] = 0;
		tag += QWORD_WORDS;
		g_gui_dmatag_pointer[g_gui_dmatag_index] = tag;
	}
}

static int drawSprite(GuiRect *rect, int r, int g, int b, int alpha, int u, int v, int u2, int v2, MovieQword *q,
    int *count);
static int drawNumber(GuiRect *rect, int r, int g, int b, int number, MovieQword *q, int *count);
static int drawRect(GuiRect *rect, int r, int g, int b, MovieQword *q, int *count);

/*
 * Alpha blending of the panel: the white texture is blended with its alpha; the shadings are
 * subtracted from or added to the frame, scaled by FIX (GS_ALPHA_ONE = 1.0).
 */
#define ALPHA_BLEND \
	PS2_GS_SETREG_ALPHA(PS2_GS_ALPHA_A_CS, PS2_GS_ALPHA_B_CD, PS2_GS_ALPHA_C_AS, PS2_GS_ALPHA_D_CD, 0)
#define ALPHA_SUBTRACT(fix) \
	PS2_GS_SETREG_ALPHA(PS2_GS_ALPHA_A_ZERO, PS2_GS_ALPHA_B_CS, PS2_GS_ALPHA_C_FIX, PS2_GS_ALPHA_D_CD, fix)
#define ALPHA_ADD(fix) \
	PS2_GS_SETREG_ALPHA(PS2_GS_ALPHA_A_CS, PS2_GS_ALPHA_B_ZERO, PS2_GS_ALPHA_C_FIX, PS2_GS_ALPHA_D_CD, fix)

/*
 * The packet is a list of segments, each sent by one REF tag (several across page boundaries):
 * runs of quadwords of the packet buffer (indices -1), and the image or CLUT data of texture n
 * (indices n) referenced in its texture buffer.
 *
 * Uploads, for each texture, of the CLUT and then of the image:
 *   DIRECT 3, GIF tag A+D x2: BITBLTBUF, TRXREG
 *   DIRECT, GIF tag A+D x2: TRXPOS, TRXDIR; GIF tag IMAGE; then the data segment.
 * Drawing (g_gui_chain[GUI_CHAIN_DRAW] starts here):
 *   DIRECT 3, A+D x2: CLAMP_1, TEST_1
 *   the progress bar: DIRECT 7, A+D x6: ALPHA_1 and an untextured sprite
 *   the cursor: DIRECT 12, A+D x11: TEXFLUSH, TEX1_1, ALPHA_1, TEX0_1 and a sprite
 *   the buttons: DIRECT 168, the 7 buttons in the concave then the convex layer, each a GIF tag
 *     and 11 registers as for the cursor
 *   the bar ends and the colons: DIRECT 180, 3 layers of 5 controls, 12 quadwords each
 *   the clock: DIRECT 171, 3 layers of 3 two-digit numbers, a GIF tag and 18 registers each
 */
#define GUI_BEGIN_UPLOAD() { addr[seg] = (unsigned char *)&q[n]; indices[seg] = -1; lengths[seg] = 0; }
#define GUI_BEGIN_DRAW() { addr[seg] = (unsigned char *)&q[n]; lengths[seg] = 0; indices[seg] = -1; }
#define GUI_END() { if (lengths[seg] > 0) seg++; }
#define GUI_NEXT() { n++; lengths[seg]++; }
#define GUI_QW (&q[n])
#define GUI_DIRECT(len) { DIRECT(GUI_QW, len); GUI_NEXT(); }
#define GUI_HEADER(len, last) { AD_HEADER(tag, GUI_QW, len, last); GUI_NEXT(); }
#define GUI_REG(value, id) { SET_AD(GUI_QW, value, id); GUI_NEXT(); }
#define GUI_UV(uv) (uv).u, (uv).v, (uv).u2, (uv).v2
/* TEX0 of an indexed texture, which loads its CLUT. */
#define GUI_TEX(tex, psm, tfx) \
 PS2_GS_SETREG_TEX0((unsigned)g_gui_texinfo[tex].base, GS_BUFFER_WIDTH(g_gui_texinfo[tex].image.width), \
 psm, GS_LOG2_1024, GS_LOG2_64, PS2_GS_TEX_TCC_RGBA, tfx, (unsigned)g_gui_texinfo[tex].clut, \
 g_gui_texinfo[tex].image.clutPsm, PS2_GS_TEX_CSM_CSM1, 0, PS2_GS_TEX_CLD_LOAD)
#define GUI_INDEXED(tex, tfx) { q[n].reg[0] = GUI_TEX(tex, g_gui_texinfo[tex].image.imagePsm, tfx); }
/* The same TEX0 for the cursor, with the CLUT fields or'ed in at their TEX0 bit positions. */
#define TEX0_CBP_SHIFT 37
#define TEX0_CPSM_SHIFT 51
#define TEX0_CLD_SHIFT 61
#define GUI_CURSOR_TEX(tex, tfx) { \
 GsValue texReg = PS2_GS_SETREG_TEX0((unsigned)g_gui_texinfo[tex].base, \
  GS_BUFFER_WIDTH(g_gui_texinfo[tex].image.width), \
  g_gui_texinfo[tex].image.imagePsm, GS_LOG2_1024, GS_LOG2_64, PS2_GS_TEX_TCC_RGBA, tfx, 0, 0, 0, 0, 0); \
 q[n].reg[0] = texReg | ((GsValue)(unsigned)g_gui_texinfo[tex].clut << TEX0_CBP_SHIFT) \
  | ((GsValue)g_gui_texinfo[tex].image.clutPsm << TEX0_CPSM_SHIFT) | ((GsValue)PS2_GS_TEX_CLD_LOAD << TEX0_CLD_SHIFT); \
}
#define GUI_BIND(tex, tfx, indexed) { \
 CLEAR_QW(GUI_QW); \
 if (g_gui_texinfo[tex].image.imagePsm == PS2_GS_PSMCT32) \
  q[n].reg[0] = PS2_GS_SETREG_TEX0((unsigned)g_gui_texinfo[tex].base, GS_BUFFER_WIDTH(g_gui_texinfo[tex].image.width), \
   g_gui_texinfo[tex].image.imagePsm, GS_LOG2_256, GS_LOG2_64, PS2_GS_TEX_TCC_RGB, tfx, 0, 0, 0, 0, 0); \
 else if (g_gui_texinfo[tex].image.imagePsm == PS2_GS_PSMT4) \
  indexed(tex, tfx) \
 else if (g_gui_texinfo[tex].image.imagePsm == PS2_GS_PSMT8) \
  indexed(tex, tfx) \
 q[n].reg[1] = PS2_GS_TEX0_1; \
 GUI_NEXT(); \
}
#define BUTTON_FIX(intensity, level) ((int)(panelAlpha * (intensity) * (level)))
/* The blending of a layer: the white one with its alpha, the shadings scaled by fix. */
#define GUI_BLEND(tex, fix) { \
 CLEAR_QW(GUI_QW); \
 if (tex == GUI_TEX_WHITE) \
  q[n].reg[0] = ALPHA_BLEND; \
 else if (tex == GUI_TEX_CONCAVE) \
  q[n].reg[0] = ALPHA_SUBTRACT(fix); \
 else \
  q[n].reg[0] = ALPHA_ADD(fix); \
 q[n].reg[1] = PS2_GS_ALPHA_1; \
 GUI_NEXT(); \
}
/* A GIF tag for A+D writes; firstWord holds its NLOOP and EOP. */
#define GUI_AD_TAG(firstWord) { \
 CLEAR_QW(GUI_QW); \
 tag = GUI_QW; \
 tag->word[0] = firstWord; \
 tag->gif.NREG = 1; \
 tag->gif.REGS0 = PS2_GIFTAG_REGS_AD; \
 GUI_NEXT(); \
}
#define GUI_TEX_SAMPLING() { GUI_REG(0, PS2_GS_TEXFLUSH); GUI_REG(GS_TEX1_LINEAR, PS2_GS_TEX1_1); }

/* Returns 0 if the packet or the segment list is over its limit. */
static int makeGuiPacket(unsigned char *packet, int *size, int *count, unsigned char **addr, int *indices, int *lengths)
{
	MovieQword *tag;
	MovieQword *q = (MovieQword *)packet;
	int n = 0, seg = 0;
	unsigned char *data;
	unsigned psm, w, h, pitch, base, bytes, dstX = 0, dstY = 0;
	GuiRect bar;
	int r, g, b;
	int baseLayer = GUI_TEX_WHITE;
	enum {
		SETUP_QWORDS = 1 + UPLOAD_REGS
	};
	unsigned transferSize = SETUP_QWORDS;
	unsigned buttonNloop = TEXTURE_REGS + SPRITE_REGS;
	unsigned tfx = PS2_GS_TEX_TFX_MODULATE, controlEop = 1, digitEop = 1, digitNloop = TEXTURE_REGS + NUMBER_REGS,
	         controlNloop = TEXTURE_REGS + SPRITE_REGS;
	int tex, plane, button;

	for (tex = 0; tex < GUI_TEX_COUNT; tex++) {
		for (plane = PLANE_CLUT; plane < PLANE_COUNT; plane++) {
			if (plane == PLANE_IMAGE) {
				if (g_gui_texinfo[tex].image.imagePsm == MOVIE_NO_PSM)
					break;
				psm = g_gui_texinfo[tex].image.imagePsm;
				base = g_gui_texinfo[tex].base;
				w = g_gui_texinfo[tex].image.width;
				h = g_gui_texinfo[tex].image.height;
				bytes = g_gui_texinfo[tex].image.imageSize;
				data = g_gui_texinfo[tex].image.image;
				if (psm == PS2_GS_PSMT4) {
					pitch = GS_BUFFER_WIDTH(g_gui_texinfo[tex].image.width);
					w = ((w + 1) >> 1) << 1; /* an even width */
				} else
					pitch = GS_BUFFER_WIDTH(g_gui_texinfo[tex].image.width);
			} else if (plane == PLANE_CLUT) {
				if (g_gui_texinfo[tex].image.clutPsm == MOVIE_NO_PSM)
					break;
				pitch = 1;
				psm = g_gui_texinfo[tex].image.clutPsm;
				base = g_gui_texinfo[tex].clut;
				/* 256 or 16 CLUT entries */
				if (g_gui_texinfo[tex].image.imagePsm == PS2_GS_PSMT8) {
					w = 16;
					h = 16;
				} else if (g_gui_texinfo[tex].image.imagePsm == PS2_GS_PSMT4) {
					w = 8;
					h = 2;
				} else {
					w = 0;
					h = 0;
				}
				bytes = g_gui_texinfo[tex].image.clutSize;
				data = g_gui_texinfo[tex].image.clut;
			} else
				break;
			GUI_BEGIN_UPLOAD();
			GUI_DIRECT(SETUP_QWORDS);
			GUI_AD_TAG(transferSize - 1);
			GUI_REG(PS2_GS_SETREG_BITBLTBUF(0, 0, 0, base, pitch, psm), PS2_GS_BITBLTBUF);
			GUI_REG(PS2_GS_SETREG_TRXREG(w, h), PS2_GS_TRXREG);
			GUI_END();
			GUI_BEGIN_UPLOAD();
			GUI_DIRECT((bytes / QWORD_SIZE) + (1 + UPLOAD_REGS + 1)); /* GIF tags, registers and the data */
			GUI_HEADER(UPLOAD_REGS, 0);
			GUI_REG(PS2_GS_SETREG_TRXPOS(0, 0, dstX, dstY, PS2_GS_TRXPOS_DIR_LR_UD), PS2_GS_TRXPOS);
			GUI_REG(GS_TRXDIR_UPLOAD, PS2_GS_TRXDIR);
			IMAGE_HEADER(tag, GUI_QW, bytes / QWORD_SIZE);
			GUI_NEXT();
			GUI_END();
			addr[seg] = data;
			indices[seg] = tex;
			lengths[seg] = bytes / QWORD_SIZE;
			GUI_END();
		}
	}
	firstDrawSegment = seg;
	GUI_BEGIN_DRAW();
	GUI_DIRECT(1 + SETUP_REGS);
	GUI_HEADER(SETUP_REGS, 1);
	GUI_REG(GS_CLAMP_REPEAT, PS2_GS_CLAMP_1);
	GUI_REG(GS_TEST_OFF, PS2_GS_TEST_1);
	GUI_END();
	GUI_BEGIN_DRAW();
	r = EnableColor.r;
	g = EnableColor.g;
	b = EnableColor.b;
	bar.x = SCREEN_X(TRACK_X);
	bar.y = SCREEN_Y(368);
	bar.w = GS_FIXED((int)(progress * TRACK_WIDTH));
	bar.h = GS_FIXED(4);
	GUI_DIRECT(1 + 1 + RECT_REGS);
	GUI_HEADER(1 + RECT_REGS, 1);
	GUI_REG(ALPHA_BLEND, PS2_GS_ALPHA_1);
	n += drawRect(&bar, r, g, b, GUI_QW, &lengths[seg]);
	GUI_END();

	/* The cursor: the selected button in half its color, on the white texture. */
	tex = GUI_TEX_WHITE;
	button = cursor;
	GUI_BEGIN_DRAW();
	GUI_DIRECT(1 + TEXTURE_REGS + SPRITE_REGS);
	GUI_HEADER(TEXTURE_REGS + SPRITE_REGS, 1);
	GUI_TEX_SAMPLING();
	GUI_REG(ALPHA_BLEND, PS2_GS_ALPHA_1);
	GUI_BIND(tex, PS2_GS_TEX_TFX_MODULATE, GUI_CURSOR_TEX);
	n += drawSprite(&buttons[button], buttonColors[button].r * 0.5f, buttonColors[button].g * 0.5f,
	    buttonColors[button].b * 0.5f, buttonColors[button].a, GUI_UV(iBtnUVTable[button]), GUI_QW, &lengths[seg]);
	GUI_END();

	/* The buttons: a disabled one at half intensity, its shading swapped while it is pressed. */
	GUI_BEGIN_DRAW();
	GUI_DIRECT((GUI_TEX_COUNT - 1) * GUI_BUTTON_COUNT * (1 + TEXTURE_REGS + SPRITE_REGS));
	{
		for (tex = baseLayer + 1; tex < GUI_TEX_COUNT; tex++) {
			for (button = 0; button < GUI_BUTTON_COUNT; button++) {
				float level = 1.0f;
				float intensity = 0.5f;
				if (buttonEnabled[button] == 1)
					intensity = level;
				level = buttonColors[button].level / (float)GS_ALPHA_ONE;
				GUI_AD_TAG((buttonNloop & GIF_NLOOP_MASK) | (1 << PS2_GIFTAG_EOP_THOFFSET));
				GUI_TEX_SAMPLING();
				CLEAR_QW(GUI_QW);
				q[n].reg[0] = (tex == baseLayer + 1
				        ? (buttonPressed[button] == 0 ? ALPHA_SUBTRACT(BUTTON_FIX(intensity, level))
				                                      : ALPHA_ADD(BUTTON_FIX(intensity, level)))
				        : (buttonPressed[button] == 0 ? ALPHA_ADD(BUTTON_FIX(intensity, level))
				                                      : ALPHA_SUBTRACT(BUTTON_FIX(intensity, level))));
				q[n].reg[1] = PS2_GS_ALPHA_1;
				GUI_NEXT();
				GUI_BIND(tex, tfx, GUI_INDEXED);
				n += drawSprite(&buttons[button], GUI_WHITE, GUI_WHITE, GUI_WHITE, GS_ALPHA_ONE,
				    GUI_UV(iBtnUVTable[button]), GUI_QW, &lengths[seg]);
			}
		}
	}
	GUI_END();

	GUI_BEGIN_DRAW();
	GUI_DIRECT(GUI_TEX_COUNT * GUI_CONTROL_COUNT * (1 + TEXTURE_REGS + SPRITE_REGS));
	{
		int control, controlR, controlG, controlB;
		unsigned controlTag = controlNloop | (controlEop << PS2_GIFTAG_EOP_THOFFSET);
		for (tex = 0; tex < GUI_TEX_COUNT; tex++) {
			for (control = 0; control < GUI_CONTROL_COUNT; control++) {
				if (control < GUI_CONTROL_COLON1) {
					if (tex == GUI_TEX_WHITE)
						controlB = controlG = controlR = TRACK_GRAY;
					else
						controlB = controlG = controlR = GUI_WHITE;
				} else if (tex == GUI_TEX_WHITE) {
					controlR = CLOCK_R;
					controlG = CLOCK_G;
					controlB = CLOCK_B;
				} else
					controlB = controlG = controlR = GUI_WHITE;
				GUI_AD_TAG(controlTag);
				GUI_TEX_SAMPLING();
				GUI_BLEND(tex, panelAlpha);
				GUI_BIND(tex, tfx, GUI_INDEXED);
				n += drawSprite(&controls[control], controlR, controlG, controlB, GS_ALPHA_ONE,
				    GUI_UV(iObjUVTable[control]), GUI_QW, &lengths[seg]);
			}
		}
	}
	GUI_END();

	GUI_BEGIN_DRAW();
	GUI_DIRECT(GUI_TEX_COUNT * CLOCK_FIELDS * (1 + TEXTURE_REGS + NUMBER_REGS));
	{
		int digit;
		unsigned digitTag = (digitEop << PS2_GIFTAG_EOP_THOFFSET) | (digitNloop & GIF_NLOOP_MASK);
		for (tex = 0; tex < GUI_TEX_COUNT; tex++) {
			for (digit = 0; digit < CLOCK_FIELDS; digit++) {
				if (tex == GUI_TEX_WHITE) {
					r = CLOCK_R;
					g = CLOCK_G;
					b = CLOCK_B;
				} else
					b = g = r = GUI_WHITE;
				GUI_AD_TAG(digitTag);
				GUI_TEX_SAMPLING();
				GUI_BLEND(tex, panelAlpha);
				GUI_BIND(tex, PS2_GS_TEX_TFX_MODULATE, GUI_INDEXED);
				n += drawNumber(&digits[digit], r, g, b, clockTime[digit], GUI_QW, &lengths[seg]);
			}
		}
	}
	GUI_END();
	*count = seg;
	*size = n;
	if (n > GUI_PACKET_QWORDS)
		return 0;
	return seg <= GUI_MAX_SEGMENTS;
}

/* Appends REF tags for size bytes at p, in texture buffer texture or, if it is -1, in the packet buffer. */
static void appendTags(unsigned char *p, int size, int texture)
{
	unsigned *tag = g_gui_dmatag_pointer[g_gui_dmatag_index];

	while (size > 0) {
		int chunk;
		if (!((unsigned)(tag + QWORD_WORDS) & (DMA_PAGE_SIZE - 1))) {
			unsigned *next = tag + QWORD_WORDS - 2 * DMA_PAGE_WORDS;
			tag[0] = DMA_TAG_ID(PS2_DMATAG_NEXT);
			tag[1] = tagPhys((unsigned char *)next, g_gui_dmatag_index);
			tag = next;
		}
		chunk = DMA_PAGE_SIZE - ((unsigned)p & (DMA_PAGE_SIZE - 1));
		if (size < chunk)
			chunk = size;
		size -= chunk;
		tag[0] = DMA_TAG_ID(PS2_DMATAG_REF) | (chunk / QWORD_SIZE);
		if (texture >= 0)
			tag[1] = texturePhys(p, texture);
		else
			tag[1] = packetPhys(p, g_gui_packet_index);
		tag += QWORD_WORDS;
		p += chunk;
	}
	g_gui_dmatag_pointer[g_gui_dmatag_index] = tag;
}

/* Starts the flash of button i. */
static int startAnim(int i)
{
	float frames = FLASH_HALF_FRAMES;

	flashPhase = FLASH_DOWN;
	fadeStep.r = (FlashColor.r - buttonColors[i].r) / frames;
	fadeStep.g = (FlashColor.g - buttonColors[i].g) / frames;
	fadeStep.b = (FlashColor.b - buttonColors[i].b) / frames;
	fadeStep.a = (FlashColor.a - buttonColors[i].a) / frames;
	fadeStep.level = (FlashColor.level - buttonColors[i].level) / frames;

	flashButton = i;
	return 1;
}

/* Reads texture i from its TIM2 file into data; returns 1 if it was read and parsed. */
static int loadTexture(int i, void *data)
{
	int fd, size;

	g_gui_texinfo[i].image.imagePsm = MOVIE_NO_PSM;
	fd = open(strFileName[i], O_RDONLY);
	if (fd >= 0) {
		size = lseek(fd, 0, SEEK_END);
		lseek(fd, 0, SEEK_SET);
		if (size > 0) {
			if (read(fd, data, size) >= size) {
				close(fd);
				return parsetim2(data, &g_gui_texinfo[i].image);
			} else {
				close(fd);
				return 0;
			}
		} else {
			close(fd);
			return 0;
		}
	}
	return 0;
}

#define GUI_COLOR(r, g, b, a) PS2_GS_SETREG_RGBAQ(r, g, b, a, GS_Q_ONE)
#define GUI_AD(value, reg) { SET_AD(&q[n], value, reg); n++; (*count)++; }

/* Writes a textured, blended sprite in 7 quadwords, faded by the panel alpha. */
static inline int sprite(GuiRect *rect, int r, int g, int b, int alpha, int u, int v, int u2, int v2, MovieQword *q,
    int *count)
{
	int n = 0;

	GUI_AD(GS_SPRITE_PRIM(PS2_GS_PRIM_TME_ON, PS2_GS_PRIM_ABE_ON, PS2_GS_PRIM_FST_UV), PS2_GS_PRIM);
	GUI_AD(XY(GS_FIXED(u), GS_FIXED(v)), PS2_GS_UV);
	GUI_AD(GUI_COLOR(r, g, b, alpha * panelAlpha / GS_ALPHA_ONE), PS2_GS_RGBAQ);
	GUI_AD(XYZ(rect->x, rect->y), PS2_GS_XYZ2);
	GUI_AD(XY(GS_FIXED(u2), GS_FIXED(v2)), PS2_GS_UV);
	GUI_AD(GUI_COLOR(r, g, b, alpha * panelAlpha / GS_ALPHA_ONE), PS2_GS_RGBAQ);
	GUI_AD(XYZ(rect->x + rect->w, rect->y + rect->h), PS2_GS_XYZ2);
	return SPRITE_REGS;
}

static int drawSprite(GuiRect *rect, int r, int g, int b, int alpha, int u, int v, int u2, int v2, MovieQword *q,
    int *count)
{
	return sprite(rect, r, g, b, alpha, u, v, u2, v2, q, count);
}

/* Writes a two-digit number (below 100) as two sprites, each half of rect. */
static int drawNumber(GuiRect *rect, int r, int g, int b, int number, MovieQword *q, int *count)
{
	GuiRect left, right;
	int tens, ones;

	if (number >= 100)
		return 0;
	left.x = rect->x;
	left.y = rect->y;
	left.w = rect->w / 2;
	left.h = rect->h;
	right.x = left.x + left.w;
	right.y = left.y;
	right.w = left.w;
	right.h = left.h;
	tens = number / 10;
	ones = number % 10;
	q += sprite(&left, r, g, b, GS_ALPHA_ONE, iNumberUVTable[tens].u, iNumberUVTable[tens].v,
	    iNumberUVTable[tens].u2, iNumberUVTable[tens].v2, q, count);
	sprite(&right, r, g, b, GS_ALPHA_ONE, iNumberUVTable[ones].u, iNumberUVTable[ones].v, iNumberUVTable[ones].u2,
	    iNumberUVTable[ones].v2, q, count);
	return NUMBER_REGS;
}

/* Writes an untextured, blended sprite in 5 quadwords. */
static int drawRect(GuiRect *rect, int r, int g, int b, MovieQword *q, int *count)
{
	int n = 0;

	GUI_AD(GS_SPRITE_PRIM(PS2_GS_PRIM_TME_OFF, PS2_GS_PRIM_ABE_ON, PS2_GS_PRIM_FST_STQ), PS2_GS_PRIM);
	GUI_AD(GUI_COLOR(r, g, b, panelAlpha), PS2_GS_RGBAQ);
	GUI_AD(XYZ(rect->x, rect->y), PS2_GS_XYZ2);
	GUI_AD(GUI_COLOR(r, g, b, panelAlpha), PS2_GS_RGBAQ);
	GUI_AD(XYZ(rect->x + rect->w, rect->y + rect->h), PS2_GS_XYZ2);
	return RECT_REGS;
}
