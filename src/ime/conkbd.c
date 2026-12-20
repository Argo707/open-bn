/*
 * Physical keyboard of the IME front end, read from the Linux console in
 * medium-raw mode, and the pseudo pad that maps keys to PS2 pad buttons
 * (myUsbKeyboard_*).
 */

#include "textim_debug.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/kd.h>
#include <linux/keyboard.h>
#include "textim_glob.h"
#include "conkbd.h"
#include "fepbar.h"
#include "fepmain.h"
#include "skbmain.h"

/* Keycodes of the JP106 keyboard in medium-raw mode. */
#define KEYCODE_ESC 1
#define KEYCODE_CARET 13 /* ^ and ~ */
#define KEYCODE_BACKSPACE 14
#define KEYCODE_TAB 15
#define KEYCODE_AT 26      /* @ and ` */
#define KEYCODE_ZENKAKU 41 /* Hankaku/Zenkaku */
#define KEYCODE_RO 89      /* \ and _ */
#define KEYCODE_HENKAN 92
#define KEYCODE_MUHENKAN 94
#define KEYCODE_KANA 126 /* Katakana/Hiragana, bound by conkbd_mapupdate */

#define SCANCODE_KANA 0x70 /* Katakana/Hiragana */

/* Scancodes read from the tty in one call. */
#define CONKBD_READ_MAX 16

static int g_conOrigKbdMode;            /* keyboard mode before conkbd_init */
static struct termios g_conOrigTermios; /* termios before conkbd_init */
static unsigned char g_conKeyBuf[CONKBD_READ_MAX];
static int g_keymapIndex[MAX_NR_KEYMAPS]; /* unused, but part of the layout */
static int g_keymaps[MAX_NR_KEYMAPS];     /* numbers of the keymaps the kernel has */
static int g_keymapCount;
static int g_keymapAllocCount; /* unused, but part of the layout */
static int g_shiftState;       /* 1 << KG_* of the modifiers held */
static int g_kanaLock;
static int g_kanaLockFix;
static char g_conKbdLed; /* LED_* state */

/* Kana input: the half-width katakana (U+FF61..U+FF9F) of each key of the JIS layout, by the character the
 * keymap gives for the key. 62 entries and a {0, 0} terminator. */
struct conkbd_kanamap {
	int kana;
	int key;
};

/* clang-format off */
static struct conkbd_kanamap g_conKanaMap[63] = {
	{ 0xff87, '1' }, { 0xff8c, '2' }, { 0xff71, '3' }, { 0xff73, '4' },
	{ 0xff74, '5' }, { 0xff75, '6' }, { 0xff94, '7' }, { 0xff95, '8' },
	{ 0xff96, '9' }, { 0xff9c, '0' }, { 0xff8e, '-' }, { 0xff8d, '^' },
	{ 0xff80, 'q' }, { 0xff83, 'w' }, { 0xff72, 'e' }, { 0xff7d, 'r' },
	{ 0xff76, 't' }, { 0xff9d, 'y' }, { 0xff85, 'u' }, { 0xff86, 'i' },
	{ 0xff97, 'o' }, { 0xff7e, 'p' }, { 0xff9e, '@' }, { 0xff9f, '[' },
	{ 0xff81, 'a' }, { 0xff84, 's' }, { 0xff7c, 'd' }, { 0xff8a, 'f' },
	{ 0xff77, 'g' }, { 0xff78, 'h' }, { 0xff8f, 'j' }, { 0xff89, 'k' },
	{ 0xff98, 'l' }, { 0xff9a, ';' }, { 0xff79, ':' }, { 0xff91, ']' },
	{ 0xff82, 'z' }, { 0xff7b, 'x' }, { 0xff7f, 'c' }, { 0xff8b, 'v' },
	{ 0xff7a, 'b' }, { 0xff90, 'n' }, { 0xff93, 'm' }, { 0xff88, ',' },
	{ 0xff99, '.' }, { 0xff92, '/' }, { 0xff9b, '\\' }, { 0xff67, '#' },
	{ 0xff69, '$' }, { 0xff6a, '%' }, { 0xff6b, '&' }, { 0xff6c, '\'' },
	{ 0xff6d, '(' }, { 0xff6e, ')' }, { 0xff66, '~' }, { 0xff68, 'E' },
	{ 0xff62, '{' }, { 0xff63, '}' }, { 0xff6f, 'Z' }, { 0xff64, '<' },
	{ 0xff61, '>' }, { 0xff65, '?' }, { 0, 0 },
};
/* clang-format on */

static int g_conFirstInit = 1;
static int g_conTtyFd = -1;
static int g_conOpenFlag = 0; /* tty fd is ours to close */

/* Keysym handlers, indexed by keysym type (KT_*): the value of the keysym, nonzero on release, and the
 * keycode. They return the code of the key, 0 for none. */
static int conkbd_key_latin(int value, int up, int keycode);
static int conkbd_key_fn(int value, int up, int keycode);
static int conkbd_key_spec(int value, int up, int keycode);
static int conkbd_key_pad(int value, int up, int keycode);
static int conkbd_key_dead(int value, int up, int keycode);
static int conkbd_key_cons(int value, int up, int keycode);
static int conkbd_key_cur(int value, int up, int keycode);
static int conkbd_key_shift(int value, int up, int keycode);
static int conkbd_key_meta(int value, int up, int keycode);
static int conkbd_key_ascii(int value, int up, int keycode);
static int conkbd_key_lock(int value, int up, int keycode);
static int conkbd_key_letter(int value, int up, int keycode);

typedef int (*conkbd_keyfn)(int value, int up, int keycode);

static conkbd_keyfn g_conKeyHandlers[KT_LETTER + 1] = {
	conkbd_key_latin,
	conkbd_key_fn,
	conkbd_key_spec,
	conkbd_key_pad,
	conkbd_key_dead,
	conkbd_key_cons,
	conkbd_key_cur,
	conkbd_key_shift,
	conkbd_key_meta,
	conkbd_key_ascii,
	conkbd_key_lock,
	conkbd_key_letter,
};

unsigned short myUsbKeyboard_LastPseudoPadData = 0;

/* PS2 pad button masks, in the order of the g_padKeys lists. */
static unsigned short g_padBit[TEXTIM_PAD_BUTTONS] = {
	TEXTIM_PAD_L1,
	TEXTIM_PAD_L2,
	TEXTIM_PAD_L3,
	TEXTIM_PAD_UP,
	TEXTIM_PAD_DOWN,
	TEXTIM_PAD_RIGHT,
	TEXTIM_PAD_LEFT,
	TEXTIM_PAD_SELECT,
	TEXTIM_PAD_START,
	TEXTIM_PAD_R1,
	TEXTIM_PAD_R2,
	TEXTIM_PAD_R3,
	TEXTIM_PAD_TRIANGLE,
	TEXTIM_PAD_CROSS,
	TEXTIM_PAD_CIRCLE,
	TEXTIM_PAD_SQUARE,
};

/* One 0-terminated list of FEP_KEY_* codes per pad button. */
/* clang-format off */
static unsigned short g_padKeys[34] = {
	FEP_KEY_F(1), 0,
	FEP_KEY_F(2), 0,
	FEP_KEY_F(3), 0,
	FEP_KEY_UP, 0,
	FEP_KEY_DOWN, 0,
	FEP_KEY_RIGHT, 0,
	FEP_KEY_LEFT, 0,
	FEP_KEY_F(5), 0,
	FEP_KEY_F(8), 0,
	FEP_KEY_F(12), 0,
	FEP_KEY_F(11), 0,
	FEP_KEY_F(10), 0,
	'+', FEP_KEY_SHIFT | '+', 0,
	FEP_KEY_ESCAPE, 0,
	FEP_KEY_ENTER, '\r', 0,
	'-', 0,
};
/* clang-format on */

/* Key lists in use, set by myUsbKeyboard_Init. */
static unsigned short *myUsbKeyboard_bindings = g_padKeys;

static __inline__ int is_a_console(int fd)
{
	char arg;

	arg = 0;
	return ioctl(fd, KDGKBTYPE, &arg) == 0 && (arg == KB_101 || arg == KB_84);
}

static __inline__ int open_a_console(const char *fnam)
{
	int fd;

	fd = open(fnam, O_NONBLOCK);
	if (fd < 0 && errno == EACCES)
		fd = open(fnam, O_NONBLOCK | O_WRONLY);
	if (fd < 0)
		return -1;
	if (!is_a_console(fd)) {
		close(fd);
		return -1;
	}
	return fd;
}

/* Opens the console tty, as getfd() of kbd/console-tools: tries /dev/tty,
 * /dev/tty0 and /dev/console, keeping the first one KDGKBTYPE accepts as a
 * keyboard, and falls back to fds 0..2, in which case *opened = 0 (the fd
 * must not be closed by conkbd_shutdown). */
static int conkbd_opentty(int *opened)
{
	int fd;

	*opened = 1;
	fd = open_a_console("/dev/tty");
	if (fd >= 0)
		return fd;
	fd = open_a_console("/dev/tty0");
	if (fd >= 0)
		return fd;
	fd = open_a_console("/dev/console");
	if (fd >= 0)
		return fd;
	*opened = 0;
	for (fd = 0; fd < 3; fd++)
		if (is_a_console(fd))
			return fd;
	return -1;
}

/* Characters. Without Ctrl and with the kana lock on, a printable key gives its katakana from g_conKanaMap as
 * a JIS X 0201 byte, or nothing; otherwise the character passes through, except for the keys that the keymap
 * gives as a control character or a space, told apart by keycode. */
static int conkbd_key_latin(int value, int up, int keycode)
{
	if (!up) {
		if ((g_shiftState & (1 << KG_CTRL)) || g_kanaLock == 0 || value <= ' ' || value == CONKBD_KEY_DELETE) {
			if (value == 0 && keycode == KEYCODE_AT)
				return CONKBD_KEY_CTRL_AT;
			if (value == 27 && keycode == KEYCODE_ZENKAKU)
				return CONKBD_KEY_ZENKAKU;
			if (value == ' ') {
				if (keycode == KEYCODE_MUHENKAN)
					return CONKBD_KEY_MUHENKAN;
				if (keycode == KEYCODE_HENKAN)
					return CONKBD_KEY_HENKAN;
			}
			if (value == '\b' && keycode == KEYCODE_BACKSPACE)
				return CONKBD_KEY_BACKSPACE;
			if (value == '\t' && keycode == KEYCODE_TAB)
				return CONKBD_KEY_TAB;
			if (value == 27 && keycode == KEYCODE_ESC)
				return CONKBD_KEY_ESCAPE;
			return value;
		}

		{
			int i;
			int k;

			for (i = 0; g_conKanaMap[i].key != 0; i++) {
				if (g_conKanaMap[i].key == value) {
					k = g_conKanaMap[i].kana;
					/* The ~ of the ^ key has no kana */
					if (k == 0xff66)
						k = (keycode != KEYCODE_CARET) ? k : 0;
					/* RO only on the Ro key; the other \ (Yen) gives the prolonged sound mark */
					if (k == 0xff9b)
						k = (keycode == KEYCODE_RO) ? k : 0xff70;
					return k ? k - 0xfec0 : 0;
				}
			}
			return 0;
		}
	}
	return 0;
}

/* Function and editing keys. F13..F24 and F25..F36 count as F1..F12. */
static int conkbd_key_fn(int value, int up, int keycode)
{
	if (up)
		return 0;
	switch (value) {
	case KVAL(K_PAUSE):
		return 0;
	case KVAL(K_F1):
	case KVAL(K_F13):
	case KVAL(K_F25):
		return CONKBD_KEY_F(1);
	case KVAL(K_F2):
	case KVAL(K_F14):
	case KVAL(K_F26):
		return (keycode != KEYCODE_ZENKAKU) ? CONKBD_KEY_F(2) : CONKBD_KEY_ZENKAKU;
	case KVAL(K_F3):
	case KVAL(K_F15):
	case KVAL(K_F27):
		return CONKBD_KEY_F(3);
	case KVAL(K_F4):
	case KVAL(K_F16):
	case KVAL(K_F28):
		return CONKBD_KEY_F(4);
	case KVAL(K_F5):
	case KVAL(K_F17):
	case KVAL(K_F29):
		return CONKBD_KEY_F(5);
	case KVAL(K_F6):
	case KVAL(K_F18):
	case KVAL(K_F30):
		return CONKBD_KEY_F(6);
	case KVAL(K_F7):
	case KVAL(K_F19):
	case KVAL(K_F31):
		return CONKBD_KEY_F(7);
	case KVAL(K_F8):
	case KVAL(K_F20):
	case KVAL(K_F32):
		return CONKBD_KEY_F(8);
	case KVAL(K_F9):
	case KVAL(K_F21):
	case KVAL(K_F33):
		return (keycode != KEYCODE_MUHENKAN) ? CONKBD_KEY_F(9) : CONKBD_KEY_MUHENKAN;
	case KVAL(K_F10):
	case KVAL(K_F22):
	case KVAL(K_F34):
		return (keycode != KEYCODE_HENKAN) ? CONKBD_KEY_F(10) : CONKBD_KEY_HENKAN;
	case KVAL(K_F11):
	case KVAL(K_F23):
	case KVAL(K_F35):
		return CONKBD_KEY_F(11);
	case KVAL(K_F12):
	case KVAL(K_F24):
	case KVAL(K_F36):
		return CONKBD_KEY_F(12);
	case KVAL(K_FIND):
		return CONKBD_KEY_HOME;
	case KVAL(K_INSERT):
		return CONKBD_KEY_INSERT;
	case KVAL(K_REMOVE):
		return '\b';
	case KVAL(K_SELECT):
		return CONKBD_KEY_END;
	case KVAL(K_PGUP):
		return CONKBD_KEY_PAGE_UP;
	case KVAL(K_PGDN):
		return CONKBD_KEY_PAGE_DOWN;
	}
	return 0;
}

/* Numeric keypad: the operators, then the editing keys or the digits as Num Lock (inverted by Shift) says. */
static int conkbd_key_pad(int value, int up, int keycode)
{
	int editing;

	if (up)
		return 0;

	switch (value) {
	case KVAL(K_PPLUS):
		return '+';
	case KVAL(K_PMINUS):
		return '-';
	case KVAL(K_PSTAR):
		return '*';
	case KVAL(K_PSLASH):
		return CONKBD_KEY_KP_DIVIDE;
	case KVAL(K_PENTER):
		return CONKBD_KEY_ENTER;
	}

	if (ioctl(g_conTtyFd, KDGKBLED, &g_conKbdLed) != 0)
		g_conKbdLed = 0;

	editing = (g_conKbdLed & LED_NUM) == 0;
	if (g_shiftState & (1 << KG_SHIFT)) {
		editing ^= 1;
		if (editing)
			goto cursors;
		goto digits;
	}
	if (!editing)
		goto digits;

cursors:
	{
		switch (value) {
		case KVAL(K_P0):
			return CONKBD_KEY_INSERT;
		case KVAL(K_P1):
			return CONKBD_KEY_END;
		case KVAL(K_P2):
			return CONKBD_KEY_DOWN;
		case KVAL(K_P3):
			return CONKBD_KEY_PAGE_DOWN;
		case KVAL(K_P4):
			return CONKBD_KEY_LEFT;
		case KVAL(K_P6):
			return CONKBD_KEY_RIGHT;
		case KVAL(K_P7):
			return CONKBD_KEY_HOME;
		case KVAL(K_P8):
			return CONKBD_KEY_UP;
		case KVAL(K_P9):
			return CONKBD_KEY_PAGE_UP;
		case KVAL(K_PDOT):
			return CONKBD_KEY_DELETE;
		}
		return 0;
	}
digits:
	{
		switch (value) {
		case KVAL(K_P0):
			return '0';
		case KVAL(K_P1):
			return '1';
		case KVAL(K_P2):
			return '2';
		case KVAL(K_P3):
			return '3';
		case KVAL(K_P4):
			return '4';
		case KVAL(K_P5):
			return '5';
		case KVAL(K_P6):
			return '6';
		case KVAL(K_P7):
			return '7';
		case KVAL(K_P8):
			return '8';
		case KVAL(K_P9):
			return '9';
		case KVAL(K_PDOT):
			return CONKBD_KEY_KP_PERIOD;
		}
	}
	return 0;
}

static __inline__ int conkbd_getent(unsigned char table, int index)
{
	struct kbentry ke;

	ke.kb_index = index;
	ke.kb_table = table;
	if (ioctl(g_conTtyFd, KDGKBENT, &ke) != 0)
		return -1;
	return ke.kb_value;
}

/* Translates one byte of the tty (keycode, bit 7 = release) through the keymap chosen by g_shiftState; the
 * keysym type picks the handler in g_conKeyHandlers. The Kana key toggles the kana lock. *pressed gets the
 * keycode pressed (0 on release), *mod the shift state. */
static int conkbd_translate(int code, unsigned short *pressed, short *mod)
{
	unsigned short v;
	unsigned short ret;
	int keycode;
	unsigned int type;
	int val;

	v = conkbd_getent(g_keymaps[g_shiftState], code & 0x7f);
	if (!(code >> 7))
		*pressed = code & 0x7f;
	else
		*pressed = 0;
	keycode = code & 0x7f;
	if (keycode == KEYCODE_KANA) {
		*mod = 0;
		if (*pressed != 0 && !g_kanaLockFix)
			g_kanaLock = !g_kanaLock;
		return 0;
	}
	type = KTYP(v);
	val = KVAL(v);
	if (type == KT_LETTER) {
		/* Caps Lock shifts the letters, unless kana input is on */
		type = KT_LATIN;
		if (ioctl(g_conTtyFd, KDGKBLED, &g_conKbdLed) != 0)
			g_conKbdLed = 0;
		if ((g_conKbdLed & LED_CAP) && !g_kanaLock)
			val = KVAL(conkbd_getent(g_keymaps[g_shiftState ^ (1 << KG_SHIFT)], keycode));
	}
	if (type < KT_LETTER)
		ret = g_conKeyHandlers[type](val, code >> 7, keycode);
	else
		ret = 0;
	*mod = g_shiftState;
	return ret;
}

static __inline__ int conkbd_readent(struct kbentry *ke, int table, int index)
{
	ke->kb_index = index;
	ke->kb_table = table;
	return ioctl(g_conTtyFd, KDGKBENT, ke);
}

/* Binds the Kana key to KEYCODE_KANA and lists the keymaps the kernel has, probing entry 0 of each as
 * dumpkeys does. An ioctl error other than EINVAL is fatal. */
void conkbd_mapupdate(void)
{
	struct kbkeycode kc;
	struct kbentry ke;
	int i;

	kc.scancode = SCANCODE_KANA;
	kc.keycode = KEYCODE_KANA;
	ioctl(g_conTtyFd, KDSETKEYCODE, &kc);

	g_keymapAllocCount = 0;
	g_keymapCount = 0;

	for (i = 0; i < MAX_NR_KEYMAPS; i++) {
		if (conkbd_readent(&ke, i, 0) != 0) {
			if (errno != EINVAL)
				exit(1);
		} else if (ke.kb_value != K_NOSUCHMAP) {
			g_keymapIndex[i] = g_keymapCount;
			g_keymaps[g_keymapCount] = i;
			g_keymapCount++;
			if (ke.kb_value == K_ALLOCATED)
				g_keymapAllocCount++;
			continue;
		}
		g_keymapIndex[i] = -1;
	}
}

int conkbd_init(void)
{
	struct termios t;
	int opened;
	int err;

	if (g_conTtyFd >= 0)
		return 1;

	g_conTtyFd = conkbd_opentty(&opened);
	if (g_conTtyFd < 0)
		return 0;

	tcdrain(g_conTtyFd);
	tcflush(g_conTtyFd, TCIOFLUSH);
	g_conOpenFlag = opened;
	conkbd_mapupdate();

	err = -1;
	if (ioctl(g_conTtyFd, KDGKBMODE, &g_conOrigKbdMode) != 0)
		return 0;
	if (ioctl(g_conTtyFd, KDSKBMODE, K_MEDIUMRAW) != 0)
		return 0;
	if (tcgetattr(g_conTtyFd, &g_conOrigTermios) == err)
		return 0;

	t = g_conOrigTermios;
	t.c_iflag = 0;
	t.c_cc[VMIN] = CONKBD_READ_MAX;
	t.c_cc[VTIME] = 0;
	t.c_lflag &= ~(ISIG | ICANON | ECHO);
	if (tcsetattr(g_conTtyFd, TCSANOW, &t) == -1)
		return 0;

	g_shiftState = 0;
	g_kanaLockFix = 0;
	g_kanaLock = 0;
	if (ioctl(g_conTtyFd, KDGKBLED, &g_conKbdLed) != 0)
		g_conKbdLed = 0;
	g_conKbdLed &= ~LED_SCR;
	if (g_conFirstInit != 0) {
		g_conFirstInit = 0;
		g_conKbdLed |= LED_NUM;
	}
	ioctl(g_conTtyFd, KDSKBLED, g_conKbdLed);
	tcdrain(g_conTtyFd);
	tcflush(g_conTtyFd, TCIOFLUSH);
	return 1;
}

/* Reads the keycodes waiting on the tty and translates them into three parallel outputs (code, keycode pressed,
 * shift state); a release without a code is dropped. Returns how many keys were produced. */
static __inline__ int conkbd_readkeys(unsigned short *out, unsigned short *pressed, unsigned short *mod)
{
	int n;
	int i;
	int cnt;

	cnt = 0;
	n = read(g_conTtyFd, g_conKeyBuf, CONKBD_READ_MAX);
	for (i = 0; i < n; i++) {
		out[cnt] = conkbd_translate(g_conKeyBuf[i], &pressed[cnt], &mod[cnt]);
		if (out[cnt] == 0 && pressed[cnt] == 0)
			continue;
		cnt++;
	}
	return cnt;
}

/* Polls the keyboard: while the IME is shown and the USB keyboard is
 * enabled, a key closes the software keyboard if it is open, otherwise it
 * goes to the front-end processor. */
int conkbd_exec(void)
{
	unsigned short out[CONKBD_READ_MAX];
	unsigned short pressed[CONKBD_READ_MAX];
	unsigned short mod[CONKBD_READ_MAX];
	int cnt;
	int i;

	if (textim_SetUsbkbdStatus(-1) == 0)
		tcflush(g_conTtyFd, TCIOFLUSH);
	tcdrain(g_conTtyFd);

	cnt = conkbd_readkeys(out, pressed, mod);
	for (i = 0; i < cnt; i++) {
		if (textim_SkbCheckShown() != 0 && textim_SetUsbkbdStatus(-1) != 0) {
			if (skbmain_checkshown() != 0) {
				skbmain_close();
				fepbar_select_mode(fepbar_get_external_select_mode());
			} else {
				fepmain_sendkey_from_kbd(out[i], mod[i]);
			}
		}
	}

	return 1;
}

static int myUsbKeyboard__SetPad(int key);

static int myUsbKeyboard__SendKey(int code, int mods);

/* Same read and translate loop as conkbd_exec, but every key goes to
 * myUsbKeyboard__SendKey. */
static int myUsbKeyboard__ReadPad(void)
{
	unsigned short out[CONKBD_READ_MAX];
	unsigned short pressed[CONKBD_READ_MAX];
	unsigned short mod[CONKBD_READ_MAX];
	int cnt;
	int i;

	cnt = conkbd_readkeys(out, pressed, mod);
	for (i = 0; i < cnt; i++)
		myUsbKeyboard__SendKey(out[i], mod[i]);

	return 1;
}

/* Same filter, modifier mask and special key remapping as
 * fepmain_sendkey_from_kbd, but the code goes to the pseudo pad. */
static int myUsbKeyboard__SendKey(int code, int mods)
{
	unsigned int i;
	int mask;
	int ok;

	if (code == 0)
		return 1;

	mask = (mods & (1 << KG_SHIFT)) ? FEP_KEY_SHIFT : 0;
	if (mods & (1 << KG_CTRL))
		mask |= FEP_KEY_CTRL;
	if (mods & (1 << KG_ALT))
		mask |= FEP_KEY_ALT;

	if (enableChar != 0) {
		ok = 0;
		if ((unsigned int)code < ' ' || code == CONKBD_KEY_DELETE || (unsigned int)code > CONKBD_KEY_F(1)) {
			ok = 1;
		} else {
			for (i = 0; i < enableChar->count; i++) {
				if (enableChar->seq[i][0] == code) {
					if (enableChar->seq[i][1] == 0)
						ok = 1;
				}
			}
		}
		if (!ok)
			return 1;
	}

	switch (code) {
	case CONKBD_KEY_ENTER:
		code = FEP_KEY_ENTER;
		break;
	case CONKBD_KEY_BACKSPACE:
		code = FEP_KEY_BACKSPACE;
		break;
	case CONKBD_KEY_TAB:
		code = FEP_KEY_TAB;
		break;
	case CONKBD_KEY_ESCAPE:
		code = FEP_KEY_ESCAPE;
		break;
	case CONKBD_KEY_DELETE:
		code = FEP_KEY_DELETE;
		break;
	case CONKBD_KEY_F(1):
		code = FEP_KEY_F(1);
		break;
	case CONKBD_KEY_F(2):
		code = FEP_KEY_F(2);
		break;
	case CONKBD_KEY_F(3):
		code = FEP_KEY_F(3);
		break;
	case CONKBD_KEY_F(4):
		code = FEP_KEY_F(4);
		break;
	case CONKBD_KEY_F(5):
		code = FEP_KEY_F(5);
		break;
	case CONKBD_KEY_F(6):
		code = FEP_KEY_F(6);
		break;
	case CONKBD_KEY_F(7):
		code = FEP_KEY_F(7);
		break;
	case CONKBD_KEY_F(8):
		code = FEP_KEY_F(8);
		break;
	case CONKBD_KEY_F(9):
		code = FEP_KEY_F(9);
		break;
	case CONKBD_KEY_F(10):
		code = FEP_KEY_F(10);
		break;
	case CONKBD_KEY_F(11):
		code = FEP_KEY_F(11);
		break;
	case CONKBD_KEY_F(12):
		code = FEP_KEY_F(12);
		break;
	case CONKBD_KEY_HOME:
		code = FEP_KEY_HOME;
		break;
	case CONKBD_KEY_END:
		code = 335; /* fepmain_sendkey_from_kbd sends FEP_KEY_END */
		break;
	case CONKBD_KEY_INSERT:
		code = FEP_KEY_INSERT;
		break;
	case CONKBD_KEY_HENKAN:
		code = FEP_KEY_HENKAN;
		break;
	case CONKBD_KEY_MUHENKAN:
		code = FEP_KEY_MUHENKAN;
		break;
	case CONKBD_KEY_PAGE_UP:
		code = FEP_KEY_PAGE_UP;
		break;
	case CONKBD_KEY_PAGE_DOWN:
		code = FEP_KEY_PAGE_DOWN;
		break;
	case CONKBD_KEY_LEFT:
		code = FEP_KEY_LEFT;
		break;
	case CONKBD_KEY_RIGHT:
		code = FEP_KEY_RIGHT;
		break;
	case CONKBD_KEY_UP:
		code = FEP_KEY_UP;
		break;
	case CONKBD_KEY_DOWN:
		code = FEP_KEY_DOWN;
		break;
	default:
		if (code >= CONKBD_KEY_KP_DIVIDE)
			return 1;
		break;
	case 28: /* the FS control character */
		return 1;
	case ' ':
		break;
	}

	return myUsbKeyboard__SetPad(code | mask);
}

int conkbd_setkbdrate(int rate, int delay)
{
	struct kbd_repeat rep;
	int period, del;

	if (!(0 < rate))
		rate = 30;
	period = rate;
	if (!(0 < delay))
		delay = 250;
	del = delay;

	rep.rate = -1;
	rep.delay = -1;
	if (ioctl(g_conTtyFd, KDKBDREP, &rep) != 0)
		return 0;
	rep.rate = period;
	rep.delay = del;
	return ioctl(g_conTtyFd, KDKBDREP, &rep) == 0;
}

int conkbd_setkanalock(int lock)
{
	if (lock >= 0)
		g_kanaLock = (lock != 0);
	return g_kanaLock;
}

int conkbd_setkanalock_fix(int fix)
{
	if (fix >= 0)
		g_kanaLockFix = (fix != 0);
	return g_kanaLockFix;
}

void conkbd_shutdown(void)
{
	if (g_conTtyFd < 0)
		return;
	tcdrain(g_conTtyFd);
	ioctl(g_conTtyFd, KDSKBMODE, g_conOrigKbdMode);
	tcsetattr(g_conTtyFd, TCSADRAIN, &g_conOrigTermios);
	if (g_conOpenFlag) {
		close(g_conTtyFd);
	}
	g_conTtyFd = -1;
	g_conOpenFlag = 0;
}

/* Same as conkbd_readkeys, reading at most max keycodes. */
int conkbd_getkey(unsigned short *out, unsigned short *pressed, short *mod, unsigned int max)
{
	int n;
	int i;
	int cnt;

	if (max > CONKBD_READ_MAX)
		max = CONKBD_READ_MAX;
	n = read(g_conTtyFd, g_conKeyBuf, max);
	cnt = 0;
	for (i = 0; i < n; i++) {
		out[cnt] = conkbd_translate(g_conKeyBuf[i], &pressed[cnt], &mod[cnt]);
		if (out[cnt] == 0 && pressed[cnt] == 0)
			continue;
		cnt++;
	}
	return cnt;
}

/* Special keys: Enter, Hankaku/Zenkaku, and Caps Lock and Num Lock, which toggle their LED. */
static int conkbd_key_spec(int value, int up, int keycode)
{
	if (up)
		return 0;
	switch (value) {
	case KVAL(K_ENTER):
		return CONKBD_KEY_ENTER;
	case KVAL(K_HOLE):
		if (keycode == KEYCODE_ZENKAKU)
			return CONKBD_KEY_ZENKAKU;
		break;
	case KVAL(K_CAPS):
		if (ioctl(g_conTtyFd, KDGKBLED, &g_conKbdLed) != 0)
			g_conKbdLed = 0;
		g_conKbdLed ^= LED_CAP;
		ioctl(g_conTtyFd, KDSKBLED, g_conKbdLed);
		break;
	case KVAL(K_NUM):
		if (ioctl(g_conTtyFd, KDGKBLED, &g_conKbdLed) != 0)
			g_conKbdLed = 0;
		g_conKbdLed ^= LED_NUM;
		ioctl(g_conTtyFd, KDSKBLED, g_conKbdLed);
		break;
	case KVAL(K_BOOT): /* redundant as written */
		return 0;
	}
	return 0;
}

/* Handlers that ignore the key. */
static int conkbd_key_dead(int value, int up, int keycode)
{
	return 0;
}

static int conkbd_key_cons(int value, int up, int keycode)
{
	return 0;
}

static int conkbd_key_cur(int value, int up, int keycode)
{
	if (up)
		return 0;
	switch (value) {
	case KVAL(K_DOWN):
		return CONKBD_KEY_DOWN;
	case KVAL(K_LEFT):
		return CONKBD_KEY_LEFT;
	case KVAL(K_RIGHT):
		return CONKBD_KEY_RIGHT;
	case KVAL(K_UP):
		return CONKBD_KEY_UP;
	}
	return 0;
}

/* Modifiers: value is the KG_* bit of g_shiftState. */
static int conkbd_key_shift(int value, int up, int keycode)
{
	if (up)
		g_shiftState &= ~(1 << value);
	else
		g_shiftState |= (1 << value);
	return 0;
}

/* Meta keys: only Alt + Hankaku/Zenkaku gives a code. */
static int conkbd_key_meta(int value, int up, int keycode)
{
	if (up)
		return 0;
	if (value == '`' && keycode == KEYCODE_ZENKAKU)
		return CONKBD_KEY_ZENKAKU;
	return 0;
}

/* Handlers that ignore the key. */
static int conkbd_key_ascii(int value, int up, int keycode)
{
	return 0;
}

static int conkbd_key_lock(int value, int up, int keycode)
{
	return 0;
}

static int conkbd_key_letter(int value, int up, int keycode)
{
	return 0;
}

/* Rebuilds the pseudo pad state from the keyboard, under textim_recv_mutex. */
void myUsbKeyboard_Run(void)
{
	pthread_mutex_lock(&textim_recv_mutex);
	myUsbKeyboard_LastPseudoPadData = 0;
	myUsbKeyboard__ReadPad();
	pthread_mutex_unlock(&textim_recv_mutex);
}

void myUsbKeyboard_Clear(void)
{
	myUsbKeyboard_LastPseudoPadData = 0;
}

/* Selects the keyboard bindings of the pad, a table laid out as g_padKeys (the modules pass the gBindKeytable*
 * tables of jobinit2.cpp). */
void myUsbKeyboard_Init(void *bindings)
{
	myUsbKeyboard_bindings = (unsigned short *)bindings;
}

void myUsbKeyboard_Terminate(void)
{}

/* Sets the pad bits of the buttons whose list in myUsbKeyboard_bindings contains key. */
static int myUsbKeyboard__SetPad(int key)
{
	unsigned int i;
	unsigned int n;
	int j;
	unsigned short *p;
	unsigned short *b;
	unsigned short c;
	int m;

	if (!key)
		return 1;

	for (i = 0, j = 0, p = myUsbKeyboard_bindings; i < TEXTIM_PAD_BUTTONS; i = n) {
		n = i + 1;
		b = g_padBit + i;
		m = myUsbKeyboard_LastPseudoPadData;
		while (p[j] != 0) {
			c = p[j];
			j++;
			if (c == key) {
				m |= *b;
				break; /* NOTE: bug: unless key ends its list, the next buttons read shifted lists */
			}
		}
		myUsbKeyboard_LastPseudoPadData = m;
		j++;
	}
	return 1;
}
