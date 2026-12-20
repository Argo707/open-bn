/*
 * Software keyboard core of the IME front end: loads a keyboard resource and
 * draws it, moves the cursor and the focus, and turns pad and mouse input on a
 * keyboard (SkbKey) into key codes for the FEP.
 */

#include "textim_debug.h"
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "textim_glob.h"
#include "skbcore.h"
#include "fepmain.h"
#include "skbmain.h"
#include "textim_arg.h"

#define IDEOGRAPHIC_SPACE 0x3000
#define CURSOR_CORNER_SIZE 13  /* pixels */
#define NAV_MAX_LINKS 30       /* nav links followed past hidden keys */

/* Mouse state of the keyboards: the key pushed and its chart cell, the window drag, the repeat counter. */
int current_mousecursor_key_push = -1;
int current_mousecursor_key_push_x = -1;
int current_mousecursor_key_push_y = -1;
int skb_dragwindow_status = TEXTIM_DRAG_NONE;
int mouse_repeat_ct = 0;

int fuwafuwa_alpha = 0;
SkbCodeList *inhibitChar = 0, *enableChar = 0, *inhibitCtrl = 0;

/* Texture rectangles of the four "fuwafuwa" cursor corners. */
const TexUv skbcore_g_uvCursors[4] = {
	{ 0x0d08, 0x09c8, 0x00d8, 0x00d8 },
	{ 0x0de0, 0x09c8, 0x00d8, 0x00d8 },
	{ 0x0d08, 0x0aa0, 0x00d8, 0x00d8 },
	{ 0x0de0, 0x0aa0, 0x00d8, 0x00d8 },
};

/* The space a space key sends, by input mode. */
static int g_kanaSpace[] = { IDEOGRAPHIC_SPACE, 0 };
static int g_plainSpace[] = { ' ', 0 };

/* Header of a keyboard resource: five tables (rects, uvs, rows, decos, box size), each as its size
 * in bytes and its offset from the start of the resource. */
typedef struct {
	unsigned int size;
	int rel;
} SkbResHeaderEntry;

static void skbcore_press_key(SkbKey *k);
static void skbcore_draw_cursor(SkbKey *k);
static void skbcore_release_key(SkbKey *k);
static void skbcore_send_arrow(SkbKey *k, int dx, int dy);
static void skbcore_reset_mode(SkbKey *k);

/* Window drag: window and mouse position at the start of the drag. */
int skb_dragwindow_orgpos_x;
int skb_dragwindow_orgpos_y;
int skb_dragwindow_mousepos_x;
int skb_dragwindow_mousepos_y;

/* The sequences of the two space keys, drawn pressed while triangle is down. */
static int g_spaceKey[2] = { ' ', 0 };
static int g_ideoSpaceKey[2] = { IDEOGRAPHIC_SPACE, 0 };

static __inline__ void skb_row_set_flag(SkbKey *k, int code, int mask)
{
	unsigned int i;
	SkbRow *row;
	int category = k->mode & SKB_MODE_CELLS;

	for (i = 0; i < (unsigned int)k->rowCount; i++) {
		row = &k->rows[i];
		if (row->cells[category].code == code) {
			row->flags |= mask;
			return;
		}
	}
}

static __inline__ void skb_row_clr_flag(SkbKey *k, int code, int mask)
{
	unsigned int i;
	SkbRow *row;
	int category = k->mode & SKB_MODE_CELLS;

	for (i = 0; i < (unsigned int)k->rowCount; i++) {
		row = &k->rows[i];
		if (row->cells[category].code == code) {
			row->flags &= ~mask;
			return;
		}
	}
}

/* The four cursor corners around rectangle `src`, `size` pixels wide and standing off it by `d`. */
static __inline__ void skbcore_cursor_corners(TexSprite *src, TexSprite *out, int size, unsigned int d)
{
	int i;
	unsigned int halfD;
	TexSprite *p;

	p = out;
	for (i = 0; i < 4; i++) {
		p->z = src->z;
		p->w = size;
		p->h = size;
		p++;
	}

	halfD = d >> 1;
	out[0].x = src->x - halfD;
	out[0].y = src->y - d;
	out[1].x = src->x + (src->w + 1) + (halfD - size);
	out[1].y = src->y - d;
	out[2].x = src->x - halfD;
	out[2].y = src->y + (src->h + 1) + (d - size);
	out[3].x = src->x + (src->w + 1) + (halfD - size);
	out[3].y = src->y + (src->h + 1) + (d - size);
}

/* 1 if no conversion is in progress. */
static __inline__ int skbcore_conv_idle(void)
{
	int en = 0;

	if (fepmain_runningconvert() == 0)
		en = 1;
	return en;
}

/* Sound of a space key: it types a space, or converts or moves through the candidates. */
static __inline__ void skbcore_space_sound(void)
{
	if (fepmain_havepreedit() == 0)
		textimsub_sound(TEXTIM_SE_KEY);
	else if (fepmain_runningconvert())
		textimsub_sound(TEXTIM_SE_MOVE);
	else
		textimsub_sound(TEXTIM_SE_CONVERT);
}

void skbcore_setinhibitchars(SkbCodeList *inhibit, SkbCodeList *enable, SkbCodeList *ctrl)
{
	inhibitChar = inhibit;
	enableChar = enable;
	inhibitCtrl = ctrl;
}

int skbcore_checkpressr1(SkbKey *k)
{
	return k->mode & SKB_MODE_SHIFT;
}

void skbcore_select(SkbKey *k)
{
	if ((unsigned)k->cur >= (unsigned)k->rowCount)
		k->cur = 0;
	skbcore_reset_mode(k);
	if ((unsigned)k->cur >= (unsigned)k->rowCount)
		k->cur = 0;
}

void skbcore_updatepad(SkbKey *k, int cur, int press, int repeat, int release)
{
	int dx, dy;

	skbcore_updatepad_common(k, cur, press, repeat, release);

	if (fepmain_runningconvert()) {
		if (press & TEXTIM_PAD_CIRCLE) {
			textimsub_sound(TEXTIM_SE_ENTER);
			fepmain_sendkey(FEP_KEY_CTRL | FEP_KEY_ENTER);
		}
	} else if (repeat & TEXTIM_PAD_CIRCLE) {
		skbcore_press_key(k);
	}
	if (release & TEXTIM_PAD_CIRCLE)
		skbcore_release_key(k);

	if (repeat & TEXTIM_PAD_UP)
		dy = -1;
	else if (repeat & TEXTIM_PAD_DOWN)
		dy = 1;
	else
		dy = 0;

	if (repeat & TEXTIM_PAD_LEFT)
		dx = -1;
	else if (repeat & TEXTIM_PAD_RIGHT)
		dx = 1;
	else
		dx = 0;

	if (fepmain_runningconvert())
		skbcore_send_arrow(k, dx, dy);
	else
		skbcore_move_cursor(k, dx, dy);
}

void skbcore_exec(SkbKey *k)
{
	if (current_mousecursor_key_push != -1) {
		if (mouse_repeat_ct >= skb_repeat_time1 + skb_repeat_time2)
			mouse_repeat_ct = skb_repeat_time1;
		if (mouse_repeat_ct == skb_repeat_time1)
			skbcore_press_key(k);
		mouse_repeat_ct++;
	}
	fuwafuwa_alpha = k->alpha[3];
	k->fuwafuwa = 0;
	skbcore_draw_key(k, 1);
	skbcore_draw_cursor(k);
}

int skbcore_runningconvert_enablekey(SkbKey *k, int key)
{
	return fepmain_runningconvert() == 0;
}

int skbcore_off_state_ctrl_code(SkbKey *k, int code, unsigned char mask)
{
	unsigned int i;
	int category;

	category = k->mode & SKB_MODE_CELLS;
	for (i = 0; i < (unsigned int)k->rowCount; i++) {
		if (k->rows[i].cells[category].code == code) {
			k->rows[i].flags &= ~mask;
			return 1;
		}
	}
	return 0;
}

int skbcore_on_state_ctrl_code(SkbKey *k, int code, unsigned char mask)
{
	unsigned int i;
	int category;

	category = k->mode & SKB_MODE_CELLS;
	for (i = 0; i < (unsigned int)k->rowCount; i++) {
		if (k->rows[i].cells[category].code == code) {
			k->rows[i].flags |= mask;
			return 1;
		}
	}
	return 0;
}

__inline__ int skbcore_on_state_key(SkbKey *k, int *codes, unsigned char mask)
{
	unsigned int i;
	int category;
	int *cellCodes, *p;

	category = k->mode & SKB_MODE_CELLS;
	for (i = 0; i < (unsigned int)k->rowCount; i++) {
		if (k->rows[i].flags & (SKB_ROW_INHIBITED | SKB_ROW_HIDDEN | SKB_ROW_CHART))
			continue;
		cellCodes = k->rows[i].cells[category].codes;
		p = codes;
		while (*p == *cellCodes) {
			if (*p == 0) {
				k->rows[i].flags |= mask;
				return 1;
			}
			p++;
			cellCodes++;
		}
	}
	return 0;
}

__inline__ int skbcore_off_state_key(SkbKey *k, int *codes, unsigned char mask)
{
	unsigned int i;
	int category;
	int *cellCodes, *p;

	category = k->mode & SKB_MODE_CELLS;
	for (i = 0; i < (unsigned int)k->rowCount; i++) {
		if (k->rows[i].flags & (SKB_ROW_INHIBITED | SKB_ROW_HIDDEN | SKB_ROW_CHART))
			continue;
		cellCodes = k->rows[i].cells[category].codes;
		p = codes;
		while (*p == *cellCodes) {
			if (*p == 0) {
				k->rows[i].flags &= ~mask;
				return 1;
			}
			p++;
			cellCodes++;
		}
	}
	return 0;
}

void skbcore_push_enter(SkbKey *k, int withCtrl)
{
	fepmain_sendkey(withCtrl != 0 ? FEP_KEY_CTRL | FEP_KEY_ENTER : FEP_KEY_ENTER);
}

void skbcore_push_editfinish(SkbKey *k)
{
	if (fepmain_havepreedit()) {
		while (fepmain_havepreedit())
			fepmain_sendkey(FEP_KEY_ENTER);
	} else {
		fepmain_sendkey(FEP_KEY_SHIFT | FEP_KEY_ENTER);
	}
}

void skbcore_push_leftarrow(SkbKey *k)
{
	if (SKB_LAYOUT_CONVERTS(k->layout))
		fepmain_sendkey((k->mode & SKB_MODE_SHIFT) ? FEP_KEY_SHIFT | FEP_KEY_LEFT : FEP_KEY_LEFT);
	else
		fepmain_recvkey((k->mode & SKB_MODE_SHIFT) ? FEP_KEY_SHIFT | FEP_KEY_LEFT : FEP_KEY_LEFT);
}

void skbcore_push_rightarrow(SkbKey *k)
{
	if (SKB_LAYOUT_CONVERTS(k->layout))
		fepmain_sendkey((k->mode & SKB_MODE_SHIFT) ? FEP_KEY_SHIFT | FEP_KEY_RIGHT : FEP_KEY_RIGHT);
	else
		fepmain_recvkey((k->mode & SKB_MODE_SHIFT) ? FEP_KEY_SHIFT | FEP_KEY_RIGHT : FEP_KEY_RIGHT);
}

void skbcore_push_uparrow(SkbKey *k)
{
	if (SKB_LAYOUT_CONVERTS(k->layout))
		fepmain_sendkey((k->mode & SKB_MODE_SHIFT) ? FEP_KEY_SHIFT | FEP_KEY_UP : FEP_KEY_UP);
	else
		fepmain_recvkey((k->mode & SKB_MODE_SHIFT) ? FEP_KEY_SHIFT | FEP_KEY_UP : FEP_KEY_UP);
}

void skbcore_push_downarrow(SkbKey *k)
{
	if (SKB_LAYOUT_CONVERTS(k->layout))
		fepmain_sendkey((k->mode & SKB_MODE_SHIFT) ? FEP_KEY_SHIFT | FEP_KEY_DOWN : FEP_KEY_DOWN);
	else
		fepmain_recvkey((k->mode & SKB_MODE_SHIFT) ? FEP_KEY_SHIFT | FEP_KEY_DOWN : FEP_KEY_DOWN);
}

__inline__ void skbcore_push_space(SkbKey *k)
{
	unsigned char mode = k->mode;
	int category = mode & SKB_MODE_CELLS;
	if (fepmain_havepreedit())
		goto preedit;
	if (category & SKB_MODE_KANA)
		fepmain_sendkey_string(g_kanaSpace);
	else
		fepmain_sendkey_string(g_plainSpace);
	return;
preedit:
	fepmain_sendkey(' ');
}

void skbcore_push_esc(SkbKey *k)
{
	skbmain_show_help_flag = 0;
	skbmain_show_help_pad_status = 0;
	skbcore_init_special_key(k, 1);
	fepmain_sendkey(FEP_KEY_ESCAPE);
}

void skbcore_push_backspace(SkbKey *k)
{
	if (SKB_LAYOUT_CONVERTS(k->layout)) {
		if (k->mode & SKB_MODE_SHIFT)
			fepmain_sendkey(FEP_KEY_DELETE);
		else
			fepmain_sendkey(FEP_KEY_BACKSPACE);
	} else {
		if (k->mode & SKB_MODE_SHIFT)
			fepmain_recvkey(FEP_KEY_DELETE);
		else
			fepmain_recvkey(FEP_KEY_BACKSPACE);
	}
}

void skbcore_cursor_fuwafuwa(SkbKey *k)
{
	fuwafuwa_alpha = k->alpha[3];
	k->fuwafuwa = 0;
}

void skbcore_make_cursor_pos(TexSprite *src, TexSprite *out, unsigned int widen)
{
	skbcore_cursor_corners(src, out, CURSOR_CORNER_SIZE, widen);
}

void skbcore_changealpha(SkbKey *k, int layer, int value)
{
	k->alpha[layer] = value;
}

void skbcore_move(SkbKey *k, int x, int y, int clamp)
{
	if (clamp != 0) {
		TextIM_Bounds *b = &TextIM_arg.screen;

		if (x + k->width > b->maxX - b->marginX)
			x = b->maxX - b->marginX - k->width;
		if (y + k->height > b->maxY - b->marginY)
			y = b->maxY - b->marginY - k->height;
		if (x < b->minX)
			x = b->minX;
		if (y < b->minY)
			y = b->minY;
	}

	k->x = x;
	k->y = y;
}

/* Moves the focus to the visible key nearest to (px, py). */
void skbcore_searchfocus(SkbKey *k, int px, int py)
{
	int i;
	int bestIndex = -1;
	int firstEligible = -1;
	int bestDist = SKB_DIST_FAR;

	for (i = 0; (unsigned)i < (unsigned)k->rowCount; i++) {
		SkbRow *row = &k->rows[i];
		int dist;

		if (row->flags & (SKB_ROW_HIDDEN | SKB_ROW_CHART))
			continue;

		textimsub_poscheck_opt(k->x, k->y, &k->rects[row->rectIndex], px, py, &dist);
		if (dist < bestDist) {
			bestIndex = i;
			bestDist = dist;
		}
		if (firstEligible < 0)
			firstEligible = i;
	}

	if (bestIndex < 0)
		bestIndex = firstEligible;
	if (bestIndex >= 0)
		k->cur = bestIndex;
}

unsigned char skbcore_getinputmode(SkbKey *k)
{
	return k->inputMode | ((k->mode & SKB_MODE_KANA) ? SKB_INPUTMODE_KANA : 0);
}

/* Greys out the keys the skbcore_setinhibitchars lists forbid: character keys whose sequence is in
 * `inhibit` or, without it, missing from `permit`, and with either list the function keys in `ctrl`. */
static void skbcore_apply_inhibit(SkbKey *k, SkbCodeList *inhibit, SkbCodeList *permit, SkbCodeList *ctrl)
{
	unsigned int i, j;
	int category;

	if (inhibit != 0) {
		category = k->mode & SKB_MODE_CELLS;
		for (i = 0; i < (unsigned int)k->rowCount; i++) {
			if (k->rows[i].cells[category].code != SKB_CODE_CHARS) {
				if (ctrl != 0) {
					for (j = 0; j < ctrl->count; j++) {
						if (k->rows[i].cells[category].code == ctrl->seq[j][0])
							k->rows[i].flags |= SKB_ROW_INHIBITED;
					}
				}
			} else {
				for (j = 0; j < inhibit->count; j++) {
					if (memcmp(k->rows[i].cells[category].codes, inhibit->seq[j],
					        sizeof(inhibit->seq[j]))
					    == 0)
						k->rows[i].flags |= SKB_ROW_INHIBITED;
				}
			}
		}
	} else if (permit != 0) {
		category = k->mode & SKB_MODE_CELLS;
		for (i = 0; i < (unsigned int)k->rowCount; i++) {
			if (k->rows[i].cells[category].code != SKB_CODE_CHARS) {
				if (ctrl != 0) {
					for (j = 0; j < ctrl->count; j++) {
						if (k->rows[i].cells[category].code == ctrl->seq[j][0])
							k->rows[i].flags |= SKB_ROW_INHIBITED;
					}
				}
			} else {
				int found = 0;
				for (j = 0; j < permit->count; j++) {
					if (memcmp(k->rows[i].cells[category].codes, permit->seq[j],
					        sizeof(permit->seq[j]))
					    == 0)
						found = 1;
				}
				if (!found)
					k->rows[i].flags |= SKB_ROW_INHIBITED;
			}
		}
	}
}

/* Greys out the SKB_CODE_ALT key of the hiragana keyboard; on the katakana and alphabetic
 * keyboards shows the kana key as the fixed input of the FEP sets it. */
static void skbcore_update_convert_key(SkbKey *k)
{
	int fixA, fixB;

	fepmain_getsoftkbdfixinput(&fixA, &fixB);

	switch (k->layout) {
	case SKB_LAYOUT_HIRAGANA:
		skb_row_set_flag(k, SKB_CODE_ALT, SKB_ROW_INHIBITED);
		break;
	case SKB_LAYOUT_KATAKANA:
		if (fixB == 1)
			skb_row_clr_flag(k, SKB_CODE_KANA, SKB_ROW_PRESSED);
		else
			skb_row_set_flag(k, SKB_CODE_KANA, SKB_ROW_PRESSED);
		break;
	case SKB_LAYOUT_ABC:
	case SKB_LAYOUT_NUMBERS:
	case SKB_LAYOUT_QWERTY:
		if (fixB == 2)
			skb_row_set_flag(k, SKB_CODE_KANA, SKB_ROW_PRESSED);
		else
			skb_row_clr_flag(k, SKB_CODE_KANA, SKB_ROW_PRESSED);
		break;
	default:
		break;
	}

	fepmain_setskbmode(k->mode, k->layout);
}

/* Enables again the visible character keys, the kana key (but on the hiragana and code keyboards)
 * and the ABC/QWERTY key (on those two keyboards). */
static void skbcore_update_ctrl_enable(SkbKey *k)
{
	unsigned int i;
	int category = k->mode & SKB_MODE_CELLS;

	for (i = 0; i < k->rowCount; i++) {
		if (k->rows[i].cells[category].code == SKB_CODE_KANA) {
			if (k->layout != SKB_LAYOUT_HIRAGANA && k->layout != SKB_LAYOUT_SYMBOLS)
				k->rows[i].flags &= ~SKB_ROW_INHIBITED;
		}
		if (k->rows[i].cells[category].code == SKB_CODE_ABC_QWERTY) {
			if (k->layout == SKB_LAYOUT_ABC || k->layout == SKB_LAYOUT_QWERTY)
				k->rows[i].flags &= ~SKB_ROW_INHIBITED;
		}
		if (k->rows[i].cells[category].code == SKB_CODE_CHARS) {
			if (!(k->rows[i].flags & SKB_ROW_HIDDEN))
				k->rows[i].flags &= ~SKB_ROW_INHIBITED;
		}
	}
}

/* Releases every key and the mouse, and sets the cell set the keyboard starts with. */
static void skbcore_reset_mode(SkbKey *k)
{
	unsigned int i;
	int fixA, fixB;

	current_mousecursor_key_push = -1;
	current_mousecursor_key_push_x = -1;
	current_mousecursor_key_push_y = -1;
	skb_dragwindow_status = TEXTIM_DRAG_NONE;
	mouse_repeat_ct = 0;

	k->held = 0;
	for (i = 0; i < (unsigned int)k->rowCount; i++)
		k->rows[i].flags &= ~SKB_ROW_PRESSED;

	fepmain_getsoftkbdfixinput(&fixA, &fixB);

	switch (k->layout) {
	case SKB_LAYOUT_HIRAGANA:
		k->mode = SKB_MODE_KANA | SKB_MODE_ALT;
		break;
	case SKB_LAYOUT_KATAKANA:
		if (fixB == 1)
			k->mode = 0;
		else
			k->mode = SKB_MODE_KANA;
		break;
	case SKB_LAYOUT_ABC:
	case SKB_LAYOUT_NUMBERS:
	case SKB_LAYOUT_QWERTY:
		if (fixB == 2)
			k->mode = SKB_MODE_KANA;
		else
			k->mode = 0;
		break;
	default:
		k->mode = 0;
		break;
	}

	fepmain_setskbmode(k->mode, k->layout);
	skbcore_update_ctrl_enable(k);
	skbcore_update_convert_key(k);
	skbcore_apply_inhibit(k, inhibitChar, enableChar, inhibitCtrl);
}

/* Releases every key but the SKB_CODE_ALT and kana toggles; with keepLock a latched shift stays. */
void skbcore_init_special_key(SkbKey *k, unsigned char keepLock)
{
	unsigned int i;
	int category;

	category = k->mode & SKB_MODE_CELLS;
	for (i = 0; i < (unsigned int)k->rowCount; i++) {
		if (k->rows[i].cells[category].code == SKB_CODE_SHIFT
		    || k->rows[i].cells[category].code == SKB_CODE_SHIFT_2) {
			if (keepLock != 0) {
				if (!(k->mode & SKB_MODE_SHIFT_LOCK)) {
					k->mode &= ~SKB_MODE_SHIFT;
					k->rows[i].flags &= ~SKB_ROW_PRESSED;
				}
			} else {
				k->mode &= ~(SKB_MODE_SHIFT | SKB_MODE_SHIFT_LOCK);
				k->rows[i].flags &= ~SKB_ROW_PRESSED;
			}
		} else if (k->rows[i].cells[category].code != SKB_CODE_ALT
		    && k->rows[i].cells[category].code != SKB_CODE_KANA) {
			k->rows[i].flags &= ~SKB_ROW_PRESSED;
		}
	}
}

/* Loads keyboard file `path` and resets the keyboard; returns 0 if the file cannot be read. */
int skbcore_loadresource(SkbKey *k, const char *path, int layout)
{
	int fd, size, i;
	SkbResHeaderEntry *hdr;
	void *buf;
	TexUv *uv;
	TexSprite src;
	int outX, outY, outX2, outY2;

	skbcore_deleteresource_noreuse(k);

	if (k->resource == 0) {  /* redundant as written */
		fd = open(path, O_RDONLY);
		if (fd < 0)
			return 0;
		size = lseek(fd, 0, SEEK_END);
		lseek(fd, 0, SEEK_SET);
		if (size <= 0)
			return 0;

		buf = TextIM_arg.memalign(16, size);
		k->resource = (int)buf;
		if (buf == 0)
			return 0;

		read(fd, buf, size);
		close(fd);
	}

	hdr = (SkbResHeaderEntry *)k->resource;
	if (hdr->size != 0) {
		k->rects = (TexSprite *)(k->resource + hdr->rel);
		k->rectCount = hdr->size / sizeof(TexSprite);
	}
	hdr++;
	if (hdr->size != 0) {
		k->uvs = (TexUv *)(k->resource + hdr->rel);
		k->uvCount = hdr->size / sizeof(TexUv);
	}
	hdr++;
	if (hdr->size != 0) {
		k->rows = (SkbRow *)(k->resource + hdr->rel);
		k->rowCount = hdr->size / sizeof(SkbRow);
	}
	hdr++;
	if (hdr->size != 0) {
		k->decos = (SkbDeco *)(k->resource + hdr->rel);
		k->decoCount = hdr->size / sizeof(SkbDeco);
	}
	hdr++;
	if (hdr->size != 0) {
		k->boxSize = k->resource + hdr->rel;
	}

	/* Pixels to texels in 12.4 fixed point, on texel centers. */
	uv = k->uvs;
	for (i = 0; (unsigned)i < (unsigned)k->uvCount; i++) {
		uv[i].u = uv[i].u * 16 + 8;
		uv[i].v = uv[i].v * 16 + 8;
		uv[i].w = (uv[i].w - 1) * 16 + 8;
		uv[i].h = (uv[i].h - 1) * 16 + 8;
	}

	src.x = 0;
	src.y = 0;
	src.w = *(unsigned short *)(k->boxSize + 0);
	src.h = *(unsigned short *)(k->boxSize + 4);
	textimsub_calc_opt(&src, &outX, &outY, &outX2, &outY2);

	k->mode = 0;
	k->layout = layout;
	k->width = outX2;
	k->height = outY2;

	skbcore_reset_mode(k);

	return 1;
}

/*
 * Draws the keyboard in three texture passes: the decorations (only if `full`), the key backgrounds
 * (grey when inhibited, 60% brighter when pressed) and the glyphs (highlighted under the cursor or
 * the mouse). Keys and glyphs are dimmed while a conversion runs.
 */
void skbcore_draw_key(SkbKey *k, int full)
{
	unsigned int i;
	unsigned char category = k->mode & SKB_MODE_CELLS;
	unsigned int color;
	unsigned int alpha;
	SkbCell *cell;
	SkbRow *row;
	int en;

	if (full) {
		textimsub_tex_use(TEXTIM_TEX_SKB_BG);
		for (i = 0; i < (unsigned int)k->decoCount; i++) {
			SkbDeco *d = k->decos + i;
			color = ((unsigned int)k->alpha[0] << 24) | (d->color & 0x00ffffff);
			textimsub_tex_opt(color, k->x, k->y, &k->rects[d->rect], &k->uvs[d->tex]);
		}
	}

	textimsub_tex_use(TEXTIM_TEX_SKB_BUTTON);
	for (i = 0; i < (unsigned int)k->rowCount; i++) {
		unsigned int tex;

		row = &k->rows[i];
		cell = &row->cells[category];
		if (row->flags & (SKB_ROW_HIDDEN | SKB_ROW_CHART))
			continue;
		alpha = k->alpha[1];
		if (fepmain_runningconvert())
			alpha = SKB_ALPHA_DIMMED;

		if (cell->code == SKB_CODE_KANA && (category & SKB_MODE_KANA))  /* redundant as written */
			tex = cell->glyphAlt;
		else
			tex = cell->glyph;

		if ((row->flags & SKB_ROW_INHIBITED) && cell->code != SKB_CODE_KANA) {
			tex = row->texNormal;
			color = (alpha << 24) | 0x00808080;
		} else if ((k->held != 0 && k->cur == (int)i) || (row->flags & SKB_ROW_PRESSED)) {
			unsigned int c = row->color;
			tex = row->texHigh;
			color = (alpha << 24)
			    | (((((c & 0xff) * 160) / 100) & 0xff) | ((((c & 0xff00) * 160) / 100) & 0xff00)
			          | ((((c & 0xff0000) * 160) / 100) & 0xff0000) | (c & 0xff000000))
			        & 0x00ffffff;
		} else {
			unsigned int c = row->color;
			tex = row->texNormal;
			color = (alpha << 24) | (c & 0x00ffffff);
		}

		textimsub_tex_opt(color, k->x, k->y, &k->rects[row->rectIndex], &k->uvs[tex]);
	}

	textimsub_tex_use(TEXTIM_TEX_SKB_KEY);
	for (i = 0; i < (unsigned int)k->rowCount; i++) {
		unsigned int tex;

		row = &k->rows[i];
		cell = &row->cells[category];
		if (row->flags & (SKB_ROW_HIDDEN | SKB_ROW_CHART))
			continue;
		color = 0x80a0a0a0;
		alpha = k->alpha[2];
		if (!skbcore_conv_idle() || (row->flags & SKB_ROW_INHIBITED))
			alpha = SKB_ALPHA_DIMMED;
		color = (alpha << 24) | (color & 0x00ffffff);

		tex = cell->glyph;
		if (cell->code == SKB_CODE_KANA && (category & SKB_MODE_KANA))
			tex = cell->glyphAlt;
		if (cell->code == SKB_CODE_DONE) {
			en = skbcore_conv_idle();
			color = 0x80ffff50;
			if (!en)
				color = 0x40ffff50;
		}
		if (!(row->flags & SKB_ROW_INHIBITED)) {
			if (cell->code == SKB_CODE_BACKSPACE && (category & SKB_MODE_SHIFT))
				tex = cell->glyphAlt;
			if (k->hover != (int)i) {
				if (k->cur != (int)i)
					goto draw3;
				if (!skbcore_conv_idle())
					goto draw3;
			}
			if (!(row->flags & SKB_ROW_INHIBITED) && alpha != SKB_ALPHA_DIMMED
			    && cell->code != SKB_CODE_DONE)
				color = ((unsigned int)k->alpha[3] << 24) | 0x00ff9090;
		}
draw3:
		textimsub_tex_opt(color, k->x, k->y, &k->rects[row->glyphRect], &k->uvs[tex]);
	}
}

/* Draws the four cursor corners around the focused key, but not during a conversion. */
static void skbcore_draw_cursor(SkbKey *k)
{
	unsigned int color;
	int i;

	color = ((unsigned int)(unsigned char)fuwafuwa_alpha << 24) | 0x00b0b0b0;
	if (fepmain_runningconvert())
		return;

	textimsub_tex_use(TEXTIM_TEX_SKB_BUTTON);

	skbcore_cursor_corners(&k->rects[k->rows[k->cur].rectIndex], k->cursorQuad, CURSOR_CORNER_SIZE, k->fuwafuwa);

	for (i = 0; i < 4; i++)
		textimsub_tex_opt(color, k->x, k->y, &k->cursorQuad[i], &skbcore_g_uvCursors[i]);
}

void skbcore_push_shift(SkbKey *k, int toggle)
{
	int state;

	if (toggle == 0)
		k->mode = (k->mode | SKB_MODE_SHIFT) & ~SKB_MODE_SHIFT_LOCK;
	else
		k->mode = k->mode ^ (SKB_MODE_SHIFT | SKB_MODE_SHIFT_LOCK);

	state = k->mode;
	state &= SKB_MODE_SHIFT;
	if (state) {
		skb_row_set_flag(k, SKB_CODE_SHIFT, SKB_ROW_PRESSED);
		skb_row_set_flag(k, SKB_CODE_SHIFT_2, SKB_ROW_PRESSED);
	} else {
		skb_row_clr_flag(k, SKB_CODE_SHIFT, SKB_ROW_PRESSED);
		skb_row_clr_flag(k, SKB_CODE_SHIFT_2, SKB_ROW_PRESSED);
	}

	skbcore_update_ctrl_enable(k);
	skbcore_apply_inhibit(k, inhibitChar, enableChar, inhibitCtrl);
}

/* Releases the latched shift (`latched`) or the one held on the pad. */
void skbcore_release_shift(SkbKey *k, int latched)
{
	int state;

	if (latched == 0) {
		if (!(k->mode & SKB_MODE_SHIFT_LOCK))
			k->mode &= ~(SKB_MODE_SHIFT | SKB_MODE_SHIFT_LOCK);
	} else {
		if (k->mode & SKB_MODE_SHIFT_LOCK)
			k->mode &= ~(SKB_MODE_SHIFT | SKB_MODE_SHIFT_LOCK);
	}

	state = k->mode;
	state &= SKB_MODE_SHIFT;
	if (!state) {
		skb_row_clr_flag(k, SKB_CODE_SHIFT, SKB_ROW_PRESSED);
		skb_row_clr_flag(k, SKB_CODE_SHIFT_2, SKB_ROW_PRESSED);
	}

	skbcore_update_ctrl_enable(k);
	skbcore_apply_inhibit(k, inhibitChar, enableChar, inhibitCtrl);
}

/* Toggles the alternate cell set and shows its key pressed or not. */
static void skbcore_toggle_alt(SkbKey *k)
{
	int state;

	k->mode ^= SKB_MODE_ALT;
	skbcore_update_ctrl_enable(k);
	skbcore_apply_inhibit(k, inhibitChar, enableChar, inhibitCtrl);

	state = k->mode;
	state &= SKB_MODE_ALT;
	if (state)
		skb_row_set_flag(k, SKB_CODE_ALT, SKB_ROW_PRESSED);
	else
		skb_row_clr_flag(k, SKB_CODE_ALT, SKB_ROW_PRESSED);
}

/* Toggles SKB_MODE_KANA (kana/alphabetic), shows the kana key pressed or not and clears the
 * preedit. Does nothing on the hiragana keyboard. */
static void skbcore_toggle_kana(SkbKey *k)
{
	int state;

	if (k->layout == SKB_LAYOUT_HIRAGANA)
		return;

	state = k->mode ^ SKB_MODE_KANA;
	k->mode = state;
	state &= SKB_MODE_KANA;
	if (state)
		skb_row_set_flag(k, SKB_CODE_KANA, SKB_ROW_PRESSED);
	else
		skb_row_clr_flag(k, SKB_CODE_KANA, SKB_ROW_PRESSED);

	fepmain_clearpreedit();
	skbcore_update_ctrl_enable(k);
	skbcore_apply_inhibit(k, inhibitChar, enableChar, inhibitCtrl);
	fepmain_setskbmode(k->mode, -1);
}

/* Runs the focused key: a function key its SKB_CODE_* action, a character key its code sequence;
 * a space key sends the space of the input mode, or converts the preedit. */
static void skbcore_press_key(SkbKey *k)
{
	int cur = k->cur;
	int category = k->mode & SKB_MODE_CELLS;
	SkbCell *cell;
	int code;

	if (k->rows[cur].flags & SKB_ROW_INHIBITED) {
		textimsub_sound(TEXTIM_SE_BACK);
		return;
	}

	cell = &k->rows[cur].cells[category];
	code = cell->code;
	if (code != SKB_CODE_CHARS) {
		switch (code) {
		case SKB_CODE_ALT:
			textimsub_sound(TEXTIM_SE_KEY);
			skbcore_toggle_alt(k);
			return;
		case SKB_CODE_SHIFT:
		case SKB_CODE_SHIFT_2:
			textimsub_sound(TEXTIM_SE_KEY);
			skbcore_push_shift(k, 1);
			return;
		case SKB_CODE_BACKSPACE:
			textimsub_sound(TEXTIM_SE_BACK);
			skbcore_push_backspace(k);
			break;
		case SKB_CODE_ENTER:
			if (fepmain_runningconvert())  /* redundant as written */
				textimsub_sound(TEXTIM_SE_ENTER);
			else
				textimsub_sound(TEXTIM_SE_ENTER);
			skbcore_push_enter(k, k->mode & SKB_MODE_SHIFT);
			break;
		case SKB_CODE_UP:
			if (fepmain_runningconvert())  /* redundant as written */
				textimsub_sound(TEXTIM_SE_MOVE);
			else
				textimsub_sound(TEXTIM_SE_MOVE);
			skbcore_push_uparrow(k);
			break;
		case SKB_CODE_DOWN:
			if (fepmain_runningconvert())  /* redundant as written */
				textimsub_sound(TEXTIM_SE_MOVE);
			else
				textimsub_sound(TEXTIM_SE_MOVE);
			skbcore_push_downarrow(k);
			break;
		case SKB_CODE_LEFT:
			textimsub_sound(TEXTIM_SE_MOVE);
			skbcore_push_leftarrow(k);
			break;
		case SKB_CODE_RIGHT:
			textimsub_sound(TEXTIM_SE_MOVE);
			skbcore_push_rightarrow(k);
			break;
		case SKB_CODE_HELP:
			if (fepmain_runningconvert())
				break;
			k->held = 0;
			textimsub_sound(TEXTIM_SE_HELP);
			skbmain_show_help_flag = 1;
			skbmain_show_help_pad_status = 0;
			skbmain_show_help_mouse_status = 0;
			skb_dragwindow_status = TEXTIM_DRAG_NONE;
			current_mousecursor_key_push = -1;
			current_mousecursor_key_push_x = -1;
			current_mousecursor_key_push_y = -1;
			return;
		case SKB_CODE_KANA:
			textimsub_sound(TEXTIM_SE_MODE);
			skbcore_toggle_kana(k);
			return;
		case SKB_CODE_TAB:
			textimsub_sound(TEXTIM_SE_KEY);
			if (SKB_LAYOUT_CONVERTS(k->layout))
				fepmain_sendkey((k->mode & SKB_MODE_SHIFT) ? FEP_KEY_SHIFT | FEP_KEY_TAB : FEP_KEY_TAB);
			else
				fepmain_recvkey((k->mode & SKB_MODE_SHIFT) ? FEP_KEY_SHIFT | FEP_KEY_TAB : FEP_KEY_TAB);
			break;
		case SKB_CODE_ABC_QWERTY:
			if (fepmain_runningconvert())
				break;
			k->held = 0;
			skb_dragwindow_status = TEXTIM_DRAG_NONE;
			current_mousecursor_key_push = -1;
			current_mousecursor_key_push_x = -1;
			current_mousecursor_key_push_y = -1;
			skbmain_abcqwerty();
			return;
		case SKB_CODE_DONE:
			textimsub_sound(TEXTIM_SE_ENTER);
			skbcore_push_editfinish(k);
			break;
		default:
			break;
		}
	} else {
		int first = cell->codes[0];

		if (first == ' ' || first == IDEOGRAPHIC_SPACE) {
			skbcore_space_sound();
			skbcore_push_space(k);
		} else {
			textimsub_sound(TEXTIM_SE_KEY);
			fepmain_sendkey_string(k->rows[cur].cells[category].codes);
		}
		skbcore_release_shift(k, 1);
	}

	k->held = 1;
}

/* Releases the focused key; a character key also releases a latched shift. */
static void skbcore_release_key(SkbKey *k)
{
	int code = k->rows[k->cur].cells[k->mode & SKB_MODE_CELLS].code;

	if (code != SKB_CODE_CHARS) {
		switch (code) {
		case SKB_CODE_SHIFT:
		case SKB_CODE_SHIFT_2:
			skbcore_release_shift(k, 0);
			break;
		case SKB_CODE_BACKSPACE:
			skb_row_clr_flag(k, SKB_CODE_BACKSPACE, SKB_ROW_PRESSED);
			break;
		case SKB_CODE_ENTER:
			skb_row_clr_flag(k, SKB_CODE_ENTER, SKB_ROW_PRESSED);
			break;
		case SKB_CODE_UP:
			skb_row_clr_flag(k, SKB_CODE_UP, SKB_ROW_PRESSED);
			break;
		case SKB_CODE_DOWN:
			skb_row_clr_flag(k, SKB_CODE_DOWN, SKB_ROW_PRESSED);
			break;
		case SKB_CODE_LEFT:
			skb_row_clr_flag(k, SKB_CODE_LEFT, SKB_ROW_PRESSED);
			break;
		case SKB_CODE_RIGHT:
			skb_row_clr_flag(k, SKB_CODE_RIGHT, SKB_ROW_PRESSED);
			break;
		case SKB_CODE_HELP:
			skb_row_clr_flag(k, SKB_CODE_HELP, SKB_ROW_PRESSED);
			break;
		case SKB_CODE_TAB:
			skb_row_clr_flag(k, SKB_CODE_TAB, SKB_ROW_PRESSED);
			break;
		case SKB_CODE_DONE:
			skb_row_clr_flag(k, SKB_CODE_DONE, SKB_ROW_PRESSED);
			break;
		case SKB_CODE_ALT:
		default:
			break;
		}
	} else {
		skbcore_release_shift(k, 1);
	}

	k->held = 0;
}

/* Sends the arrow keys of a pad move during a conversion; without one, up and down only play
 * TEXTIM_SE_BACK. */
static void skbcore_send_arrow(SkbKey *k, int dx, int dy)
{
	if (dx == 0 && dy == 0)
		return;
	if (dy < 0) {
		if (fepmain_runningconvert()) {
			textimsub_sound(TEXTIM_SE_MOVE);
			skbcore_push_uparrow(k);
		} else {
			textimsub_sound(TEXTIM_SE_BACK);
		}
	} else if (dy > 0) {
		if (fepmain_runningconvert()) {
			textimsub_sound(TEXTIM_SE_MOVE);
			skbcore_push_downarrow(k);
		} else {
			textimsub_sound(TEXTIM_SE_BACK);
		}
	}
	if (dx < 0) {
		textimsub_sound(TEXTIM_SE_MOVE);
		skbcore_push_leftarrow(k);
	} else if (dx > 0) {
		textimsub_sound(TEXTIM_SE_MOVE);
		skbcore_push_rightarrow(k);
	}
}

/* Moves the focus |dy| and then |dx| keys along the nav links, skipping hidden keys; if no visible
 * key comes within NAV_MAX_LINKS links, that move is undone. */
void skbcore_move_cursor(SkbKey *k, int dx, int dy)
{
	int idx, attempt, saved, dir;

	if (dx == 0 && dy == 0)
		return;

	if (dy != 0) {
		saved = k->cur;
		if (dy < 0) {
			dir = SKB_NAV_UP;
			while (dy < 0) {
				k->cur = k->rows[k->cur].nav[dir];
				dy++;
			}
		} else {
			dir = SKB_NAV_DOWN;
			if (dy > 0) {  /* redundant as written */
				do {
					k->cur = k->rows[k->cur].nav[dir];
				} while (--dy != 0);
			}
		}

		idx = k->cur;
		for (attempt = 0; attempt < NAV_MAX_LINKS; attempt++) {
			if (!(k->rows[idx].flags & SKB_ROW_HIDDEN)) {
				k->cur = idx;
				break;
			}
			idx = k->rows[idx].nav[dir];
		}
		if (attempt >= NAV_MAX_LINKS)
			k->cur = saved;
	}

	if (dx != 0) {
		saved = k->cur;
		if (dx < 0) {
			dir = SKB_NAV_LEFT;
			while (dx < 0) {
				k->cur = k->rows[k->cur].nav[dir];
				dx++;
			}
		} else {
			dir = SKB_NAV_RIGHT;
			if (dx > 0) {  /* redundant as written */
				do {
					k->cur = k->rows[k->cur].nav[dir];
				} while (--dx != 0);
			}
		}

		idx = k->cur;
		for (attempt = 0; attempt < NAV_MAX_LINKS; attempt++) {
			if (!(k->rows[idx].flags & SKB_ROW_HIDDEN)) {
				k->cur = idx;
				break;
			}
			idx = k->rows[idx].nav[dir];
		}
		if (attempt >= NAV_MAX_LINKS)
			k->cur = saved;
	}

	k->held = 0;
}

/* Pad shortcuts of every keyboard: R1 shift, L2 and R2 left and right, triangle space, square
 * Backspace, select the next keyboard, start done, cross Escape. */
void skbcore_updatepad_common(SkbKey *k, int cur, int press, int repeat, int release)
{
	int pressSelect;
	int pressL2, repeatL2, releaseL2;
	int pressR2, repeatR2, releaseR2;
	int pressTriangle, repeatTriangle, releaseTriangle;
	int pressSquare, repeatSquare, releaseSquare;

	(void)cur;

	if (press & TEXTIM_PAD_R1) {
		textimsub_sound(TEXTIM_SE_KEY);
		skbcore_push_shift(k, 0);
	}
	if (repeat & TEXTIM_PAD_R1)
		skbcore_push_shift(k, 0);
	if (release & TEXTIM_PAD_R1) {
		skbcore_push_shift(k, 0);
		skbcore_release_shift(k, 0);
	}

	pressL2 = press & TEXTIM_PAD_L2;
	repeatL2 = repeat & TEXTIM_PAD_L2;
	releaseL2 = release & TEXTIM_PAD_L2;
	pressR2 = press & TEXTIM_PAD_R2;
	repeatR2 = repeat & TEXTIM_PAD_R2;
	releaseR2 = release & TEXTIM_PAD_R2;
	pressTriangle = press & TEXTIM_PAD_TRIANGLE;
	repeatTriangle = repeat & TEXTIM_PAD_TRIANGLE;
	releaseTriangle = release & TEXTIM_PAD_TRIANGLE;
	pressSquare = press & TEXTIM_PAD_SQUARE;
	repeatSquare = repeat & TEXTIM_PAD_SQUARE;
	releaseSquare = release & TEXTIM_PAD_SQUARE;
	pressSelect = press & TEXTIM_PAD_SELECT;

	if (pressL2) {
		skb_row_set_flag(k, SKB_CODE_LEFT, SKB_ROW_PRESSED);
	}
	if (repeatL2) {
		textimsub_sound(TEXTIM_SE_MOVE);
		skb_row_set_flag(k, SKB_CODE_LEFT, SKB_ROW_PRESSED);
		skbcore_push_leftarrow(k);
	}
	if (releaseL2) {
		skb_row_clr_flag(k, SKB_CODE_LEFT, SKB_ROW_PRESSED);
	}
	if (pressR2) {
		skb_row_set_flag(k, SKB_CODE_RIGHT, SKB_ROW_PRESSED);
	}
	if (repeatR2) {
		textimsub_sound(TEXTIM_SE_MOVE);
		skb_row_set_flag(k, SKB_CODE_RIGHT, SKB_ROW_PRESSED);
		skbcore_push_rightarrow(k);
	}
	if (releaseR2) {
		skb_row_clr_flag(k, SKB_CODE_RIGHT, SKB_ROW_PRESSED);
	}
	if (pressTriangle) {
		skbcore_on_state_key(k, g_spaceKey, SKB_ROW_PRESSED);
		skbcore_on_state_key(k, g_ideoSpaceKey, SKB_ROW_PRESSED);
	}
	if (repeatTriangle) {
		skbcore_space_sound();
		skbcore_on_state_key(k, g_spaceKey, SKB_ROW_PRESSED);
		skbcore_on_state_key(k, g_ideoSpaceKey, SKB_ROW_PRESSED);
		skbcore_push_space(k);
	}
	if (releaseTriangle) {
		skbcore_off_state_key(k, g_spaceKey, SKB_ROW_PRESSED);
		skbcore_off_state_key(k, g_ideoSpaceKey, SKB_ROW_PRESSED);
	}
	if (pressSquare) {
		skb_row_set_flag(k, SKB_CODE_BACKSPACE, SKB_ROW_PRESSED);
	}
	if (repeatSquare) {
		textimsub_sound(TEXTIM_SE_BACK);
		skb_row_set_flag(k, SKB_CODE_BACKSPACE, SKB_ROW_PRESSED);
		skbcore_push_backspace(k);
	}
	if (releaseSquare) {
		skb_row_clr_flag(k, SKB_CODE_BACKSPACE, SKB_ROW_PRESSED);
	}
	if (pressSelect) {
		k->held = 0;
		skbmain_modebar_next();
		return;
	}
	if (press & TEXTIM_PAD_START) {
		textimsub_sound(TEXTIM_SE_ENTER);
		skbcore_push_editfinish(k);
		skb_row_set_flag(k, SKB_CODE_DONE, SKB_ROW_PRESSED);
	}
	if (release & TEXTIM_PAD_START) {
		skb_row_clr_flag(k, SKB_CODE_DONE, SKB_ROW_PRESSED);
	}
	if (press & TEXTIM_PAD_CROSS) {
		textimsub_sound(TEXTIM_SE_CANCEL);
		skbcore_push_esc(k);
	}
}

/* Mouse input: window drag, then the key under the mouse, pressed on a click. Returns `used`, set
 * when the event was taken. */
int skbcore_updatemouse(SkbKey *k, TextIMMouse *m, int used)
{
	int found = -1;
	unsigned int i;
	int button;

	k->hover = -1;
	if (skb_dragwindow_status > TEXTIM_DRAG_NONE) {
		if (!(TextIM_arg.flags & TEXTIM_FLAG_DRAG_SKB)) {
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

	if (used == 0) {
		for (i = 0; i < (unsigned int)k->rowCount; i++) {
			SkbRow *row = &k->rows[i];
			if (!(row->flags & (SKB_ROW_INHIBITED | SKB_ROW_HIDDEN | SKB_ROW_CHART))) {
				int enable = 0;
				if (fepmain_runningconvert() == 0)
					enable = 1;
				if (enable) {
					if (textimsub_mousecheck_opt(k->x, k->y, &k->rects[row->rectIndex])) {
						found = i;
						used = 1;
						goto click;
					}
				}
			}
		}
	}
click:
	if (m == 0)
		goto hover;
	button = m->button;
	if (button != TEXTIM_MOUSE_DOWN)
		goto released;

	skb_dragwindow_status = TEXTIM_DRAG_NONE;
	if (found >= 0) {
		mouse_repeat_ct = 0;
		k->cur = found;
		current_mousecursor_key_push = found;
		current_mousecursor_key_push_x = -1;
		current_mousecursor_key_push_y = -1;
		skbcore_press_key(k);
		goto done;
	}
	if (used != 0)
		goto done;
	if (skb_mouse_pos.x < k->x)
		goto done;
	if (skb_mouse_pos.x >= k->x + k->width)
		goto done;
	if (skb_mouse_pos.y < k->y)
		goto done;
	if (skb_mouse_pos.y >= k->y + k->height)
		goto done;
	if (fepmain_runningconvert())
		goto done;
	skb_dragwindow_status = TEXTIM_DRAG_PRESSED;
	skb_dragwindow_orgpos_x = k->x;
	skb_dragwindow_orgpos_y = k->y;
	skb_dragwindow_mousepos_x = skb_mouse_pos.x;
	skb_dragwindow_mousepos_y = skb_mouse_pos.y;
	goto done;

released:
	if (button != TEXTIM_MOUSE_UP)
		goto hover;
	if (current_mousecursor_key_push != -1)
		skbcore_release_key(k);
	current_mousecursor_key_push = -1;
	current_mousecursor_key_push_x = -1;
	current_mousecursor_key_push_y = -1;
	skb_dragwindow_status = TEXTIM_DRAG_NONE;
	goto done;

hover:
	if (found < 0)
		goto done;
	if (current_mousecursor_key_push >= 0)
		goto done;
	if (skb_mouse_pushed)
		goto done;
	if (skb_dragwindow_status)
		goto done;
	if (TextIM_arg.focusFollowsMouse)
		k->cur = found;
	k->hover = found;
done:
	return used;
}

void skbcore_deleteresource_noreuse(SkbKey *k)
{
	if (k->resource) {
		TextIM_arg.free((void *)k->resource);
		k->resource = 0;
	}
}
