/*
 * Software keyboard mode bar: a row of keys, one per keyboard, that can be clicked or dragged; its
 * position and size are reported to the host in msg_modebar.
 */

#include "textim_debug.h"
#include <string.h>
#include "textim_arg.h"
#include "textim_glob.h"
#include "textimsub.h"
#include "skbcore.h"
#include "bar.h"
#include "fepmain.h"
#include "skbmain.h"
#include "skbbar.h"

#define BAR_KEY_SIZE 26   /* pixels */
#define BAR_ICON_SIZE 16

static int g_posX;
static int g_posY;
static int g_width;       /* of the whole bar */
static int g_height;
static int g_pressedKey;  /* key pressed with the mouse, -1 = none */
static int g_hoverKey;    /* key under the mouse, -1 = none */
static int g_dragState;   /* TEXTIM_DRAG_* */
static int g_dragBaseX;   /* bar position when the drag started */
static int g_dragBaseY;
static int g_dragMouseX;  /* mouse position when the drag started */
static int g_dragMouseY;
static int g_selEntry;
static int g_entryCount;

/* Icon of each entry (g_uvModeIcon), set by skbbar_set_modedata. */
static int g_entryIcons[16];

/* Texture rectangles of the bar keys (left, middle, right, single), normal and selected, in the two
 * graphic sets chosen by the fixed input of the FEP, then the 8 mode icons. */
static const TexUv g_uvKeyA[3] = {
	{ 8, 1672, 408, 408 },
	{ 8, 2088, 408, 408 },
	{ 8, 3336, 408, 408 },
};
static const TexUv g_uvKeyB[3] = {
	{ 8, 8, 408, 408 },
	{ 8, 424, 408, 408 },
	{ 8, 1672, 408, 408 },
};
static const TexUv g_uvKeySelA[4] = {
	{ 424, 1672, 408, 408 },
	{ 424, 2088, 408, 408 },
	{ 424, 3336, 408, 408 },
	{ 424, 2920, 408, 408 },
};
static const TexUv g_uvKeySelB[4] = {
	{ 424, 8, 408, 408 },
	{ 424, 424, 408, 408 },
	{ 424, 1672, 408, 408 },
	{ 424, 1256, 408, 408 },
};
static const TexUv g_uvModeIcon[8] = {
	{ 3336, 7944, 248, 248 },
	{ 3848, 5384, 248, 248 },
	{ 8, 520, 248, 248 },
	{ 3336, 14600, 248, 248 },
	{ 8, 520, 248, 248 },
	{ 3848, 14344, 248, 248 },
	{ 3592, 14600, 248, 248 },
	{ 1032, 15112, 248, 248 },
};

static void skbbar_draw(SkbKey *owner);
static __inline__ void skbbar_sync(void);

/* Sends msg_modebar back when the shown state, position or size changed. */
static __inline__ void skbbar_sync(void)
{
	int dirty = 0;

	if (!skbmain_checkshown())
		return;
	if (msg_modebar.u.value != textim_SkbCheckShown()) {
		msg_modebar.u.value = textim_SkbCheckShown();
		dirty = 1;
	}
	if (msg_modebar.rect[0] != g_posX) {
		msg_modebar.rect[0] = g_posX;
		dirty = 1;
	}
	if (msg_modebar.rect[1] != g_posY) {
		msg_modebar.rect[1] = g_posY;
		dirty = 1;
	}
	if (msg_modebar.rect[2] != g_width) {
		msg_modebar.rect[2] = g_width;
		dirty = 1;
	}
	if (msg_modebar.rect[3] != g_height) {
		msg_modebar.rect[3] = g_height;
		dirty = 1;
	}
	if (dirty)
		textim_SendBackMessage(&msg_modebar);
}

/* Draws the mode keys (backgrounds, then icons); the selected key and the
 * one under the mouse are highlighted. */
static void skbbar_draw(SkbKey *owner)
{
	TexSprite spr;
	int fixA;
	int fixB;
	int n;
	int base;
	int i;
	int uvIndex;  /* key piece first, then mode icon */
	unsigned int color;
	int ofs;      /* inset of the icon in the key */

	fepmain_getsoftkbdfixinput(&fixA, &fixB);
	textimsub_tex_use(fixA ? TEXTIM_TEX_SKB_MODEBAR : TEXTIM_TEX_SKB_BUTTON);
	n = skbmain_modelock_flag ? 1 : g_entryCount;
	base = 0;
	if (skbmain_setkbdcombi(-1) == 1) {
		base = 2;
		n = 2;
	}

	for (i = 0; i < n; i++) {
		if (n == 1)
			uvIndex = 3;  /* NOTE: bug: past the end of g_uvKeyA and g_uvKeyB, which have no single key */
		else if (i <= 0)
			uvIndex = 0;
		else if (i >= n - 1)
			uvIndex = 2;
		else
			uvIndex = 1;
		color = (owner->alpha[1] << 24) | 0x808080;
		spr.x = i * BAR_KEY_SIZE;
		spr.y = 0;
		spr.w = BAR_KEY_SIZE;
		spr.h = BAR_KEY_SIZE;
		if (g_selEntry == i + base || g_hoverKey == i + base || g_pressedKey == i + base) {
			if (fixA)
				textimsub_tex_opt(color, g_posX, g_posY, &spr, &g_uvKeySelB[uvIndex]);
			else
				textimsub_tex_opt(color, g_posX, g_posY, &spr, &g_uvKeySelA[uvIndex]);
		} else {
			if (fixA)
				textimsub_tex_opt(color, g_posX, g_posY, &spr, &g_uvKeyB[uvIndex]);
			else
				textimsub_tex_opt(color, g_posX, g_posY, &spr, &g_uvKeyA[uvIndex]);
		}
	}

	if (n <= 0)
		return;
	textimsub_tex_use(TEXTIM_TEX_SKB_KEY);
	ofs = (BAR_KEY_SIZE - BAR_ICON_SIZE) / 2;
	for (i = 0; i < n; i++) {
		color = 0xc0808080;
		spr.x = i * BAR_KEY_SIZE + ofs;
		spr.y = ofs;
		spr.w = BAR_ICON_SIZE;
		spr.h = BAR_ICON_SIZE;
		if (skbmain_modelock_flag) {
			uvIndex = g_entryIcons[g_selEntry];
		} else {
			if (g_selEntry == i + base || g_hoverKey == i + base || g_pressedKey == i + base)
				color = (owner->alpha[2] << 24) | 0xff9090;
			uvIndex = g_entryIcons[i + base];
		}
		textimsub_tex_opt(color, g_posX, g_posY, &spr, &g_uvModeIcon[uvIndex]);
	}
}

/* Mouse input: drags the bar, or selects the entry of a key clicked. Returns `used`, set when a key
 * is under the mouse. */
int skbbar_updatemouse(TextIMMouse *m, int used)
{
	TexSprite r;
	int button;

	g_hoverKey = -1;

	if (!textim_SkbCheckShown() || !skbmain_checkshown()) {
		g_pressedKey = -1;
		return used;
	}
	if (skbmain_show_help_flag) {
		g_pressedKey = -1;
		return used;
	}

	if (g_dragState > TEXTIM_DRAG_NONE) {
		if (!(TextIM_arg.flags & TEXTIM_FLAG_DRAG_BAR)) {
			g_dragState = TEXTIM_DRAG_NONE;
		} else {
			int threshold = TextIM_arg.dragThreshold;
			int dx = skb_mouse_pos.x - g_dragMouseX;
			int dy;

			if (dx * dx > threshold * threshold)
				g_dragState = TEXTIM_DRAG_MOVING;

			dy = skb_mouse_pos.y - g_dragMouseY;
			if (dy * dy > threshold * threshold)
				g_dragState = TEXTIM_DRAG_MOVING;

			if (g_dragState >= TEXTIM_DRAG_MOVING)
				bar_move(g_dragBaseX + dx, g_dragBaseY + dy, 0);
		}
	}

	if (used == 0) {
		int i;
		int xo;

		for (i = 0, xo = 0; i < g_entryCount; xo += BAR_KEY_SIZE, i++) {
			r.x = xo;
			r.y = 0;
			r.w = BAR_KEY_SIZE;
			r.h = BAR_KEY_SIZE;
			if (textimsub_mousecheck_opt(g_posX, g_posY, &r)) {  /* NOTE: bug: hits hidden entries too */
				g_hoverKey = i;
				used = 1;
				break;
			}
		}
	}

	button = m->button;
	if (button == TEXTIM_MOUSE_DOWN) {
		if (g_hoverKey >= 0) {
			g_pressedKey = g_hoverKey;
			g_dragState = TEXTIM_DRAG_PRESSED;
			g_dragBaseX = g_posX;
			g_dragBaseY = g_posY;
			g_dragMouseX = skb_mouse_pos.x;
			g_dragMouseY = skb_mouse_pos.y;
		}
	} else if (button == TEXTIM_MOUSE_UP) {
		if (g_hoverKey >= 0 && g_pressedKey == g_hoverKey && !fepmain_runningconvert())
			skbmain_modebar_select(g_hoverKey);
		g_pressedKey = -1;
		g_dragState = TEXTIM_DRAG_NONE;
	}
	return used;
}

int skbbar_init(void)
{
	g_posX = 0;
	g_posY = 0;
	g_pressedKey = -1;
	g_hoverKey = -1;
	g_dragState = TEXTIM_DRAG_NONE;
	skbbar_clear_modedata();
	return 1;
}

int skbbar_shutdown(void)
{
	return 1;
}

/* Sets the icons of the `count` entries and the size of the bar. */
void skbbar_set_modedata(int *data, int count)
{
	int i;
	int outX, outY, outX2, outY2;

	memcpy(g_entryIcons, data, count * 4);

	g_entryCount = count;
	if (count < g_selEntry)
		g_selEntry = 0;

	outY2 = 0;
	outX2 = 0;
	for (i = 0; i < g_entryCount; i++) {
		TexSprite r;

		r.x = i * BAR_KEY_SIZE;
		r.y = 0;
		r.w = BAR_KEY_SIZE;
		r.h = BAR_KEY_SIZE;
		textimsub_calc_opt(&r, &outX, &outY, &outX2, &outY2);
	}

	g_width = outX2;
	g_height = outY2;
}

void skbbar_clear_modedata(void)
{
	g_entryCount = 0;
	g_selEntry = 0;
	g_height = 0;
	g_width = 0;
	g_pressedKey = -1;
	g_hoverKey = -1;
}

void skbbar_select_modedata(int index)
{
	g_selEntry = index;
}

void skbbar_exec(SkbKey *owner)
{
	skbbar_sync();

	if (textim_SkbCheckShown() && skbmain_checkshown() && !skbmain_show_help_flag)
		skbbar_draw(owner);
}

void skbbar_move(int x, int y, int clamp)
{
	if (clamp) {
		const TextIM_Bounds *box = &TextIM_arg.screen;

		if (x + g_width > box->maxX - box->marginX)
			x = box->maxX - box->marginX - g_width;
		if (y + g_height > box->maxY - box->marginY)
			y = box->maxY - box->marginY - g_height;
		if (x < box->minX)
			x = box->minX;
		if (y < box->minY)
			y = box->minY;
	}

	g_posX = x;
	g_posY = y;
}
