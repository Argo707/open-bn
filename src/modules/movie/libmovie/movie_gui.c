/*
 * The control panel of the player (see movie_gui.h). Its three TIM2 textures are uploaded once;
 * every change rebuilds the packet of the panel and the DMA chain that sends it.
 */

#include "movie_gif.h"
#include "movie_data.h"
#include "movie_tim2.h"
#include "movie_gui.h"
#include "movie_mem.h"
#include <fcntl.h>
#include <unistd.h>
#include <string.h>

typedef struct {
	int r, g, b;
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

/* The controls of the progress bar and the clock. */
enum {
	GUI_CONTROL_TRACK,
	GUI_CONTROL_TRACK_LEFT,
	GUI_CONTROL_TRACK_RIGHT,
	GUI_CONTROL_COLON1,
	GUI_CONTROL_COLON2,
	GUI_CONTROL_COUNT
};

/* The layout of the panel, in pixels of the screen. */
#define TRACK_X 176 /* the track, between its two rounded ends */
#define TRACK_Y 366
#define TRACK_WIDTH 288
#define TRACK_HEIGHT 8
#define TRACK_END_WIDTH 21
#define BAR_Y 368 /* the played part, inside the track */
#define BAR_HEIGHT 4
#define SLOW_BUTTON_Y 383 /* the two slow buttons are smaller */
#define SLOW_BUTTON_WIDTH 31
#define SLOW_BUTTON_HEIGHT 19
#define BUTTON_Y 370
#define BUTTON_WIDTH 47
#define BUTTON_HEIGHT 46
#define CLOCK_X 248 /* the clock: a two-digit number, a colon, and so on, side by side */
#define CLOCK_Y 338
#define DIGIT_WIDTH 18
#define DIGIT_HEIGHT 18
#define NUMBER_WIDTH (2 * DIGIT_WIDTH)
#define CLOCK_FIELD_X(i) (CLOCK_X + (i) * (NUMBER_WIDTH + DIGIT_WIDTH))

#define PANEL_RECT(x, y, w, h) { SCREEN_X(x), SCREEN_Y(y), GS_FIXED(w), GS_FIXED(h) }
#define SLOW_BUTTON_RECT(x) PANEL_RECT(x, SLOW_BUTTON_Y, SLOW_BUTTON_WIDTH, SLOW_BUTTON_HEIGHT)
#define BUTTON_RECT(x) PANEL_RECT(x, BUTTON_Y, BUTTON_WIDTH, BUTTON_HEIGHT)
#define COLON_RECT(i) PANEL_RECT(CLOCK_FIELD_X(i) + NUMBER_WIDTH, CLOCK_Y, DIGIT_WIDTH, DIGIT_HEIGHT)
#define NUMBER_RECT(i) PANEL_RECT(CLOCK_FIELD_X(i), CLOCK_Y, NUMBER_WIDTH, DIGIT_HEIGHT)

/* The fade of the whole panel: panelAlpha moves by PANEL_FADE_STEP up to GS_ALPHA_ONE. */
enum {
	FADE_NONE,
	FADE_IN,
	FADE_OUT
};
#define PANEL_FADE_STEP 8

/* The segments of the packet: three for the CLUT and three for the image of each texture, and six that draw. */
#define GUI_MAX_SEGMENTS (GUI_TEX_COUNT * 6 + 6)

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

/* The shading layers of a disabled button are blended with panelAlpha / DISABLED_FADE. */
#define DISABLED_FADE 4
static const GuiColor enabledColor = { 60, 150, 227 }, disabledColor = { 64, 64, 64 }, trackColor = { 96, 96, 96 },
                      clockColor = { 30, 75, 113 }, shadingColor = { 255, 255, 255 };
static const GuiRect buttons[GUI_BUTTON_COUNT] = {
	SLOW_BUTTON_RECT(166), /* GUI_BUTTON_SLOW_REVERSE */
	SLOW_BUTTON_RECT(204), /* GUI_BUTTON_SLOW_FORWARD */
	BUTTON_RECT(250), /* GUI_BUTTON_FAST_REVERSE */
	BUTTON_RECT(299), /* GUI_BUTTON_FAST_FORWARD */
	BUTTON_RECT(353), /* GUI_BUTTON_PLAY */
	BUTTON_RECT(396), /* GUI_BUTTON_PAUSE */
	BUTTON_RECT(439), /* GUI_BUTTON_STOP */
};
static const GuiRect controls[GUI_CONTROL_COUNT] = {
	PANEL_RECT(TRACK_X, TRACK_Y, TRACK_WIDTH, TRACK_HEIGHT), /* GUI_CONTROL_TRACK */
	PANEL_RECT(TRACK_X - TRACK_END_WIDTH, TRACK_Y, TRACK_END_WIDTH, TRACK_HEIGHT), /* GUI_CONTROL_TRACK_LEFT */
	PANEL_RECT(TRACK_X + TRACK_WIDTH, TRACK_Y, TRACK_END_WIDTH, TRACK_HEIGHT), /* GUI_CONTROL_TRACK_RIGHT */
	COLON_RECT(0), /* GUI_CONTROL_COLON1 */
	COLON_RECT(1), /* GUI_CONTROL_COLON2 */
};
static const GuiRect digits[CLOCK_FIELDS] = { NUMBER_RECT(0), NUMBER_RECT(1), NUMBER_RECT(2) };
/* g_gui_packet_index and g_gui_dmatag_index select the packet and tag buffers in use. */
unsigned char *g_gui_packet_addr[GUI_BUFFERS];
unsigned g_gui_packet_physTable[GUI_BUFFERS][GUI_PACKET_PAGES];
unsigned char *g_gui_dmatag_addr[GUI_BUFFERS];
unsigned g_gui_dmatag_physTable[GUI_BUFFERS][GUI_DMATAG_PAGES];
unsigned char *g_gui_tex_addr[GUI_TEX_COUNT];
unsigned g_gui_tex_physTable[GUI_TEX_COUNT][GUI_TEX_PAGES];
GuiTexture g_gui_texinfo[GUI_TEX_COUNT];
GuiChain g_gui_chain[GUI_CHAIN_COUNT];
static int buttonEnabled[GUI_BUTTON_COUNT], buttonPressed[GUI_BUTTON_COUNT];
char textureFiles[GUI_TEX_COUNT][256] = {
	"/opt0/bn/script/movie/texture/white9.tm2", /* GUI_TEX_WHITE */
	"/opt0/bn/script/movie/texture/ou9.tm2", /* GUI_TEX_CONCAVE */
	"/opt0/bn/script/movie/texture/totu9.tm2", /* GUI_TEX_CONVEX */
};
int g_gui_packet_size = GUI_PACKET_PAGES * DMA_PAGE_SIZE;
int g_gui_packet_index = 0;
int g_gui_dmatag_size = GUI_DMATAG_PAGES * DMA_PAGE_SIZE;
int g_gui_dmatag_index = 0;
int g_gui_tex_size = GUI_TEX_PAGES * DMA_PAGE_SIZE;
static int chainIndex = 0; /* GUI_CHAIN_FULL until the first frame is sent, then GUI_CHAIN_DRAW */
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
static int panelAlpha = 0, panelFade = 0;

static void resetGui(void);
static int loadTexture(int i, void *data);
int movieguiDmaMemAllocate(void)
{
	int i, base, clut;

	for (i = 0; i < GUI_BUFFERS; i++) {
		g_gui_packet_addr[i] = memAllocDma(g_gui_packet_size, g_gui_packet_physTable[i]);
		if (!g_gui_packet_addr[i])
			return -1;
	}
	for (i = 0; i < GUI_BUFFERS; i++) {
		g_gui_dmatag_addr[i] = memAllocDma(g_gui_dmatag_size, g_gui_dmatag_physTable[i]);
		if (!g_gui_dmatag_addr[i])
			return -1;
	}
	for (i = 0, base = GUI_CLUT_TBP + GUI_CLUT_BLOCKS, clut = GUI_CLUT_TBP; i < GUI_TEX_COUNT; i++) {
		g_gui_tex_addr[i] = memAllocDma(g_gui_tex_size, g_gui_tex_physTable[i]);
		if (!g_gui_tex_addr[i])
			return -1;
		loadTexture(i, g_gui_tex_addr[i]);
		g_gui_texinfo[i].base = base;
		g_gui_texinfo[i].clut = clut;
		base += GUI_TEX_BLOCKS;
		clut += GUI_TEX_BLOCKS;
	}
	for (i = 0; i < GUI_BUTTON_COUNT; i++) {
		buttonEnabled[i] = 1;
		buttonPressed[i] = 0;
	}
	resetGui();
	chainIndex = GUI_CHAIN_FULL;
	panelAlpha = 0;
	cursor = GUI_BUTTON_PLAY;
	return 0;
}

int movieguiDmaMemFree(void)
{
	int i;

	for (i = 0; i < GUI_BUFFERS; i++) {
		if (memFreeDma(g_gui_packet_addr[i], g_gui_packet_size) < 0)
			return -1;
		g_gui_packet_addr[i] = NULL;
	}
	for (i = 0; i < GUI_BUFFERS; i++) {
		if (memFreeDma(g_gui_dmatag_addr[i], g_gui_dmatag_size) < 0)
			return -1;
		g_gui_dmatag_addr[i] = NULL;
	}
	for (i = 0; i < GUI_TEX_COUNT; i++) {
		if (memFreeDma(g_gui_tex_addr[i], g_gui_tex_size) < 0)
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
		result = memGetPhysAddr(g_gui_dmatag_physTable[g_gui_dmatag_index],
		    g_gui_dmatag_addr[g_gui_dmatag_index], chain->tag);
	chainIndex = GUI_CHAIN_DRAW;
	g_gui_packet_index = !g_gui_packet_index;
	g_gui_dmatag_index = !g_gui_dmatag_index;
	return result;
}

/* Applies an action (GUI_ACTION_*), advances the fade and, while it is shown, rebuilds the panel. */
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
		if (cursor < GUI_BUTTON_COUNT - 1)
			cursor++;
		break;
	case GUI_ACTION_CURSOR_LEFT:
		if (cursor > 0)
			cursor--;
		break;
	case GUI_ACTION_PRESS:
		buttonPressed[button] = 1;
		break;
	case GUI_ACTION_NONE:
		break;
	}
	switch (panelFade) {
	case FADE_NONE:
		break;
	case FADE_IN:
		if (panelAlpha < GS_ALPHA_ONE)
			panelAlpha += PANEL_FADE_STEP;
		else
			panelFade = FADE_NONE;
		break;
	case FADE_OUT:
		if (panelAlpha > 0)
			panelAlpha -= PANEL_FADE_STEP;
		else {
			panelFade = FADE_NONE;
			shown = 0;
		}
		break;
	}
	if (shown == 1)
		resetGui();
	return 0;
}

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
		buttonEnabled[i] = state;
		return 1;
	}
	return 0;
}

int movieguiIsEnable(int i)
{
	return buttonEnabled[i];
}

void movieguiSetTime(long long elapsed, long long duration)
{
	unsigned seconds = elapsed / MOVIE_CLOCK_HZ;

	progress = (float)elapsed / (float)duration;
	progress = progress < 0 ? 0 : progress;
	progress = progress > 1 ? 1 : progress;
	clockTime[0] = seconds / SECONDS_PER_HOUR;
	clockTime[1] = seconds % SECONDS_PER_HOUR / SECONDS_PER_MINUTE;
	clockTime[2] = seconds % SECONDS_PER_MINUTE;
}

/* A run of the packet sent by one REF tag, or several across page boundaries. */
typedef struct {
	unsigned char *data;
	int texture; /* the texture buffer data is in, or -1 for the packet buffer */
	int length;  /* in quadwords */
} GuiSegment;
/* The packet while it is built: next is the first free quadword. */
typedef struct {
	MovieQword *next;
	int count;
	GuiSegment segments[GUI_MAX_SEGMENTS];
} GuiPacket;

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

/* Starts a segment with its DIRECT code, which endSegment writes. */
static void beginSegment(GuiPacket *p)
{
	p->segments[p->count].data = (unsigned char *)p->next++;
}

/* Ends the segment; its DIRECT code also covers the dataLength quadwords of the next one. */
static void endSegment(GuiPacket *p, int dataLength)
{
	GuiSegment *segment = &p->segments[p->count++];
	MovieQword *start = (MovieQword *)segment->data;

	segment->texture = -1;
	segment->length = p->next - start;
	DIRECT(start, segment->length - 1 + dataLength);
}

/* A GIF tag for count register writes; last ends the GS packet. */
static void putTag(GuiPacket *p, int count, int last)
{
	MovieQword *tag;

	AD_HEADER(tag, p->next, count, last);
	p->next++;
}

static void putRegister(GuiPacket *p, int reg, GsValue value)
{
	SET_AD(p->next, value, reg);
	p->next++;
}

static void putColor(GuiPacket *p, const GuiColor *color)
{
	putRegister(p, PS2_GS_RGBAQ, PS2_GS_SETREG_RGBAQ(color->r, color->g, color->b, panelAlpha, GS_Q_ONE));
}

/* Writes a textured, blended sprite: SPRITE_REGS registers. */
static void putSprite(GuiPacket *p, const GuiRect *rect, const GuiUV *uv, const GuiColor *color)
{
	putRegister(p, PS2_GS_PRIM, GS_SPRITE_PRIM(PS2_GS_PRIM_TME_ON, PS2_GS_PRIM_ABE_ON, PS2_GS_PRIM_FST_UV));
	putRegister(p, PS2_GS_UV, XY(GS_FIXED(uv->u), GS_FIXED(uv->v)));
	putColor(p, color);
	putRegister(p, PS2_GS_XYZ2, XYZ(rect->x, rect->y));
	putRegister(p, PS2_GS_UV, XY(GS_FIXED(uv->u2), GS_FIXED(uv->v2)));
	putColor(p, color);
	putRegister(p, PS2_GS_XYZ2, XYZ(rect->x + rect->w, rect->y + rect->h));
}

/* Writes the last two digits of number as two sprites, each half of rect. */
static void putNumber(GuiPacket *p, const GuiRect *rect, int number, const GuiColor *color)
{
	GuiRect digit = *rect;

	digit.w = rect->w / 2;
	putSprite(p, &digit, &iNumberUVTable[number / 10 % 10], color);
	digit.x += digit.w;
	putSprite(p, &digit, &iNumberUVTable[number % 10], color);
}

/* Writes an untextured, blended sprite: RECT_REGS registers. */
static void putRect(GuiPacket *p, const GuiRect *rect, const GuiColor *color)
{
	putRegister(p, PS2_GS_PRIM, GS_SPRITE_PRIM(PS2_GS_PRIM_TME_OFF, PS2_GS_PRIM_ABE_ON, PS2_GS_PRIM_FST_STQ));
	putColor(p, color);
	putRegister(p, PS2_GS_XYZ2, XYZ(rect->x, rect->y));
	putColor(p, color);
	putRegister(p, PS2_GS_XYZ2, XYZ(rect->x + rect->w, rect->y + rect->h));
}

/* TEX0 of a texture; an indexed one also loads its CLUT. */
static GsValue textureRegister(const GuiTexture *texture)
{
	const MovieTexture *image = &texture->image;
	unsigned base = texture->base, clut = texture->clut, width = GS_BUFFER_WIDTH(image->width);

	switch (image->imagePsm) {
	case PS2_GS_PSMCT32:
		return PS2_GS_SETREG_TEX0(base, width, image->imagePsm, GS_LOG2_256, GS_LOG2_64, PS2_GS_TEX_TCC_RGB,
		    PS2_GS_TEX_TFX_MODULATE, 0, 0, 0, 0, 0);
	case PS2_GS_PSMT4:
	case PS2_GS_PSMT8:
		return PS2_GS_SETREG_TEX0(base, width, image->imagePsm, GS_LOG2_1024, GS_LOG2_64, PS2_GS_TEX_TCC_RGBA,
		    PS2_GS_TEX_TFX_MODULATE, clut, image->clutPsm, PS2_GS_TEX_CSM_CSM1, 0, PS2_GS_TEX_CLD_LOAD);
	default:
		return 0;
	}
}

/* Starts a GS packet that draws with a texture: its registers are followed by count others. */
static void putTexture(GuiPacket *p, int texture, GsValue blend, int count)
{
	putTag(p, TEXTURE_REGS + count, 1);
	putRegister(p, PS2_GS_TEXFLUSH, 0);
	putRegister(p, PS2_GS_TEX1_1, GS_TEX1_LINEAR);
	putRegister(p, PS2_GS_ALPHA_1, blend);
	putRegister(p, PS2_GS_TEX0_1, textureRegister(&g_gui_texinfo[texture]));
}

/* The blending of the progress bar and of the clock in the layer of a texture. */
static GsValue layerBlend(int texture)
{
	switch (texture) {
	case GUI_TEX_WHITE:
		return ALPHA_BLEND;
	case GUI_TEX_CONCAVE:
		return ALPHA_SUBTRACT(panelAlpha);
	default:
		return ALPHA_ADD(panelAlpha);
	}
}

/* Uploads the image or the CLUT of a texture, width x height texels, to the GS block base. */
static void uploadData(GuiPacket *p, int texture, int base, int bufferWidth, int psm, int width, int height, void *data,
    int size)
{
	GuiSegment *segment;
	MovieQword *tag;
	int length = size / QWORD_SIZE;

	beginSegment(p);
	putTag(p, UPLOAD_REGS, 0);
	putRegister(p, PS2_GS_BITBLTBUF, PS2_GS_SETREG_BITBLTBUF(0, 0, 0, base, bufferWidth, psm));
	putRegister(p, PS2_GS_TRXREG, PS2_GS_SETREG_TRXREG(width, height));
	endSegment(p, 0);
	beginSegment(p);
	putTag(p, UPLOAD_REGS, 0);
	putRegister(p, PS2_GS_TRXPOS, PS2_GS_SETREG_TRXPOS(0, 0, 0, 0, PS2_GS_TRXPOS_DIR_LR_UD));
	putRegister(p, PS2_GS_TRXDIR, GS_TRXDIR_UPLOAD);
	IMAGE_HEADER(tag, p->next, length);
	p->next++;
	endSegment(p, length);
	segment = &p->segments[p->count++];
	segment->data = data;
	segment->texture = texture;
	segment->length = length;
}

static void uploadTexture(GuiPacket *p, int texture)
{
	const GuiTexture *info = &g_gui_texinfo[texture];
	const MovieTexture *image = &info->image;

	if (image->clutPsm != MOVIE_NO_PSM) {
		if (image->imagePsm == PS2_GS_PSMT8)
			uploadData(p, texture, info->clut, 1, image->clutPsm, 16, 16, image->clut, image->clutSize);
		else if (image->imagePsm == PS2_GS_PSMT4)
			uploadData(p, texture, info->clut, 1, image->clutPsm, 8, 2, image->clut, image->clutSize);
	}
	if (image->imagePsm != MOVIE_NO_PSM) {
		int width = image->imagePsm == PS2_GS_PSMT4 ? (image->width + 1) / 2 * 2 : image->width; /* even */
		uploadData(p, texture, info->base, GS_BUFFER_WIDTH(image->width), image->imagePsm, width, image->height,
		    image->image, image->imageSize);
	}
}

static void drawSetup(GuiPacket *p)
{
	beginSegment(p);
	putTag(p, SETUP_REGS, 1);
	putRegister(p, PS2_GS_CLAMP_1, GS_CLAMP_REPEAT);
	putRegister(p, PS2_GS_TEST_1, GS_TEST_OFF);
	endSegment(p, 0);
}

/* The played part of the track. */
static void drawBar(GuiPacket *p)
{
	GuiRect bar = PANEL_RECT(TRACK_X, BAR_Y, (int)(progress * TRACK_WIDTH), BAR_HEIGHT);

	beginSegment(p);
	putTag(p, 1 + RECT_REGS, 1);
	putRegister(p, PS2_GS_ALPHA_1, ALPHA_BLEND);
	putRect(p, &bar, &enabledColor);
	endSegment(p, 0);
}

/* The selected button in half its color. */
static void drawCursor(GuiPacket *p)
{
	GuiColor color = buttonEnabled[cursor] ? enabledColor : disabledColor;

	color.r /= 2;
	color.g /= 2;
	color.b /= 2;
	beginSegment(p);
	putTexture(p, GUI_TEX_WHITE, ALPHA_BLEND, SPRITE_REGS);
	putSprite(p, &buttons[cursor], &iBtnUVTable[cursor], &color);
	endSegment(p, 0);
}

/* The shadings of the buttons: fainter on a disabled one, swapped while it is pressed. */
static void drawButtons(GuiPacket *p)
{
	int texture, button;

	beginSegment(p);
	for (texture = GUI_TEX_CONCAVE; texture <= GUI_TEX_CONVEX; texture++) {
		for (button = 0; button < GUI_BUTTON_COUNT; button++) {
			int fix = buttonEnabled[button] ? panelAlpha : panelAlpha / DISABLED_FADE;
			int subtract = (texture == GUI_TEX_CONCAVE) != buttonPressed[button];
			putTexture(p, texture, subtract ? ALPHA_SUBTRACT(fix) : ALPHA_ADD(fix), SPRITE_REGS);
			putSprite(p, &buttons[button], &iBtnUVTable[button], &shadingColor);
		}
	}
	endSegment(p, 0);
}

/* The track and the colons of the clock, in the three layers. */
static void drawControls(GuiPacket *p)
{
	int texture, control;

	beginSegment(p);
	for (texture = 0; texture < GUI_TEX_COUNT; texture++) {
		for (control = 0; control < GUI_CONTROL_COUNT; control++) {
			const GuiColor *color = control < GUI_CONTROL_COLON1 ? &trackColor : &clockColor;
			if (texture != GUI_TEX_WHITE)
				color = &shadingColor;
			putTexture(p, texture, layerBlend(texture), SPRITE_REGS);
			putSprite(p, &controls[control], &iObjUVTable[control], color);
		}
	}
	endSegment(p, 0);
}

/* The hours, minutes and seconds of the clock, in the three layers. */
static void drawClock(GuiPacket *p)
{
	int texture, field;

	beginSegment(p);
	for (texture = 0; texture < GUI_TEX_COUNT; texture++) {
		for (field = 0; field < CLOCK_FIELDS; field++) {
			putTexture(p, texture, layerBlend(texture), NUMBER_REGS);
			putNumber(p, &digits[field], clockTime[field],
			    texture == GUI_TEX_WHITE ? &clockColor : &shadingColor);
		}
	}
	endSegment(p, 0);
}

/* Builds the packet in buffer; returns its first drawing segment, after the texture uploads. */
static int makeGuiPacket(GuiPacket *p, void *buffer)
{
	int texture, firstDraw;

	p->next = buffer;
	p->count = 0;
	for (texture = 0; texture < GUI_TEX_COUNT; texture++)
		uploadTexture(p, texture);
	firstDraw = p->count;
	drawSetup(p);
	drawBar(p);
	drawCursor(p);
	drawButtons(p);
	drawControls(p);
	drawClock(p);
	return firstDraw;
}

/* As nextTag of movie_mem.c, in the tag buffer in use. */
static unsigned *nextTag(unsigned *tag)
{
	unsigned *next = tag + QWORD_WORDS - 2 * DMA_PAGE_WORDS;

	if ((unsigned)(tag + QWORD_WORDS) & (DMA_PAGE_SIZE - 1))
		return tag;
	tag[0] = DMA_TAG_ID(PS2_DMATAG_NEXT);
	tag[1] =
	    memGetPhysAddr(g_gui_dmatag_physTable[g_gui_dmatag_index], g_gui_dmatag_addr[g_gui_dmatag_index], next);
	return next;
}

/* Appends the REF tags of a segment at tag; returns the end of the chain. */
static unsigned *appendTags(unsigned *tag, const GuiSegment *segment)
{
	unsigned char *p = segment->data;
	int size = segment->length * QWORD_SIZE;

	while (size > 0) {
		int chunk = DMA_PAGE_SIZE - ((unsigned)p & (DMA_PAGE_SIZE - 1));
		if (size < chunk)
			chunk = size;
		size -= chunk;
		tag = nextTag(tag);
		tag[0] = DMA_TAG_ID(PS2_DMATAG_REF) | (chunk / QWORD_SIZE);
		if (segment->texture >= 0)
			tag[1] =
			    memGetPhysAddr(g_gui_tex_physTable[segment->texture], g_gui_tex_addr[segment->texture], p);
		else
			tag[1] = memGetPhysAddr(g_gui_packet_physTable[g_gui_packet_index],
			    g_gui_packet_addr[g_gui_packet_index], p);
		tag += QWORD_WORDS;
		p += chunk;
	}
	return tag;
}

/*
 * Builds the packet of the panel in the current buffer and its DMA chain: REF tags for each
 * segment, then RET. The chain starts at g_gui_chain[GUI_CHAIN_FULL];
 * g_gui_chain[GUI_CHAIN_DRAW] starts after the texture uploads.
 */
static void resetGui(void)
{
	GuiPacket packet;
	int i, firstDraw = makeGuiPacket(&packet, g_gui_packet_addr[g_gui_packet_index]);
	unsigned *tag = (unsigned *)(g_gui_dmatag_addr[g_gui_dmatag_index] + g_gui_dmatag_size - DMA_PAGE_SIZE);

	g_gui_chain[GUI_CHAIN_FULL].tag = (unsigned char *)tag;
	for (i = 0; i < packet.count; i++) {
		if (i == firstDraw)
			g_gui_chain[GUI_CHAIN_DRAW].tag = (unsigned char *)tag;
		tag = appendTags(tag, &packet.segments[i]);
	}
	tag = nextTag(tag);
	tag[0] = DMA_TAG_ID(PS2_DMATAG_RET);
	tag[1] = 0;
}

/* Reads texture i from its TIM2 file into data; returns 1 if it was read and parsed. */
static int loadTexture(int i, void *data)
{
	int fd, size, loaded;

	g_gui_texinfo[i].image.imagePsm = MOVIE_NO_PSM;
	fd = open(textureFiles[i], O_RDONLY);
	if (fd < 0)
		return 0;
	size = lseek(fd, 0, SEEK_END);
	lseek(fd, 0, SEEK_SET);
	loaded = size > 0 && read(fd, data, size) == size;
	close(fd);
	return loaded && parsetim2(data, &g_gui_texinfo[i].image);
}
