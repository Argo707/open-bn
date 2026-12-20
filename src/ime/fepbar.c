/*
 * ATOK conversion engine bar: the input mode bar of the front-end processor,
 * clickable and draggable; position and margins are mirrored to msg_modebar.
 */

#include "textim_debug.h"
#include "textim_arg.h"
#include "textim_glob.h"
#include "textimsub.h"
#include "bar.h"
#include "fepbar.h"
#include "fepmain.h"
#include "skbmain.h"

/* Parts of the bar under the mouse. */
#define FEPBAR_PART_NONE (-1)
#define FEPBAR_PART_MODE 0      /* the mode icon */
#define FEPBAR_PART_KEYBOARD 1  /* the software keyboard button */

#define FEPBAR_ICON_DIRECT 5  /* icon of FEPBAR_MODE_DIRECT */

static int g_posX;  /* current position */
static int g_posY;
static int g_clampMarginX;  /* clamp margins, from textimsub_calc_opt */
static int g_clampMarginY;
static int g_pressedPart;  /* FEPBAR_PART_* pressed with the mouse */
static int g_hoverPart;    /* FEPBAR_PART_* under the mouse */
static int g_dragState;    /* TEXTIM_DRAG_* */
static int g_dragBaseX;  /* bar position when the drag started */
static int g_dragBaseY;
static int g_dragMouseX;  /* mouse position when the drag started */
static int g_dragMouseY;
static int g_selectMode;          /* current input mode */
static int g_externalSelectMode;  /* input mode set from outside */
static int g_dispMode;            /* displayed mode */
static int g_dispCategory;        /* icon, FEPBAR_MODE_HIRAGANA..FEPBAR_ICON_DIRECT */
static int g_dispRow;             /* g_dispMode / FEPBAR_ROW */

/* Mode icons by g_dispCategory: normal, highlighted (hovered or pressed) and a third set,
 * not used. Then the keyboard button, the pieces of the bar in the "JP" and "EN" layouts,
 * the mode icon and the keyboard button rectangles. */
static const TexUv g_modeUv[3][6] = {
	{
	    { 8, 8, 408, 408 },
	    { 1208, 8, 408, 408 },
	    { 1608, 8, 408, 408 },
	    { 408, 8, 408, 408 },
	    { 808, 8, 408, 408 },
	    { 1208, 1608, 408, 408 },
	},
	{
	    { 8, 408, 408, 408 },
	    { 1208, 408, 408, 408 },
	    { 1608, 408, 408, 408 },
	    { 408, 408, 408, 408 },
	    { 808, 408, 408, 408 },
	    { 1208, 1608, 408, 408 },
	},
	{
	    { 8, 808, 408, 408 },
	    { 1208, 808, 408, 408 },
	    { 1608, 808, 408, 408 },
	    { 408, 808, 408, 408 },
	    { 808, 808, 408, 408 },
	    { 1208, 1608, 408, 408 },
	},
};
static const TexUv g_kbdButtonUv = { 8, 1208, 600, 408 };
static const TexUv g_kbdButtonUvHi = { 600, 1208, 600, 408 };
static const TexUv g_kbdButtonUvUnused = { 1192, 1208, 600, 408 };  /* unused, but part of the layout */
static const TexUv g_barUvJ[3] = {
	{ 8, 1608, 88, 408 },
	{ 88, 1608, 1048, 408 },
	{ 1128, 1608, 88, 408 },
};
static const TexUv g_barUvE[4] = {
	{ 8, 1608, 88, 408 },
	{ 88, 1608, 600, 408 },
	{ 1128, 1608, 88, 408 },
};
static const TexSprite g_modeIconRect = { 4, 0, 0, 25, 25 };   /* mode icon */
static const TexSprite g_barRectJ[3] = {
	{ 0, 0, 0, 5, 25 },
	{ 5, 0, 0, 65, 25 },
	{ 70, 0, 0, 5, 25 },
};
static const TexSprite g_barRectE[3] = {
	{ 0, 0, 0, 5, 25 },
	{ 5, 0, 0, 37, 25 },
	{ 42, 0, 0, 5, 25 },
};
static const TexSprite g_kbdButtonJpRect = { 33, 0, 0, 37, 25 };  /* keyboard button, "JP" layout */
static const TexSprite g_kbdButtonEnRect = { 5, 0, 0, 37, 25 };   /* keyboard button, "EN" layout */

static void fepbar_draw(void);

/* Selects the mode after the displayed one, from direct input through the fixed input row. */
int fepbar_select_next(void)
{
	int mode;

	g_dispMode = g_dispMode + 1;
	if (g_dispMode >= 2 * FEPBAR_ROW)  /* after the fixed input row */
		g_dispMode = FEPBAR_MODE_DIRECT;

	textimsub_sound(TEXTIM_SE_MODE);

	mode = g_dispMode;
	g_selectMode = mode;

	if ((unsigned)mode < FEPBAR_MODE_COUNT) {
		switch (mode) {
		case FEPBAR_MODE_HIRAGANA:
		case FEPBAR_MODE_FIXED + FEPBAR_MODE_HIRAGANA:
			g_dispCategory = FEPBAR_MODE_HIRAGANA;
			g_dispRow = mode / FEPBAR_ROW;
			break;
		case FEPBAR_MODE_KATAKANA:
		case FEPBAR_MODE_FIXED + FEPBAR_MODE_KATAKANA:
			g_dispCategory = FEPBAR_MODE_KATAKANA;
			g_dispRow = mode / FEPBAR_ROW;
			break;
		case FEPBAR_MODE_HALF_KATAKANA:
		case FEPBAR_MODE_FIXED + FEPBAR_MODE_HALF_KATAKANA:
			g_dispCategory = FEPBAR_MODE_HALF_KATAKANA;
			g_dispRow = mode / FEPBAR_ROW;
			break;
		case FEPBAR_MODE_ALNUM:
		case FEPBAR_MODE_FIXED + FEPBAR_MODE_ALNUM:
		case 2 * FEPBAR_ROW:  /* the third row, with the alphanumeric icons */
			g_dispCategory = FEPBAR_MODE_ALNUM;
			g_dispRow = mode / FEPBAR_ROW;
			break;
		case FEPBAR_MODE_HALF_ALNUM:
		case FEPBAR_MODE_FIXED + FEPBAR_MODE_HALF_ALNUM:
		case 2 * FEPBAR_ROW + 1:
			g_dispCategory = FEPBAR_MODE_HALF_ALNUM;
			g_dispRow = mode / FEPBAR_ROW;
			break;
		}
		mode = mode + 1;
	} else {
		g_dispCategory = FEPBAR_ICON_DIRECT;
		mode = mode + 1;
	}

	fepmain_select_inputmode(mode);
}

/* Draws the pieces of the bar, the mode icon ("JP" layout only: the fixed input row from the
 * second texture, the third row dimmed) and the keyboard button; the parts under the mouse
 * or pressed are highlighted. */
static void fepbar_draw(void)
{
	TexSprite r;
	const TexUv *uv;
	unsigned int i;
	unsigned int color;
	int curTex, tex;

	textimsub_tex_use(TEXTIM_TEX_FEPBAR);
	curTex = TEXTIM_TEX_FEPBAR;
	if (!skb_region) {
		textimsub_tex_use(TEXTIM_TEX_FEPBAR);
		for (i = 0; i < 3; i++) {
			r.x = g_barRectJ[i].x;
			r.y = g_barRectJ[i].y;
			r.w = g_barRectJ[i].w;
			r.h = g_barRectJ[i].h;
			textimsub_tex_opt(0x80808080, g_posX, g_posY, &r, &g_barUvJ[i]);
		}

		uv = g_modeUv[0];
		color = 0x80808080;
		tex = TEXTIM_TEX_FEPBAR;
		r.x = g_modeIconRect.x;
		r.y = g_modeIconRect.y;
		r.w = g_modeIconRect.w;
		r.h = g_modeIconRect.h;
		if (g_dispRow == 1 && g_dispCategory >= 0 && g_dispCategory < FEPBAR_ICON_DIRECT)
			tex = TEXTIM_TEX_FEPBAR2;
		else if (g_dispRow == 2)
			color = 0x80804040;
		if (g_hoverPart == FEPBAR_PART_MODE || g_pressedPart == FEPBAR_PART_MODE)
			uv = g_modeUv[1];
		if (curTex != tex) {
			curTex = tex;
			textimsub_tex_use(tex);
		}
		textimsub_tex_opt(color, g_posX, g_posY, &r, &uv[g_dispCategory]);
		tex = TEXTIM_TEX_FEPBAR;
		if (curTex != tex) {
			curTex = tex;
			textimsub_tex_use(tex);
		}

		r.x = g_kbdButtonJpRect.x;
		r.y = g_kbdButtonJpRect.y;
		r.w = g_kbdButtonJpRect.w;
		r.h = g_kbdButtonJpRect.h;
		uv = &g_kbdButtonUv;
		if (g_hoverPart == FEPBAR_PART_KEYBOARD || g_pressedPart == FEPBAR_PART_KEYBOARD)
			uv = &g_kbdButtonUvHi;
		textimsub_tex_opt(0x80808080, g_posX, g_posY, &r, uv);
	} else {
		for (i = 0; i < 3; i++) {
			r.x = g_barRectE[i].x;
			r.y = g_barRectE[i].y;
			r.w = g_barRectE[i].w;
			r.h = g_barRectE[i].h;
			textimsub_tex_opt(0x80808080, g_posX, g_posY, &r, &g_barUvE[i]);
		}

		r.x = g_kbdButtonEnRect.x;
		r.y = g_kbdButtonEnRect.y;
		r.w = g_kbdButtonEnRect.w;
		r.h = g_kbdButtonEnRect.h;
		uv = &g_kbdButtonUv;
		if (g_hoverPart == FEPBAR_PART_KEYBOARD || g_pressedPart == FEPBAR_PART_KEYBOARD)
			uv = &g_kbdButtonUvHi;
		textimsub_tex_opt(0x80808080, g_posX, g_posY, &r, uv);
	}
}

/* Handles the mouse over the bar: dragging past TextIM_arg.dragThreshold
 * moves the bar; on release over the part pressed, the mode icon selects
 * the next mode and the other part opens the software keyboard. Returns
 * used, set to 1 when a part is under the mouse. */
int fepbar_updatemouse(TextIMMouse *m, int used)
{
	TexSprite r;
	int button;

	g_hoverPart = FEPBAR_PART_NONE;

	if (!textim_SkbCheckShown() || skbmain_checkshown()) {
		g_pressedPart = FEPBAR_PART_NONE;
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
		if (!skb_region) {
			r.x = g_modeIconRect.x;
			r.y = g_modeIconRect.y;
			r.w = g_modeIconRect.w;
			r.h = g_modeIconRect.h;
			if (textimsub_mousecheck_opt(g_posX, g_posY, &r)) {
				g_hoverPart = FEPBAR_PART_MODE;
				used = 1;
				goto done;
			}
			r.x = g_kbdButtonJpRect.x;
			r.y = g_kbdButtonJpRect.y;
			r.w = g_kbdButtonJpRect.w;
			r.h = g_kbdButtonJpRect.h;
			if (textimsub_mousecheck_opt(g_posX, g_posY, &r)) {
				g_hoverPart = FEPBAR_PART_KEYBOARD;
				used = 1;
			}
		} else {
			r.x = g_kbdButtonEnRect.x;
			r.y = g_kbdButtonEnRect.y;
			r.w = g_kbdButtonEnRect.w;
			r.h = g_kbdButtonEnRect.h;
			if (textimsub_mousecheck_opt(g_posX, g_posY, &r)) {
				g_hoverPart = FEPBAR_PART_KEYBOARD;
				used = 1;
			}
		}
	}

done:
	button = m->button;
	if (button == TEXTIM_MOUSE_DOWN) {
		if (g_hoverPart >= 0) {
			g_pressedPart = g_hoverPart;
			g_dragState = TEXTIM_DRAG_PRESSED;
			g_dragBaseX = g_posX;
			g_dragBaseY = g_posY;
			g_dragMouseX = skb_mouse_pos.x;
			g_dragMouseY = skb_mouse_pos.y;
		}
	} else if (button == TEXTIM_MOUSE_UP) {
		if (g_hoverPart >= 0 && g_pressedPart == g_hoverPart) {
			if (g_hoverPart == FEPBAR_PART_MODE)
				fepbar_select_next();
			else
				skbmain_open();
		}
		g_pressedPart = FEPBAR_PART_NONE;
		g_dragState = TEXTIM_DRAG_NONE;
	}

	return used;
}

int fepbar_init(void)
{
	TexSprite r;
	int outA, outB, outX, outY;

	g_posX = 0;
	g_posY = 0;
	fepbar_select_mode(0);

	g_pressedPart = FEPBAR_PART_NONE;
	g_hoverPart = FEPBAR_PART_NONE;
	g_dragState = TEXTIM_DRAG_NONE;
	msg_modebar.type = TEXTIM_RET_MODEBAR;
	msg_modebar.u.value = 0;
	g_externalSelectMode = g_selectMode;

	if (!skb_region) {
		r.x = g_kbdButtonJpRect.x;
		r.y = g_kbdButtonJpRect.y;
		r.w = g_kbdButtonJpRect.w;
		r.h = g_kbdButtonJpRect.h;
	} else {
		r.x = g_kbdButtonEnRect.x;
		r.y = g_kbdButtonEnRect.y;
		r.w = g_kbdButtonEnRect.w;
		r.h = g_kbdButtonEnRect.h;
	}

	textimsub_calc_opt(&r, &outA, &outB, &outX, &outY);

	g_clampMarginX = outX;
	g_clampMarginY = outY;

	return 1;
}

int fepbar_shutdown(void)
{
	return 1;
}

/* Sets the displayed mode and derives its icon category and row. */
void fepbar_disp_mode(int mode)
{
	g_dispMode = mode;

	if ((unsigned)mode < FEPBAR_MODE_COUNT) {
		switch (mode) {
		case FEPBAR_MODE_HIRAGANA:
		case FEPBAR_MODE_FIXED + FEPBAR_MODE_HIRAGANA:
			g_dispCategory = FEPBAR_MODE_HIRAGANA;
			g_dispRow = mode / FEPBAR_ROW;
			return;
		case FEPBAR_MODE_KATAKANA:
		case FEPBAR_MODE_FIXED + FEPBAR_MODE_KATAKANA:
			g_dispCategory = FEPBAR_MODE_KATAKANA;
			g_dispRow = mode / FEPBAR_ROW;
			return;
		case FEPBAR_MODE_HALF_KATAKANA:
		case FEPBAR_MODE_FIXED + FEPBAR_MODE_HALF_KATAKANA:
			g_dispCategory = FEPBAR_MODE_HALF_KATAKANA;
			g_dispRow = mode / FEPBAR_ROW;
			return;
		case FEPBAR_MODE_ALNUM:
		case FEPBAR_MODE_FIXED + FEPBAR_MODE_ALNUM:
		case 2 * FEPBAR_ROW:  /* the third row, with the alphanumeric icons */
			g_dispCategory = FEPBAR_MODE_ALNUM;
			g_dispRow = mode / FEPBAR_ROW;
			return;
		case FEPBAR_MODE_HALF_ALNUM:
		case FEPBAR_MODE_FIXED + FEPBAR_MODE_HALF_ALNUM:
		case 2 * FEPBAR_ROW + 1:
			g_dispCategory = FEPBAR_MODE_HALF_ALNUM;
			g_dispRow = mode / FEPBAR_ROW;
			return;
		}
	}

	g_dispCategory = FEPBAR_ICON_DIRECT;
}

int fepbar_get_select_mode(void)
{
	return g_selectMode;
}

void fepbar_select_mode(int mode)
{
	g_selectMode = mode;
	g_dispMode = mode;

	if ((unsigned)mode < FEPBAR_MODE_COUNT) {
		switch (mode) {
		case FEPBAR_MODE_HIRAGANA:
		case FEPBAR_MODE_FIXED + FEPBAR_MODE_HIRAGANA:
			g_dispCategory = FEPBAR_MODE_HIRAGANA;
			g_dispRow = mode / FEPBAR_ROW;
			break;
		case FEPBAR_MODE_KATAKANA:
		case FEPBAR_MODE_FIXED + FEPBAR_MODE_KATAKANA:
			g_dispCategory = FEPBAR_MODE_KATAKANA;
			g_dispRow = mode / FEPBAR_ROW;
			break;
		case FEPBAR_MODE_HALF_KATAKANA:
		case FEPBAR_MODE_FIXED + FEPBAR_MODE_HALF_KATAKANA:
			g_dispCategory = FEPBAR_MODE_HALF_KATAKANA;
			g_dispRow = mode / FEPBAR_ROW;
			break;
		case FEPBAR_MODE_ALNUM:
		case FEPBAR_MODE_FIXED + FEPBAR_MODE_ALNUM:
		case 2 * FEPBAR_ROW:  /* the third row, with the alphanumeric icons */
			g_dispCategory = FEPBAR_MODE_ALNUM;
			g_dispRow = mode / FEPBAR_ROW;
			break;
		case FEPBAR_MODE_HALF_ALNUM:
		case FEPBAR_MODE_FIXED + FEPBAR_MODE_HALF_ALNUM:
		case 2 * FEPBAR_ROW + 1:
			g_dispCategory = FEPBAR_MODE_HALF_ALNUM;
			g_dispRow = mode / FEPBAR_ROW;
			break;
		}
		mode = mode + 1;
	} else {
		g_dispCategory = FEPBAR_ICON_DIRECT;
		mode = mode + 1;
	}

	fepmain_select_inputmode(mode);
}

int fepbar_get_external_select_mode(void)
{
	return g_externalSelectMode;
}

void fepbar_external_select_mode(int mode)
{
	g_externalSelectMode = mode;
}

/* Sends msg_modebar back when the shown state, position or margins changed. */
static __inline__ void fepbar_sync(void)
{
	int dirty = 0;

	if (skbmain_checkshown())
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
	if (msg_modebar.rect[2] != g_clampMarginX) {
		msg_modebar.rect[2] = g_clampMarginX;
		dirty = 1;
	}
	if (msg_modebar.rect[3] != g_clampMarginY) {
		msg_modebar.rect[3] = g_clampMarginY;
		dirty = 1;
	}
	if (dirty)
		textim_SendBackMessage(&msg_modebar);
}

void fepbar_exec(void)
{
	if (!textim_SkbCheckShown())
		return;
	if (skbmain_checkshown())
		return;

	fepbar_sync();

	fepbar_draw();
}

void fepbar_move(int x, int y, int flag)
{
	if (flag) {
		const TextIM_Bounds *box = &TextIM_arg.screen;

		if (x + g_clampMarginX > box->maxX - box->marginX)
			x = box->maxX - box->marginX - g_clampMarginX;
		if (y + g_clampMarginY > box->maxY - box->marginY)
			y = box->maxY - box->marginY - g_clampMarginY;
		if (x < box->minX)
			x = box->minX;
		if (y < box->minY)
			y = box->minY;
	}

	g_posX = x;
	g_posY = y;
}
