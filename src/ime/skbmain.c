/*
 * Software keyboard manager of the IME front end: owns the six keyboards of the mode bar, the
 * current one and the lock, and routes pad and mouse input to skbcode.c or skbcore.c.
 */

#include "textim_debug.h"
#include <string.h>
#include "skbcore.h"
#include "textim_glob.h"
#include "fepbar.h"
#include "fepmain.h"
#include "skbbar.h"
#include "skbcode.h"
#include "skbhelp.h"
#include "skbmain.h"

/* The keyboards of the mode bar; QWERTY takes the place of ABC. */
enum {
	SKB_ITEM_HIRAGANA,
	SKB_ITEM_KATAKANA,
	SKB_ITEM_ABC,
	SKB_ITEM_NUMBERS,
	SKB_ITEM_SYMBOLS,
	SKB_ITEM_QWERTY,
	SKB_ITEM_COUNT
};
#define SKB_BAR_ENTRIES 5  /* the mode bar entries, SKB_ITEM_HIRAGANA .. SKB_ITEM_SYMBOLS */

/* The key focused first on each keyboard; the others start on key 0. */
#define HOME_KEY_KANA 21     /* hiragana and katakana */
#define HOME_KEY_ABC 13
#define HOME_KEY_NUMBERS 7   /* both numbers keyboards */
#define HOME_KEY_QWERTY 31
#define HOME_KEY_US 30
#define HOME_KEY_FRENCH 16
#define HOME_KEY_LATIN 29    /* UK, SPANISH .. CANADIAN_FRENCH */

int skbmain_show_skb_flag;
int skbmain_show_help_flag;
int skbmain_show_help_pad_status;
int skbmain_show_help_mouse_status;
int skbmain_modelock_flag;
int skbmain_default_sel_keyboard;
int skbmain_default_abcqwerty;
static int g_kbdCombi;  /* skbmain_setkbdcombi: 1 = the bar offers only ABC and numbers */
static int g_qwerty;    /* QWERTY instead of ABC */
static int g_barEntry;  /* selected mode bar entry */
static int g_curItem;   /* shown keyboard, -1 = none */
static SkbKey g_items[SKB_ITEM_COUNT];

/* The TEXTIM_RET_SKBRECT message last sent by skbmain_sync. */
static TextIM_ReturnMessage_t g_rectMsg;

/* Shift-JIS code ranges {first, last} of the code keyboard, terminated by {0, 0}. */
static SkbCodeRange g_skbCodeRanges[47] = {
	{ 0x8140, 0x81ff },
	{ 0x8240, 0x82ff },
	{ 0x8340, 0x83df },
	{ 0x8440, 0x84bf },
	{ 0x8740, 0x879f },
	{ 0x8890, 0x88ff },
	{ 0x8940, 0x89ff },
	{ 0x8a40, 0x8aff },
	{ 0x8b40, 0x8bff },
	{ 0x8c40, 0x8cff },
	{ 0x8d40, 0x8dff },
	{ 0x8e40, 0x8eff },
	{ 0x8f40, 0x8fff },
	{ 0x9040, 0x90ff },
	{ 0x9140, 0x91ff },
	{ 0x9240, 0x92ff },
	{ 0x9340, 0x93ff },
	{ 0x9440, 0x94ff },
	{ 0x9540, 0x95ff },
	{ 0x9640, 0x96ff },
	{ 0x9740, 0x97ff },
	{ 0x9840, 0x987f },
	{ 0x9890, 0x98ff },
	{ 0x9940, 0x99ff },
	{ 0x9a40, 0x9aff },
	{ 0x9b40, 0x9bff },
	{ 0x9c40, 0x9cff },
	{ 0x9d40, 0x9dff },
	{ 0x9e40, 0x9eff },
	{ 0x9f40, 0x9fff },
	{ 0xe040, 0xe0ff },
	{ 0xe140, 0xe1ff },
	{ 0xe240, 0xe2ff },
	{ 0xe340, 0xe3ff },
	{ 0xe440, 0xe4ff },
	{ 0xe540, 0xe5ff },
	{ 0xe640, 0xe6ff },
	{ 0xe740, 0xe7ff },
	{ 0xe840, 0xe8ff },
	{ 0xe940, 0xe9ff },
	{ 0xea40, 0xeaaf },
	{ 0xed40, 0xed7e },
	{ 0xed80, 0xedfc },
	{ 0xee40, 0xee7e },
	{ 0xee80, 0xeeec },
	{ 0xeef0, 0xeefc },
	{ 0, 0 },
};

/* A keyboard file, with its input mode (SkbKey::inputMode) and its group. */
typedef struct {
	const char *file;
	int inputMode;
	int group;  /* unused, but part of the layout */
} SkbKeyFile;

static SkbKeyFile g_skbKeyFiles[SKB_LAYOUT_COUNT] = {
	{ "jp/aiuHira.bin", 0, 0 },
	{ "jp/aiuKana.bin", 1, 1 },
	{ "jp/abc.bin", 2, 2 },
	{ "jp/kigo.bin", 2, 3 },
	{ "jp/num.bin", 2, 7 },
	{ "jp/qwerty.bin", 2, 2 },
	{ "other/usQ.bin", 2, 4 },
	{ "other/ukQ.bin", 2, 4 },
	{ "other/frenchQ.bin", 2, 4 },
	{ "other/spanishQ.bin", 2, 4 },
	{ "other/germanQ.bin", 2, 4 },
	{ "other/italianQ.bin", 2, 4 },
	{ "other/dutchQ.bin", 2, 4 },
	{ "other/portugQ.bin", 2, 4 },
	{ "other/cfrenchQ.bin", 2, 4 },
	{ "other/numF.bin", 2, 7 },
	{ "other/spSign.bin", 2, 6 },
	{ "other/idiomChr.bin", 2, 5 },
};

/* Icon of each mode bar entry, and keyboard of each item. */
static const int g_barIcons[SKB_BAR_ENTRIES] = { 0, 1, 2, 7, 3 };
static const signed char g_itemLayouts[SKB_ITEM_COUNT] = {
	SKB_LAYOUT_HIRAGANA,
	SKB_LAYOUT_KATAKANA,
	SKB_LAYOUT_ABC,
	SKB_LAYOUT_NUMBERS,
	SKB_LAYOUT_SYMBOLS,
	SKB_LAYOUT_QWERTY,
};

static const char g_skbKeyDir[] = "/opt0/bn/data/skb/key/";

/* Loads keyboard `layout` into an item and focuses its home key. */
static int skbmain_load_item(SkbKey *it, int layout)
{
	char buf[432];
	char *path;
	int keep;
	int ok;

	keep = it->resource;
	memset(it, 0, sizeof(SkbKey));
	it->resource = keep;
	path = buf;
	memcpy(path, g_skbKeyDir, sizeof(g_skbKeyDir));
	strcat(path, g_skbKeyFiles[layout].file);
	if (layout == SKB_LAYOUT_SYMBOLS)
		ok = skbcode_loadresource(it, path, SKB_LAYOUT_SYMBOLS, g_skbCodeRanges);
	else
		ok = skbcore_loadresource(it, path, layout);
	if (!ok)
		return 0;
	switch (it->layout) {
	case SKB_LAYOUT_HIRAGANA:
	case SKB_LAYOUT_KATAKANA:
		it->cur = HOME_KEY_KANA;
		break;
	case SKB_LAYOUT_ABC:
		it->cur = HOME_KEY_ABC;
		break;
	case SKB_LAYOUT_SYMBOLS:
	case SKB_LAYOUT_SIGNS:
	case SKB_LAYOUT_IDIOMS:
		it->cur = 0;
		break;
	case SKB_LAYOUT_NUMBERS:
	case SKB_LAYOUT_NUMBERS_INTL:
		it->cur = HOME_KEY_NUMBERS;
		break;
	case SKB_LAYOUT_QWERTY:
		it->cur = HOME_KEY_QWERTY;
		break;
	case SKB_LAYOUT_US:
		it->cur = HOME_KEY_US;
		break;
	case SKB_LAYOUT_FRENCH:
		it->cur = HOME_KEY_FRENCH;
		break;
	case SKB_LAYOUT_UK:
	case SKB_LAYOUT_SPANISH:
	case SKB_LAYOUT_GERMAN:
	case SKB_LAYOUT_ITALIAN:
	case SKB_LAYOUT_DUTCH:
	case SKB_LAYOUT_PORTUGUESE:
	case SKB_LAYOUT_CANADIAN_FRENCH:
		it->cur = HOME_KEY_LATIN;
		break;
	}
	it->inputMode = g_skbKeyFiles[layout].inputMode;
	return 1;
}

/* Focuses the home key of the keyboard; the code and signs keyboards keep their focus. */
static __inline__ void skbmain_reset_focus(SkbKey *p)
{
	int layout = p->layout;
	int v;

	if (layout == SKB_LAYOUT_SYMBOLS)
		return;
	if (layout == SKB_LAYOUT_SIGNS)
		return;
	if ((unsigned)layout >= SKB_LAYOUT_COUNT)
		return;

	switch (layout) {
	case SKB_LAYOUT_HIRAGANA:
	case SKB_LAYOUT_KATAKANA:
		v = HOME_KEY_KANA;
		break;
	case SKB_LAYOUT_ABC:
		v = HOME_KEY_ABC;
		break;
	case SKB_LAYOUT_SYMBOLS:  /* redundant as written */
	case SKB_LAYOUT_SIGNS:  /* redundant as written */
	case SKB_LAYOUT_IDIOMS:
		p->cur = 0;
		return;
	case SKB_LAYOUT_NUMBERS:
	case SKB_LAYOUT_NUMBERS_INTL:
		v = HOME_KEY_NUMBERS;
		break;
	case SKB_LAYOUT_QWERTY:
		v = HOME_KEY_QWERTY;
		break;
	case SKB_LAYOUT_US:
		v = HOME_KEY_US;
		break;
	case SKB_LAYOUT_FRENCH:
		v = HOME_KEY_FRENCH;
		break;
	default:
		v = HOME_KEY_LATIN;
		break;
	}
	p->cur = v;
}

/* Center of the focused key of the item. */
static __inline__ void skbmain_focus_center(SkbKey *p, int *cx, int *cy)
{
	SkbRow *row = p->rows + (unsigned)p->cur;
	int idx = row->rectIndex;
	int x0, y0, x1, y1;

	textimsub_calc_opt(&p->rects[idx], &x0, &y0, &x1, &y1);
	*cx = p->x + x0 + ((x1 - x0) >> 1);
	*cy = p->y + y0 + ((y1 - y0) >> 1);
}

/* Moves the item focus to the key nearest to (cx, cy). */
static __inline__ void skbmain_search_focus(SkbKey *p, int cx, int cy)
{
	if (p->layout == SKB_LAYOUT_SYMBOLS)
		skbcode_searchfocus(p, cx, cy);
	else
		skbcore_searchfocus(p, cx, cy);
}

/* Passes the mouse to the item. */
static __inline__ int skbmain_update_mouse(SkbKey *p, TextIMMouse *m, int used)
{
	if (p->layout == SKB_LAYOUT_SYMBOLS)
		return skbcode_updatemouse(p, m, used);
	return skbcore_updatemouse(p, m, used);
}

static __inline__ void skbmain_reset_item_focus(SkbKey *tab, unsigned i)
{
	SkbKey *p = &tab[i];

	skbmain_reset_focus(p);
}

/* Reports the visibility, position and size of item idx to the host when they change. */
static __inline__ void skbmain_sync(int idx)
{
	SkbKey *item = &g_items[idx];
	int changed = 0;

	if (g_rectMsg.u.value != skbmain_show_skb_flag) {
		g_rectMsg.u.value = skbmain_show_skb_flag;
		changed = 1;
	}
	if (g_rectMsg.rect[0] != item->x) {
		g_rectMsg.rect[0] = item->x;
		changed = 1;
	}
	if (g_rectMsg.rect[1] != item->y) {
		g_rectMsg.rect[1] = item->y;
		changed = 1;
	}
	if (g_rectMsg.rect[2] != item->width) {
		g_rectMsg.rect[2] = item->width;
		changed = 1;
	}
	if (g_rectMsg.rect[3] != item->height) {
		g_rectMsg.rect[3] = item->height;
		changed = 1;
	}
	if (changed)
		textim_SendBackMessage(&g_rectMsg);
}

int skbmain_create(void)
{
	unsigned int i;

	for (i = 0; i < SKB_ITEM_COUNT; i++) {
		if (!skbmain_load_item(&g_items[i], g_itemLayouts[i]))
			return 0;
		g_items[i].alpha[0] = 96;
		g_items[i].alpha[1] = 96;
		g_items[i].alpha[2] = 255;
		g_items[i].alpha[3] = 255;
	}
	skbbar_set_modedata((int *)g_barIcons, SKB_BAR_ENTRIES);
	g_curItem = -1;
	skbmain_modebar_select(SKB_ITEM_HIRAGANA);
	g_qwerty = 0;
	skbmain_default_sel_keyboard = SKB_ITEM_HIRAGANA;
	skbmain_default_abcqwerty = 0;
	skbmain_show_help_flag = 0;
	skbmain_show_skb_flag = 0;
	return 1;
}

void skbmain_open(void)
{
	SkbKey *item = &g_items[g_curItem];

	skbmain_show_skb_flag = 1;
	skbmain_show_help_flag = 0;
	skbcore_select(item);

	if (item->layout == SKB_LAYOUT_SYMBOLS)
		skbcode_updatemouse(item, 0, 0);
	else
		skbcore_updatemouse(item, 0, 0);

	if (g_curItem >= 0) {
		int cx, cy;
		skbmain_focus_center(item, &cx, &cy);
		skbmain_search_focus(item, cx, cy);
	}
}

int skbmain_setkbdcombi(int mode)
{
	unsigned i;

	if (mode >= 0) {
		if (mode == 1) {
			g_kbdCombi = mode;
			skbmain_default_sel_keyboard = SKB_ITEM_ABC;
			skbmain_modebar_select(SKB_ITEM_ABC);
		} else {
			g_kbdCombi = mode;
			skbmain_default_sel_keyboard = SKB_ITEM_HIRAGANA;
			skbmain_modebar_select(SKB_ITEM_HIRAGANA);
		}
		for (i = 0; i < SKB_ITEM_COUNT; i++)
			skbmain_reset_item_focus(g_items, i);
	}
	return g_kbdCombi;
}

void skbmain_modebar_select(int index)
{
	SkbKey *item = &g_items[g_curItem];
	int cx, cy;

	if (g_curItem >= 0)
		skbmain_focus_center(item, &cx, &cy);
	else
		cx = cy = -1;

	fepmain_clearpreedit();

	if (g_kbdCombi == 1) {
		if (index <= SKB_ITEM_HIRAGANA || index == SKB_ITEM_SYMBOLS)
			index = SKB_ITEM_ABC;
	}
	g_barEntry = index;
	g_curItem = index;
	if (g_qwerty != 0 && index == SKB_ITEM_ABC)
		g_curItem = SKB_ITEM_QWERTY;

	skbbar_select_modedata(g_barEntry);

	item = &g_items[g_curItem];
	skbcore_select(item);

	if (cx >= 0)
		skbmain_search_focus(item, cx, cy);

	skbmain_update_mouse(item, 0, 0);
}

void skbmain_exec(void)
{
	SkbKey *item = &g_items[g_curItem];

	skbmain_sync(g_curItem);

	if (!textim_SkbCheckShown())
		return;
	if (skbmain_show_skb_flag) {
		if (skbmain_show_help_flag) {
			skbhelp_exec();
		} else {
			if (item->layout == SKB_LAYOUT_SYMBOLS)
				skbcode_exec(item);
			else
				skbcore_exec(item);
			skbbar_exec(item);
		}
	} else {
		skbbar_exec(item);
	}
}

int skbmain_init(void)
{
	skbmain_modelock_flag = 0;
	skbmain_show_help_flag = 0;
	skbmain_show_skb_flag = 0;
	g_rectMsg.type = TEXTIM_RET_SKBRECT;
	g_rectMsg.u.value = 0;
	inhibitChar = 0;
	enableChar = 0;
	g_kbdCombi = 0;
	skbmain_default_sel_keyboard = 0;
	skbmain_default_abcqwerty = 0;
	skbhelp_init();
	skbcode_init();
	return 1;
}

void skbmain_shutdown(void)
{
	skbcode_shutdown();
	skbhelp_shutdown();
}

void skbmain_setinhibitchars(SkbCodeList *inhibit, SkbCodeList *enable, SkbCodeList *ctrl)
{
	skbcore_setinhibitchars(inhibit, enable, ctrl);
}

void skbmain_close(void)
{
	skbmain_show_skb_flag = 0;
	skbmain_show_help_flag = 0;
	fepmain_clearpreedit();
	fepbar_select_mode(fepbar_get_select_mode());
}

void skbmain_reset_cursorpos(void)
{
	unsigned i;
	for (i = 0; i < SKB_ITEM_COUNT; i++)
		skbmain_reset_focus(&g_items[i]);
}

void skbmain_delete(void)
{}

void skbmain_delete_noreuse(void)
{
	SkbKey *p = g_items;
	SkbKey *end = g_items + SKB_ITEM_COUNT;
	do {
		skbcore_deleteresource_noreuse(p);
		p++;
	} while (p < end);
}

int skbmain_setlock(int lock)
{
	skbmain_modelock_flag = lock;
	return 1;
}

int skbmain_checkshown(void)
{
	return skbmain_show_skb_flag;
}

int skbmain_checkshownhelp(void)
{
	int result = 0;

	if (textim_SkbCheckShown()) {
		if (skbmain_show_skb_flag) {
			result = (skbmain_show_help_flag != 0);
		}
	}
	return result;
}

int skbmain_checkpressr1(void)
{
	SkbKey *p = &g_items[g_curItem];

	if (!p)  /* redundant as written */
		return 0;
	if (!skbmain_show_skb_flag)
		return 0;
	return skbcore_checkpressr1(p);
}

void skbmain_move(int x, int y, int clamp)
{
	SkbKey *p = g_items;
	SkbKey *end = g_items + SKB_ITEM_COUNT;
	do {
		skbcore_move(p, x, y, clamp);
		p++;
	} while (p < end);
}

void skbmain_modebar_next(void)
{
	int next = g_barEntry + 1;
	if (skbmain_modelock_flag == 0) {
		int arg;
		textimsub_sound(TEXTIM_SE_MODE);
		arg = next;
		if ((unsigned)next >= SKB_BAR_ENTRIES)
			arg = 0;
		skbmain_modebar_select(arg);
	}
}

void skbmain_modebar_getmode(int *keyboard, int *qwerty)
{
	*keyboard = g_barEntry;
	*qwerty = g_qwerty;
}

void skbmain_abcqwerty(void)
{
	if (skbmain_modelock_flag)
		return;
	g_qwerty = (g_qwerty == 0);
	if (g_qwerty != 0) {  /* redundant as written */
		textimsub_sound(TEXTIM_SE_MODE);
	} else {
		textimsub_sound(TEXTIM_SE_MODE);
	}
	skbmain_modebar_select(g_barEntry);
}

void skbmain_abcqwerty_2s(int qwerty)
{
	if (qwerty >= 0)
		g_qwerty = qwerty;
}

/* Routes pad input to the shown keyboard, or closes the help panel on cross. With the keyboard
 * hidden, select switches the input mode, circle opens the default keyboard and cross sends Escape. */
void skbmain_input_pad(int cur, int press, int repeat, int release, int rep1, int rep2)
{
	SkbKey *item = &g_items[g_curItem];

	if (!textim_SkbCheckShown())
		return;

	if (skbmain_show_skb_flag) {
		if (skbmain_show_help_flag) {
			if (!(press & TEXTIM_PAD_CROSS))
				return;
			if (skbmain_show_help_pad_status)
				return;
			skbmain_show_help_flag = 0;
			skbmain_show_help_pad_status = 0;
			skbcore_init_special_key(item, 1);
		} else {
			if (item->layout == SKB_LAYOUT_SYMBOLS)
				skbcode_updatepad(item, cur, press, repeat, release, rep1, rep2);
			else
				skbcore_updatepad(item, cur, press, repeat, release);
		}
	} else if (press & TEXTIM_PAD_SELECT) {
		if (fepmain_lockmode)
			return;
		fepmain_clearpreedit();
		fepbar_select_next();
	} else if (press & TEXTIM_PAD_CIRCLE) {
		fepmain_clearpreedit();
		if (skbmain_default_abcqwerty >= 0)
			g_qwerty = skbmain_default_abcqwerty;
		skbmain_modebar_select(skbmain_default_sel_keyboard);
		skbmain_open();
	} else if (press & TEXTIM_PAD_CROSS) {
		textimsub_sound(TEXTIM_SE_CANCEL);
		skbcore_push_esc(item);
	}
}

/* Routes mouse input to the mode bar and the shown keyboard, or closes the help panel on a click.
 * Returns `used`, set when the event was taken. */
int skbmain_input_mouse(TextIMMouse *m, int used)
{
	SkbKey *item = &g_items[g_curItem];
	int ret = used;

	if (textim_SkbCheckShown()) {
		ret = skbbar_updatemouse(m, used);
		if (skbmain_show_skb_flag) {
			if (skbmain_show_help_flag) {
				if (m->button == TEXTIM_MOUSE_DOWN && skbmain_show_help_mouse_status == 0)
					skbmain_show_help_mouse_status = 1;
				if (m->button == TEXTIM_MOUSE_UP && skbmain_show_help_mouse_status == 1) {
					skbmain_show_help_flag = 0;
					skbmain_show_help_mouse_status = 0;
					skbcore_init_special_key(item, 1);
				}
			} else {
				ret = skbmain_update_mouse(item, m, ret);
			}
		}
	}
	return ret;
}

unsigned char skbmain_getinputmode(void)
{
	SkbKey *p = &g_items[g_curItem];

	return p->inputMode | ((p->mode & SKB_MODE_KANA) ? SKB_INPUTMODE_KANA : 0);
}

void skbmain_skbchangealpha(int layer, int alpha)
{
	int alpha8 = alpha & 0xff;
	SkbKey *p = g_items;
	SkbKey *end = g_items + SKB_ITEM_COUNT;
	do {
		skbcore_changealpha(p, layer, alpha8);
		p++;
	} while (p < end);
}
