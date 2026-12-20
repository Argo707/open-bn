/*
 * Code keyboard: a window over the Shift-JIS chart, one row per 16 codes of its code ranges, with
 * side keys and a scroll bar, on top of skbcore.c.
 */

#include "textim_debug.h"
#include <string.h>
#include "textim_glob.h"
#include "skbcore.h"
#include "fepmain.h"
#include "skbcode.h"
#include "skbmain.h"
#include "unicode.h"
#include "textim_arg.h"

/* The chart window: CHART_ROWS rows of CHART_COLS cells, one character code each, and two columns
 * of side keys. */
#define CHART_ROWS 8
#define CHART_COLS 16    /* consecutive codes in a row */
#define COL_SIDE_LEFT 16
#define COL_SIDE_RIGHT 17
#define CHART_CELL 21    /* cell size, pixels */
#define CHART_X 30       /* origin of the cells, less half a cell */
#define CHART_Y 17
#define GLYPH_W 19       /* glyph in the chart texture */
#define GLYPH_H 22
#define SCROLL_SPAN 182  /* travel of the scroll bar thumb */
#define SCROLL_TOP 4

/* The side keys: their index in SkbKey::rows. */
#define SIDE_KEY_TOP_LEFT 16
#define SIDE_KEY_TOP_RIGHT 17
#define SIDE_KEY_RIGHT 34      /* row 1 */
#define SIDE_KEY_TALL 51       /* left, rows 1 and 2 */
#define SIDE_KEY_BOTTOM 68     /* left, row 3 */

static void skbcode_press_key(SkbKey *k);
static void skbcode_move_cursor(SkbKey *k, int dx, int dy);
static void skbcode_draw_grid(SkbKey *k);
static void skbcode_draw_cursor(SkbKey *k);

/* Thumb of the scroll bar. */
TexUv g_uvToggleSrc[1] = { { 0x0a98, 0x0d08, 0x00d8, 0x01a8 } };
TexSprite g_spToggleSrc = { 10, -6, 0, 13, 26 };

static int g_topRow = 0;     /* first row of the window */
static int g_focusKey = -1;  /* unused, but part of the layout */
/* Key index of the first cell of each window row. */
static int g_rowFirstKey[CHART_ROWS] = { 0, 18, 35, 52, 69, 86, 103, 119 };

static int g_cursorCol;           /* COL_SIDE_* on the side keys */
static int g_cursorRow;           /* row of the chart, not of the window */
static int g_thumbY;              /* scroll bar thumb */
static unsigned int g_rowCode[600]; /* first character code of each row */
static int g_rowTotal;

/* Draws the rows of the window, each a texture of its 16 glyphs, and places the cursor corners on
 * the cell of the cursor. */
static void skbcode_draw_grid(SkbKey *k)
{
	TexSprite spr;
	TexSprite rect;
	unsigned int uv[2];  /* TexUv as two words: u | v << 16, w | h << 16 */
	int r;
	int c;
	int tex;
	int x;
	int cy;
	int y;
	int cw = CHART_CELL;
	int ch = CHART_CELL;
	unsigned int color;
	unsigned int *puv;
	int u;

	textimsub_flush();
	for (r = 0; r < CHART_ROWS; r++) {
		tex = textimsub_texsym_use(r + g_topRow, g_topRow);
		y = r * ch;
		cy = y + CHART_Y;
		for (c = 0; c < CHART_COLS; c++) {
			puv = uv;
			x = c * cw + cw / 2;
			spr.x = x + CHART_X + 2;
			spr.y = y + CHART_Y - 2;
			spr.w = GLYPH_W;
			spr.h = GLYPH_H;
			uv[1] = (GLYPH_W << 4) | (GLYPH_H << 4 << 16);
			u = c * GLYPH_W << 4;
			u += 8;
			u &= 0xffff;
			u = u / 8 * 8;
			uv[0] = u / 8 * 8;  /* redundant as written */
			if (c == g_cursorCol && r + g_topRow == g_cursorRow) {
				rect.x = x + CHART_X;
				rect.y = cy;
				rect.w = cw;
				rect.h = ch;
				skbcore_make_cursor_pos(&rect, k->cursorQuad, k->fuwafuwa);
				color = 0xff808080;
			} else {
				color = 0x80808080;
			}
			if (tex)
				textimsub_tex_opt(color, k->x, k->y, &spr, (TexUv *)puv);
		}
	}
}

/* Copies the rectangle of the key with function `code`; returns 0 if there is none. */
static __inline__ int skbcode_find_key_rect(SkbKey *k, int code, TexSprite *r)
{
	unsigned int i;
	SkbRow *row;
	int idx = 0;

	for (i = 0; i < k->rowCount; i++) {
		row = k->rows + i;
		if (code == row->cells[k->mode & SKB_MODE_CELLS].code) {
			idx = row->rectIndex;
			*r = k->rects[idx];
			return 1;
		}
	}
	return 0;
}

/* Draws the cursor corners: around the focused side key, or where skbcode_draw_grid put them. */
static void skbcode_draw_cursor(SkbKey *k)
{
	TexSprite r;
	SkbRow *row;
	unsigned int color;
	int i;

	row = k->rows + k->cur;
	if (!(row->flags & SKB_ROW_CHART)) {
		switch (row->cells[k->mode & SKB_MODE_CELLS].code) {
		case SKB_CODE_BACKSPACE:
			skbcode_find_key_rect(k, SKB_CODE_BACKSPACE, &r);
			break;
		case SKB_CODE_ENTER:
			skbcode_find_key_rect(k, SKB_CODE_ENTER, &r);
			break;
		case SKB_CODE_SHIFT:
		case SKB_CODE_SHIFT_2:
			if (skbcode_find_key_rect(k, SKB_CODE_SHIFT, &r))
				skbcode_find_key_rect(k, SKB_CODE_SHIFT_2, &r);
			break;
		case SKB_CODE_HELP:
			skbcode_find_key_rect(k, SKB_CODE_HELP, &r);
			break;
		case SKB_CODE_DONE:
			skbcode_find_key_rect(k, SKB_CODE_DONE, &r);
			break;
		}
		skbcore_make_cursor_pos(&r, k->cursorQuad, k->fuwafuwa);
	}

	color = ((fuwafuwa_alpha & 0xff) << 24) | 0xb0b0b0;
	textimsub_tex_use(TEXTIM_TEX_SKB_BUTTON);
	for (i = 0; i < 4; i++)
		textimsub_tex_opt(color, k->x, k->y, &k->cursorQuad[i], &skbcore_g_uvCursors[i]);
}

/* Draws the scroll bar thumb, lit under the mouse or while dragged. */
static __inline__ void skbcode_draw_thumb(SkbKey *k)
{
	TexSprite spr;
	unsigned int color;

	spr.x = g_spToggleSrc.x;
	spr.y = g_spToggleSrc.y + g_thumbY;
	spr.w = g_spToggleSrc.w;
	spr.h = g_spToggleSrc.h;

	if (skb_dragwindow_status >= SKB_DRAG_SCROLLBAR
	    || (textimsub_mousecheck_opt(k->x, k->y, &spr) != 0 && fepmain_runningconvert() == 0))
		color = 0xffb0b0b0;
	else
		color = 0xff808080;

	textimsub_tex_use(TEXTIM_TEX_SKB_BUTTON);
	textimsub_tex_opt(color, k->x, k->y, &spr, g_uvToggleSrc);
}

/* Repeats the key held with the mouse and draws the code keyboard. */
void skbcode_exec(SkbKey *k)
{
	if (current_mousecursor_key_push != -1) {
		if (mouse_repeat_ct >= skb_repeat_time1 + skb_repeat_time2)
			mouse_repeat_ct = skb_repeat_time1;
		if (mouse_repeat_ct == skb_repeat_time1)
			skbcode_press_key(k);
		mouse_repeat_ct++;
	}

	skbcore_cursor_fuwafuwa(k);
	skbcore_draw_key(k, 1);

	if (g_cursorCol != COL_SIDE_LEFT && g_cursorCol != COL_SIDE_RIGHT)
		g_thumbY = g_topRow * SCROLL_SPAN / (g_rowTotal - CHART_ROWS) + SCROLL_TOP;

	skbcode_draw_thumb(k);

	skbcode_draw_grid(k);
	skbcode_draw_cursor(k);
}

/* Moves the chart cursor, scrolling the window to keep it visible, and focuses the key under it. */
static void skbcode_move_cursor(SkbKey *k, int dx, int dy)
{
	int posY;
	int posX;
	int rel;
	unsigned key;

	if (dx != 0 || dy != 0)
		skbcore_move_cursor(k, dx, dy);

	if (dy != 0) {
		posY = g_cursorRow + dy;
		g_cursorRow = posY;
		if (g_cursorCol == COL_SIDE_RIGHT) {
			if (dy < 0) {
				if (posY - g_topRow < 0)
					g_cursorRow = g_topRow + 1;
			} else {
				if (posY - g_topRow >= 2)
					g_cursorRow = g_topRow;
			}
		} else if (g_cursorCol == COL_SIDE_LEFT) {
			if (dy < 0) {
				if (posY - g_topRow < 0)
					g_cursorRow = g_topRow + 3;
				if (g_cursorRow - g_topRow == 2)
					g_cursorRow = g_topRow + 1;
			} else {
				if (posY - g_topRow >= 4)
					g_cursorRow = g_topRow;
				if (g_cursorRow - g_topRow == 2)
					g_cursorRow = g_topRow + 3;
			}
		} else if (posY < 0) {
			g_cursorRow = 0;
			g_topRow = 0;
		} else if (g_rowTotal - 1 < posY) {
			g_cursorRow = g_rowTotal - 1;
		}
	}

	if (dx != 0) {
		posX = g_cursorCol + dx;
		g_cursorCol = posX;
		if (dx < 0) {
			if (posX < 0) {
				if (g_cursorRow - g_topRow < 2)
					g_cursorCol = COL_SIDE_RIGHT;
				else if (g_cursorRow - g_topRow < 4)
					g_cursorCol = COL_SIDE_LEFT;
				else
					g_cursorCol = CHART_COLS - 1;
			}
		} else if (dx > 0) {
			rel = g_cursorRow - g_topRow;
			if (rel >= 4) {
				if (posX >= COL_SIDE_LEFT)
					g_cursorCol = 0;
			} else if (rel >= 2) {
				if (posX >= COL_SIDE_RIGHT) {
					g_cursorCol = 0;
					if (rel == 2)
						g_cursorRow = g_topRow + 1;
				}
			} else if (posX > COL_SIDE_RIGHT) {
				g_cursorCol = 0;
			}
		}
	}

	rel = g_cursorRow - g_topRow;
	if (rel < 0)
		g_topRow = g_topRow + rel;
	if (rel >= CHART_ROWS)
		g_topRow -= CHART_ROWS - 1 - rel;

	key = k->cur;
	switch (key) {
	case SIDE_KEY_TOP_LEFT:
		g_cursorCol = key;
		g_cursorRow = g_topRow;
		break;
	case SIDE_KEY_TOP_RIGHT:
		g_cursorCol = key;
		g_cursorRow = g_topRow;
		break;
	case SIDE_KEY_TALL:
		g_cursorCol = COL_SIDE_LEFT;
		g_cursorRow = g_topRow + 1;
		break;
	case SIDE_KEY_RIGHT:
		g_cursorCol = COL_SIDE_RIGHT;
		g_cursorRow = g_topRow + 1;
		break;
	case SIDE_KEY_BOTTOM:
		g_cursorCol = COL_SIDE_LEFT;
		g_cursorRow = g_topRow + 3;
		break;
	default:
		k->cur = g_rowFirstKey[g_cursorRow - g_topRow] + g_cursorCol;
		break;
	}
}

/* Returns nonzero for Shift-JIS codes without a character (holes in rows
 * 0x81..0x88 of JIS X 0208); the keyboard does not send them. */
static int skbcode_sjis_isvoid(unsigned short c)
{
	if (c >= 0x81ad && c <= 0x81af)
		return 1;
	if (c >= 0x81b0 && c <= 0x81b7)
		return 1;
	if (c >= 0x81c0 && c <= 0x81c7)
		return 1;
	if (c >= 0x81cf && c <= 0x81d9)
		return 1;
	if (c >= 0x81e9 && c <= 0x81ef)
		return 1;
	if (c >= 0x81f8 && c <= 0x81fb)
		return 1;
	if (c >= 0x81fd && c <= 0x81ff)
		return 1;
	if (c >= 0x8240 && c <= 0x824e)
		return 1;
	if (c >= 0x8259 && c <= 0x825f)
		return 1;
	if (c >= 0x827a && c <= 0x8280)
		return 1;
	if (c >= 0x829b && c <= 0x829e)
		return 1;
	if (c >= 0x82f2 && c <= 0x82ff)
		return 1;
	if (c >= 0x8397 && c <= 0x839e)
		return 1;
	if (c >= 0x83b7 && c <= 0x83be)
		return 1;
	if (c >= 0x83d7 && c <= 0x83ff)
		return 1;
	if (c >= 0x8461 && c <= 0x846f)
		return 1;
	if (c >= 0x8492 && c <= 0x849e)
		return 1;
	if (c >= 0x84bf && c <= 0x86ff)
		return 1;
	if (c == 0x875e)
		return 1;
	if (c >= 0x8776 && c <= 0x877d)
		return 1;
	if (c >= 0x879d && c <= 0x879f)
		return 1;
	return c >= 0x8890 && c <= 0x889e;
}

/* Runs the focused key: a cell sends its character, as UCS-2, to the FEP; a side key its function. */
static void skbcode_press_key(SkbKey *k)
{
	SkbRow *key;
	unsigned short code;
	char buf[4];
	char *p;
	int col, row;
	unsigned short *uni;

	key = k->rows + k->cur;
	if (key->flags & SKB_ROW_CHART) {
		if (fepmain_havepreedit() == 0) {
			col = g_cursorCol;
			row = g_cursorRow;
			code = g_rowCode[row] + col;
			p = buf;
			if (skbcode_sjis_isvoid(code)) {
				p[0] = 0;
			} else if (code < 255) {
				p[0] = code;
				p[1] = 0;
			} else {
				p[0] = code >> 8;
				p[1] = code;
				p[2] = 0;
			}
			if (buf[0] != 0)
				uni = unicode_sjis2uni(buf, 3);
			else
				uni = 0;
			if (uni != 0 && *uni != 0) {
				textimsub_sound(TEXTIM_SE_KEY);
				fepmain_recvucs2(*uni);
			} else {
				textimsub_sound(TEXTIM_SE_BACK);
			}
			TextIM_arg.free(uni);
		}
		skbcore_release_shift(k, 1);
	} else {
		switch (key->cells[k->mode & SKB_MODE_CELLS].code) {
		case SKB_CODE_BACKSPACE:
			textimsub_sound(TEXTIM_SE_BACK);
			skbcore_push_backspace(k);
			break;
		case SKB_CODE_ENTER:
			textimsub_sound(TEXTIM_SE_ENTER);
			skbcore_push_enter(k, 0);
			break;
		case SKB_CODE_SHIFT:
		case SKB_CODE_SHIFT_2:
			textimsub_sound(TEXTIM_SE_KEY);
			skbcore_push_shift(k, 1);
			break;
		case SKB_CODE_HELP:
			if (fepmain_runningconvert())
				break;
			k->held = 0;
			textimsub_sound(TEXTIM_SE_HELP);
			skbmain_show_help_flag = 1;
			skbmain_show_help_pad_status = 0;
			skbmain_show_help_mouse_status = 0;
			current_mousecursor_key_push = -1;
			current_mousecursor_key_push_x = -1;
			current_mousecursor_key_push_y = -1;
			return;
		case SKB_CODE_DONE:
			textimsub_sound(TEXTIM_SE_ENTER);
			skbcore_push_editfinish(k);
			break;
		}
	}
	k->held = 1;
}

/* Mouse input: window and scroll bar drags, then the side key or cell under the mouse, pressed on a
 * click and released as skbcode_updatepad does. Returns `used`, set when the event was taken. */
int skbcode_updatemouse(SkbKey *k, TextIMMouse *m, int used)
{
	TexSprite spr;
	int best = -1;
	int col = -1;
	int row = -1;
	int i, r, c;
	int cw = CHART_CELL;

	k->hover = -1;

	if (skb_dragwindow_status >= TEXTIM_DRAG_PRESSED && skb_dragwindow_status < SKB_DRAG_SCROLLBAR) {
		if ((TextIM_arg.flags & TEXTIM_FLAG_DRAG_SKB) == 0) {
			skb_dragwindow_status = TEXTIM_DRAG_NONE;
		} else {
			int threshold = TextIM_arg.dragThreshold;
			int dx = skb_mouse_pos.x - skb_dragwindow_mousepos_x;
			int dy;

			if (dx * dx > threshold * threshold)
				skb_dragwindow_status = TEXTIM_DRAG_MOVING;
			dy = skb_mouse_pos.y - skb_dragwindow_mousepos_y;
			if (dy * dy > threshold * threshold)
				skb_dragwindow_status = TEXTIM_DRAG_MOVING;
			if (skb_dragwindow_status >= TEXTIM_DRAG_MOVING) {
				skbmain_move(skb_dragwindow_orgpos_x + dx, skb_dragwindow_orgpos_y + dy, 1);
				used = 1;
			}
		}
	}

	if (skb_dragwindow_status >= SKB_DRAG_SCROLLBAR) {
		int savedCol = g_cursorCol;
		int savedRow = g_cursorRow - g_topRow;
		int span = SCROLL_SPAN;
		int d;
		float v, w;

		v = (float)(skb_mouse_pos.y - k->y) / TextIM_arg.scaleY;
		v = v + (float)skb_dragwindow_orgpos_y - -6.0f;
		w = (v - SCROLL_TOP) * (float)(g_rowTotal - CHART_ROWS);
		w = w / (float)span;
		g_topRow = (int)w;
		if (g_topRow < 0)
			g_topRow = 0;
		if (g_rowTotal - CHART_ROWS < g_topRow)
			g_topRow = g_rowTotal - CHART_ROWS;
		if (g_cursorRow < g_topRow)
			g_cursorRow = g_topRow;
		if (g_topRow + CHART_ROWS - 1 < g_cursorRow)
			g_cursorRow = g_topRow + CHART_ROWS - 1;
		g_thumbY = g_topRow * span / (g_rowTotal - CHART_ROWS) + SCROLL_TOP;
		d = g_cursorRow - g_topRow;
		if (d < 0)
			g_topRow = g_topRow + d;
		if (d >= CHART_ROWS)
			g_topRow += d - (CHART_ROWS - 1);
		g_cursorCol = savedCol;
		g_cursorRow = savedRow + g_topRow;
		skbcode_move_cursor(k, 0, 0);
		used = 1;
	}

	if (used == 0 && skb_dragwindow_status == TEXTIM_DRAG_NONE) {
		for (i = 0; (unsigned)i < (unsigned)k->rowCount; i++) {
			SkbRow *p = k->rows + i;

			if (*(int *)&p->flags
			    & (SKB_ROW_INHIBITED | SKB_ROW_HIDDEN | SKB_ROW_CHART))  /* redundant as written */
				continue;
			if (!skbcore_runningconvert_enablekey(k, i))
				continue;
			if (!textimsub_mousecheck_opt(k->x, k->y, &k->rects[p->rectIndex]))
				continue;
			best = i;
			switch (best) {
			case SIDE_KEY_TOP_LEFT:
				col = COL_SIDE_LEFT;
				row = 0;
				break;
			case SIDE_KEY_TOP_RIGHT:
				col = COL_SIDE_RIGHT;
				row = 0;
				break;
			case SIDE_KEY_TALL:
				col = COL_SIDE_LEFT;
				row = 1;
				break;
			case SIDE_KEY_RIGHT:
				col = COL_SIDE_RIGHT;
				row = 1;
				break;
			case SIDE_KEY_BOTTOM:
				col = COL_SIDE_LEFT;
				row = 3;
				break;
			default:
				best = -1;
				col = -1;
				row = -1;
				break;
			}
			if (best >= 0) {
				used = 1;
				break;
			}
		}
	}

	if (used == 0 && skb_dragwindow_status == TEXTIM_DRAG_NONE && best < 0 && fepmain_runningconvert() == 0) {
		for (r = 0; r < CHART_ROWS; r++) {
			for (c = 0; c < CHART_COLS; c++) {
				spr.x = c * cw + (cw >> 1) + CHART_X;
				spr.y = r * cw + CHART_Y;
				spr.z = 0;
				spr.w = cw;
				spr.h = cw;
				if (textimsub_mousecheck_opt(k->x, k->y, &spr)) {
					col = c;
					row = r;
					best = g_rowFirstKey[r] + c;
					used = 1;
					goto hit;
				}
			}
		}
	}
hit:
	if (m != 0 && m->button == TEXTIM_MOUSE_DOWN) {
		spr.x = g_spToggleSrc.x;
		spr.y = g_spToggleSrc.y + g_thumbY;
		skb_dragwindow_status = TEXTIM_DRAG_NONE;
		spr.w = g_spToggleSrc.w;
		spr.h = g_spToggleSrc.h;
		if (best >= 0) {
			mouse_repeat_ct = 0;
			k->cur = best;
			g_cursorCol = col;
			current_mousecursor_key_push = best;
			current_mousecursor_key_push_x = col;
			current_mousecursor_key_push_y = row;
			g_cursorRow = row + g_topRow;
			skbcode_press_key(k);
		} else if (textimsub_mousecheck_opt(k->x, k->y, &spr)) {
			if (fepmain_runningconvert() == 0) {
				float v;

				v = (float)(skb_mouse_pos.y - k->y) / TextIM_arg.scaleY;
				skb_dragwindow_orgpos_x = 0;
				skb_dragwindow_status = SKB_DRAG_SCROLLBAR;
				skb_dragwindow_mousepos_y = skb_mouse_pos.y;
				skb_dragwindow_mousepos_x = skb_mouse_pos.x;
				skb_dragwindow_orgpos_y = (int)((float)spr.y - v);
			}
		} else if (used == 0 && skb_mouse_pos.x >= k->x && skb_mouse_pos.x < k->x + k->width
		    && skb_mouse_pos.y >= k->y && skb_mouse_pos.y < k->y + k->height && fepmain_runningconvert() == 0) {
			skb_dragwindow_status = TEXTIM_DRAG_PRESSED;
			skb_dragwindow_orgpos_x = k->x;
			skb_dragwindow_orgpos_y = k->y;
			skb_dragwindow_mousepos_x = skb_mouse_pos.x;
			skb_dragwindow_mousepos_y = skb_mouse_pos.y;
		}
	} else if (m != 0 && m->button == TEXTIM_MOUSE_UP) {
		if (current_mousecursor_key_push != -1) {
			SkbRow *key = k->rows + k->cur;

			if (!(key->flags & SKB_ROW_CHART)) {
				unsigned int code = key->cells[k->mode & SKB_MODE_CELLS].code;

				switch (code) {
				case SKB_CODE_BACKSPACE:
					skbcore_off_state_ctrl_code(k, SKB_CODE_BACKSPACE, SKB_ROW_PRESSED);
					break;
				case SKB_CODE_ENTER:
					skbcore_off_state_ctrl_code(k, SKB_CODE_ENTER, SKB_ROW_PRESSED);
					break;
				case SKB_CODE_SHIFT:
				case SKB_CODE_SHIFT_2:
					skbcore_release_shift(k, 0);
					break;
				case SKB_CODE_HELP:
					skbcore_off_state_ctrl_code(k, SKB_CODE_HELP, SKB_ROW_PRESSED);
					break;
				case SKB_CODE_DONE:
					skbcore_off_state_ctrl_code(k, SKB_CODE_DONE, SKB_ROW_PRESSED);
					break;
				}
			}
			k->held = 0;
		}
		current_mousecursor_key_push = -1;
		current_mousecursor_key_push_x = -1;
		current_mousecursor_key_push_y = -1;
		skb_dragwindow_status = TEXTIM_DRAG_NONE;
	} else {
		if (best >= 0 && current_mousecursor_key_push < 0 && skb_mouse_pushed == 0
		    && skb_dragwindow_status == TEXTIM_DRAG_NONE) {
			if (TextIM_arg.focusFollowsMouse != 0) {
				k->cur = best;
				g_cursorCol = col;
				g_cursorRow = row + g_topRow;
			}
			k->hover = best;
		}
	}
	return used;
}

/* Moves the focus to the side key or cell nearest to (px, py). */
void skbcode_searchfocus(SkbKey *k, int px, int py)
{
	int i;
	int r = 0, c = 0;
	int x = 0, y = 0;
	int best = -1;
	int col = -1;
	int row = -1;
	int bestDist = SKB_DIST_FAR;
	int dist;
	int cw = CHART_CELL;
	int ch = CHART_CELL;
	TexSprite rect;

	for (i = 0; (unsigned)i < (unsigned)k->rowCount; i++) {
		SkbRow *p = k->rows + i;

		if (p->flags & (SKB_ROW_INHIBITED | SKB_ROW_HIDDEN | SKB_ROW_CHART))
			continue;
		textimsub_poscheck_opt(k->x, k->y, &k->rects[p->rectIndex], px, py, &dist);
		if (dist < bestDist) {
			switch (i) {
			case SIDE_KEY_TOP_LEFT:
				best = SIDE_KEY_TOP_LEFT;
				col = COL_SIDE_LEFT;
				row = 0;
				bestDist = dist;
				break;
			case SIDE_KEY_TOP_RIGHT:
				best = SIDE_KEY_TOP_RIGHT;
				col = COL_SIDE_RIGHT;
				row = 0;
				bestDist = dist;
				break;
			case SIDE_KEY_TALL:
				best = SIDE_KEY_TALL;
				col = COL_SIDE_LEFT;
				row = 1;
				bestDist = dist;
				break;
			case SIDE_KEY_RIGHT:
				best = SIDE_KEY_RIGHT;
				col = COL_SIDE_RIGHT;
				row = 1;
				bestDist = dist;
				break;
			case SIDE_KEY_BOTTOM:
				best = SIDE_KEY_BOTTOM;
				col = COL_SIDE_LEFT;
				row = 3;
				bestDist = dist;
				break;
			}
		}
	}

	for (r = 0; r < CHART_ROWS; r++) {
		for (c = 0; c < CHART_COLS; c++) {
			x = c * cw + (cw >> 1) + CHART_X;
			y = r * ch + CHART_Y;
			rect.x = x;
			rect.y = y;
			rect.w = cw;
			rect.h = ch;
			textimsub_poscheck_opt(k->x, k->y, &rect, px, py, &dist);
			if (dist < bestDist) {
				best = g_rowFirstKey[r] + c;
				col = c;
				row = r;
				bestDist = dist;
			}
		}
	}

	if (best < 0) {
		best = 50;
		col = COL_SIDE_LEFT;
		row = 1;
	}
	k->cur = best;

	g_cursorCol = col;
	g_cursorRow = row + g_topRow;
}

void skbcode_init(void)
{
	g_topRow = 0;
	g_focusKey = -1;
}

void skbcode_shutdown(void)
{}

/* Loads the keyboard file and lists the chart rows of the code ranges in g_rowCode. */
int skbcode_loadresource(SkbKey *k, const char *path, int layout, SkbCodeRange *ranges)
{
	unsigned int p;
	int i;

	if (!skbcore_loadresource(k, path, layout))
		return 0;

	k->ranges = ranges;
	g_rowTotal = 0;
	memset(g_rowCode, 0, sizeof(g_rowCode));

	i = 0;
	while (k->ranges[i].start != 0 || k->ranges[i].end != 0) {
		p = k->ranges[i].start;
		while (p < k->ranges[i].end) {
			g_rowCode[g_rowTotal] = p;
			g_rowTotal++;
			p += CHART_COLS;
		}
		i++;
	}
	g_cursorCol = 0;
	g_cursorRow = 0;
	return 1;
}

/* Pad input of the code keyboard: circle presses the focused key; up and down move one row, two after
 * a long press (rep1) and four after a longer one (rep2), except on the left side keys. */
void skbcode_updatepad(SkbKey *k, int cur, int press, int repeat, int release, int rep1, int rep2)
{
	int dy;
	int dx;

	skbcore_updatepad_common(k, cur, press, repeat, release);

	if (repeat & TEXTIM_PAD_CIRCLE)
		skbcode_press_key(k);

	if (release & TEXTIM_PAD_CIRCLE) {
		SkbRow *key = k->rows + k->cur;

		if (!(key->flags & SKB_ROW_CHART)) {
			unsigned int code = key->cells[k->mode & SKB_MODE_CELLS].code;

			switch (code) {
			case SKB_CODE_BACKSPACE:
				skbcore_off_state_ctrl_code(k, SKB_CODE_BACKSPACE, SKB_ROW_PRESSED);
				break;
			case SKB_CODE_ENTER:
				skbcore_off_state_ctrl_code(k, SKB_CODE_ENTER, SKB_ROW_PRESSED);
				break;
			case SKB_CODE_SHIFT:
			case SKB_CODE_SHIFT_2:
				skbcore_release_shift(k, 0);
				break;
			case SKB_CODE_HELP:
				skbcore_off_state_ctrl_code(k, SKB_CODE_HELP, SKB_ROW_PRESSED);
				break;
			case SKB_CODE_DONE:
				skbcore_off_state_ctrl_code(k, SKB_CODE_DONE, SKB_ROW_PRESSED);
				break;
			}
		}
		k->held = 0;
	}

	dy = 0;
	if (repeat & TEXTIM_PAD_UP) {
		dy = -1;
		if (g_cursorCol != COL_SIDE_LEFT) {
			if (rep1 & TEXTIM_PAD_UP)
				dy = -2;
			if (rep2 & TEXTIM_PAD_UP)
				dy = dy * 2;
		}
	} else if (repeat & TEXTIM_PAD_DOWN) {
		dy = 1;
		if (g_cursorCol != COL_SIDE_LEFT) {
			if (rep1 & TEXTIM_PAD_DOWN)
				dy = 2;
			if (rep2 & TEXTIM_PAD_DOWN)
				dy = dy * 2;
		}
	}

	if (repeat & TEXTIM_PAD_LEFT) {
		dx = -1;
	} else {
		int m = repeat & TEXTIM_PAD_RIGHT;

		dx = m != 0;
	}

	skbcode_move_cursor(k, dx, dy);
}
