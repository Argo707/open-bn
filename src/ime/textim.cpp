/*
 * TextIM namespace: the C++ front end of the IME (open/close for a client
 * object, pad input, drawing, keyboard settings) and the callbacks it
 * registers with the C IME module.
 */

#include "textim.h"

#include <string>
#include <vector>
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

#include "gfx/texture.h"
#include "lib/mymalloc.h"
#include "fw/fw_pk.h"
#include "textim_arg.h"
#include "conkbd.h"
#include "fepbar.h"
#include "fepmain.h"
#include "skbcore.h"
#include "gfx/font.h"
#include "gfx/pltm.h"
#include "lib/ccc.h"
#include "app/systemoptions.h"
#include "xml/xml_filedescriptor.h"
#include "app/syscnf.h"
#include "audio/scesd.h"
#include "audio/sound.h"
#include "gfx/vec_types.h"
#include "scene/object.h"
#include "ui/textfield.h"
#include "ui/simpletextedit.h"
#include "script/scenewindow.h"
#include "scene/disp2d.h"
#include "script/script.h"
#include "app/systemparam.h"
#include "app/gettext.h"

/* The characters whose Unicode mappings differ between Shift-JIS and CP932 (WAVE DASH, MINUS SIGN, CENT SIGN,
 * POUND SIGN), replaced in the text from the IME by the CP932 form. Terminated by {0xffff, 0xffff}. */
struct DirtyChar {
	unsigned short from;
	unsigned short to;
};
extern "C" {
DirtyChar dirtyChars[5] = {
	{ 0x301c, 0xff5e },
	{ 0x2212, 0xff0d },
	{ 0x00a2, 0xffe0 },
	{ 0x00a3, 0xffe1 },
	{ 0xffff, 0xffff },
};
}

/* Bits of SystemParam::padhelp_onoff: the pad buttons whose help is shown. */
#define PADHELP_CIRCLE 0x1
#define PADHELP_CROSS 0x2
#define PADHELP_TRIANGLE 0x4
#define PADHELP_SQUARE 0x8

/* User data of a client object: its destroy callback is set. */
#define USERDATA_TDCS 0x53434454 /* "TDCS" */

#define HOOK_DESTROY 1 /* callback type of Hook::SetCallback */

#define MAX_CHARS 256 /* the characters of Open */

/* Repeat of the USB keyboard for the three choices of the system settings, in ms. */
#define KBD_DELAY_SHORT 300
#define KBD_DELAY_NORMAL 500
#define KBD_DELAY_LONG 800
#define KBD_PERIOD_FAST 30
#define KBD_PERIOD_NORMAL 55
#define KBD_PERIOD_SLOW 90

#define SE_VOLUME 28 /* of the sound effects; Enter plays at half */

static int g_atokModeOn = 0;        /* unused, but part of the layout */
static int g_openFlags = 0;         /* flags of the last Open */
static int g_closedPadCalls = 0;    /* calls of Pad after Close for which IsOpened still holds */
/* Conversion buffers of PadDispatch, one per client type. Each buffer is
 * held in two globals, a char * and a short *, set to the same pointer. */
static unsigned char *g_cnvBufA = 0;
static short *g_cnvChrA = 0;
static unsigned char *g_cnvBufB = 0;
static short *g_cnvChrB = 0;

static int s_initialized;
static int s_stopped;          /* 1 after Stop(), 0 after Restart() */
static int s_opened;           /* between Open() and Close() */
static int s_skbShown;         /* the software keyboard is shown; kept across opens, saved to the system ini */
static int s_skbQwerty;        /* the ABC keyboard is QWERTY; the same */

static vector<TextIM_ReturnMessage_t> g_padQueue;

static Object *g_clientObj;
static void (*g_notify)(bool, const string &);
static bool g_accepted; /* passed to g_notify: the text was entered, not canceled */

/* Current software keyboard rectangle (x, y, w, h). */
struct SkbRect {
	int x, y, w, h;
} __attribute__((aligned(16)));
static SkbRect g_skbRect;
static unsigned short g_chars[MAX_CHARS + 1]; /* the characters of Open, 0-terminated */
static int g_charsAllowOnly;                  /* g_chars are the only ones allowed, not forbidden */
static int g_lengthUnit;                      /* TEXTIM_LENGTH_* */
static int g_maxLength;
static pthread_mutex_t g_padMutex;

static int KbdDelayFromSetting(int mode);
static int KbdRateFromSetting(int mode);

static void SetPadHelpStrings();

static void UpdatePadHelp();

/* Allocator of the GS packet buffers; align is not used. */
static int ResTexAlloc(int align, int size)
{
	(void)align;
	return (int)_stdMalloc(size);
}

static void *ResMalloc(unsigned int n)
{
	return _stdMalloc(n);
}

static void ResTexFree(int p)
{
	_stdFree((void *)p);
}

static int ResTexAddDma(int buf, int n)
{
	return fwPkAddDmaChain_withRef((void *)buf, n);
}

/* The setImage callback: makes a texture of an image. */
static int ResTexCreate(int w, int h, int fmt, int d, void *pixels, void *clut)
{
	return Texture::Create(w, h, fmt, d, 1, pixels, clut, false, false);
}

/* Length of a UCS-2 string (0-terminated). */
static unsigned int ResUcs2Len(const short *s)
{
	unsigned int n = 0;

	for (;;) {
		if (*s == 0)
			return n;
		s++;
		n++;
	}
}

/* The sendBack callback: queues a message for TextIM::Pad. The text of a TEXTIM_RET_TEXT message belongs to
 * the IME, so the queue gets a copy, which TextIM::Pad frees. */
static void ImPostMessage(void *p)
{
	TextIM_ReturnMessage_t *msg = (TextIM_ReturnMessage_t *)p;

	pthread_mutex_lock(&g_padMutex);
	if (msg->type == TEXTIM_RET_TEXT) {
		TextIM_ReturnMessage_t tmp = *msg;
		unsigned int n = (ResUcs2Len(msg->u.text) + 1) * 2;
		void *p = malloc(n);

		tmp.u.text = (short *)p;
		memcpy(p, msg->u.text, n);
		g_padQueue.push_back(tmp);
	} else {
		g_padQueue.push_back(*msg);
	}
	pthread_mutex_unlock(&g_padMutex);
}

/* Delivers a message of the IME: text and editing keys to the client (a TextField or a SimpleTextEdit),
 * sounds to the sound driver, and the keyboard rectangle to g_skbRect. */
static void PadDispatch(TextIM_ReturnMessage_t *m)
{
	TextField *pa = dynamic_cast<TextField *>(g_clientObj);
	SimpleTextEdit *pb = dynamic_cast<SimpleTextEdit *>(g_clientObj);
	/* Entries of dirtyChars without the terminator */
	int nDirty = sizeof(dirtyChars) / sizeof(dirtyChars[0]) - 1;

	switch (m->type) {
	case 0:
	case 1:
		break;

	case TEXTIM_RET_TEXT:
		if (pa) {
			unsigned int n = (ResUcs2Len(m->u.text) + 1) * 2;

			g_cnvBufA = (unsigned char *)malloc(n);
			if (!g_cnvBufA)
				return;
			g_cnvChrA = (short *)g_cnvBufA;
			memcpy(g_cnvBufA, m->u.text, n);
			for (unsigned int i = 0; i < n / 2; i++) {
				for (int k = 0; k < nDirty; k++) {
					if (dirtyChars[k].from != (unsigned short)g_cnvChrA[i])
						continue;
					g_cnvBufA[i * 2] = (unsigned char)dirtyChars[k].to;
					g_cnvBufA[i * 2 + 1] = (unsigned char)(dirtyChars[k].to >> 8);
					break;
				}
			}

			if (g_cnvBufA[0] == TEXTIM_CHAR_BACKSPACE && g_cnvBufA[1] == 0) {
				pa->Action(TextField::AC_DeletePrevChar_);
			} else if (g_cnvBufA[0] == TEXTIM_CHAR_DELETE && g_cnvBufA[1] == 0) {
				pa->Action(TextField::AC_DeleteNextChar_);
			} else if (g_cnvBufA[0] == TEXTIM_CHAR_LEFT && g_cnvBufA[1] == 0) {
				pa->Action(TextField::AC_PrevChar_);
			} else if (g_cnvBufA[0] == TEXTIM_CHAR_RIGHT && g_cnvBufA[1] == 0) {
				pa->Action(TextField::AC_NextChar_);
			} else if (g_cnvBufA[0] == TEXTIM_CHAR_ENTER && g_cnvBufA[1] == 0) {
				g_accepted = true;
				TextIM::Close();
			} else if (g_cnvBufA[0] == TEXTIM_CHAR_ESCAPE && g_cnvBufA[1] == 0) {
				g_accepted = false;
				TextIM::Close();
			} else if (g_cnvBufA[0] == TEXTIM_CHAR_SHIFT_ENTER && g_cnvBufA[1] == 0) {
				g_accepted = true;
				TextIM::Close();
			} else if (g_cnvBufA[0] == TEXTIM_CHAR_UP && g_cnvBufA[1] == 0) {
			} else if (g_cnvBufA[0] == TEXTIM_CHAR_DOWN && g_cnvBufA[1] == 0) {
			} else if (g_cnvBufA[0] == TEXTIM_CHAR_HOME && g_cnvBufA[1] == 0) {
				pa->Action(TextField::AC_Begin_);
			} else if (g_cnvBufA[0] == TEXTIM_CHAR_END && g_cnvBufA[1] == 0) {
				pa->Action(TextField::AC_End_);
			} else if (g_cnvBufA[0] == TEXTIM_CHAR_PAGE_DOWN && g_cnvBufA[1] == 0) {
			} else if (g_cnvBufA[0] == TEXTIM_CHAR_PAGE_UP && g_cnvBufA[1] == 0) {
			} else if (g_cnvBufA[0] == TEXTIM_CHAR_INSERT && g_cnvBufA[1] == 0) {
			} else {
				for (short *q = (short *)g_cnvBufA; *q; q++) {
					short buf[2];
					short *one = buf;
					int found;

					if ((unsigned short)*q < ' ')
						continue;
					found = 0;
					for (short *c = (short *)g_chars; *c; c++) {
						if (*q == *c) {
							found = 1;
							break;
						}
					}
					if (found ? !g_charsAllowOnly : g_charsAllowOnly)
						continue;
					memset(one, 0, sizeof(buf));
					buf[0] = *q;
					pa->Action(TextField::AC_InsertString_Ucs2_, (unsigned char *)one);
				}
			}
			free(g_cnvBufA);
		} else if (pb) {
			unsigned int n = (ResUcs2Len(m->u.text) + 1) * 2;

			g_cnvBufB = (unsigned char *)malloc(n);
			if (!g_cnvBufB)
				return;
			g_cnvChrB = (short *)g_cnvBufB;
			memcpy(g_cnvBufB, m->u.text, n);
			for (unsigned int i = 0; i < n / 2; i++) {
				for (int k = 0; k < nDirty; k++) {
					if (dirtyChars[k].from != (unsigned short)g_cnvChrB[i])
						continue;
					g_cnvBufB[i * 2] = (unsigned char)dirtyChars[k].to;
					g_cnvBufB[i * 2 + 1] = (unsigned char)(dirtyChars[k].to >> 8);
					break;
				}
			}

			if (g_cnvBufB[0] == TEXTIM_CHAR_BACKSPACE && g_cnvBufB[1] == 0) {
				pb->Action(SimpleTextEdit::AC_DELETE_PREV_CHAR);
			} else if (g_cnvBufB[0] == TEXTIM_CHAR_DELETE && g_cnvBufB[1] == 0) {
				pb->Action(SimpleTextEdit::AC_DELETE_NEXT_CHAR);
			} else if (g_cnvBufB[0] == TEXTIM_CHAR_LEFT && g_cnvBufB[1] == 0) {
				pb->Action(SimpleTextEdit::AC_PREV_CHAR);
			} else if (g_cnvBufB[0] == TEXTIM_CHAR_RIGHT && g_cnvBufB[1] == 0) {
				pb->Action(SimpleTextEdit::AC_NEXT_CHAR);
			} else if (g_cnvBufB[0] == TEXTIM_CHAR_ENTER && g_cnvBufB[1] == 0) {
				if (!TextIM_SkbCheckPressR1() && !(TextIM_CheckModeKey() & FEP_KEY_SHIFT)) {
					g_accepted = true;
					pb->Action(SimpleTextEdit::AC_NEW_LINE);
				} else {
					g_accepted = true;
					TextIM::Close();
				}
			} else if (g_cnvBufB[0] == TEXTIM_CHAR_SHIFT_ENTER && g_cnvBufB[1] == 0) {
				g_accepted = true;
				TextIM::Close();
			} else if (g_cnvBufB[0] == TEXTIM_CHAR_ESCAPE && g_cnvBufB[1] == 0) {
				g_accepted = false;
				TextIM::Close();
			} else if (g_cnvBufB[0] == TEXTIM_CHAR_UP && g_cnvBufB[1] == 0) {
				pb->Action(SimpleTextEdit::AC_PREV_LINE);
			} else if (g_cnvBufB[0] == TEXTIM_CHAR_DOWN && g_cnvBufB[1] == 0) {
				pb->Action(SimpleTextEdit::AC_NEXT_LINE);
			} else if (g_cnvBufB[0] == TEXTIM_CHAR_HOME && g_cnvBufB[1] == 0) {
				pb->Action(SimpleTextEdit::AC_BEGIN_TEXT);
			} else if (g_cnvBufB[0] == TEXTIM_CHAR_END && g_cnvBufB[1] == 0) {
				pb->Action(SimpleTextEdit::AC_END_TEXT);
			} else if (g_cnvBufB[0] == TEXTIM_CHAR_PAGE_DOWN && g_cnvBufB[1] == 0) {
				pb->Action(SimpleTextEdit::AC_NEXT_PAGE);
			} else if (g_cnvBufB[0] == TEXTIM_CHAR_PAGE_UP && g_cnvBufB[1] == 0) {
				pb->Action(SimpleTextEdit::AC_PREV_PAGE);
			} else if (g_cnvBufB[0] == TEXTIM_CHAR_INSERT && g_cnvBufB[1] == 0) {
				pb->Action(SimpleTextEdit::AC_INSERT);
			} else {
				for (short *q = (short *)g_cnvBufB; *q; q++) {
					short buf[2];
					short *one = buf;
					int found;

					if ((unsigned short)*q < ' ')
						continue;
					found = 0;
					for (short *c = (short *)g_chars; *c; c++) {
						if (*q == *c) {
							found = 1;
							break;
						}
					}
					if (found ? !g_charsAllowOnly : g_charsAllowOnly)
						continue;
					memset(one, 0, sizeof(buf));
					buf[0] = *q;
					pb->Action(SimpleTextEdit::AC_INSERT_STRING_UCS2_DIV, (unsigned char *)one);
				}
			}
			free(g_cnvBufB);
		}
		break;

	case TEXTIM_RET_SOUND:
		if (m->u.value == TEXTIM_SE_ENTER)
			SetSeVolume(SE_VOLUME / 2);
		else
			SetSeVolume(SE_VOLUME);
		sceSdRemote(1, 5424, 1, m->u.value); /* plays a sound effect */
		break;

	case TEXTIM_RET_SKBRECT:
		g_skbRect.x = m->rect[0];
		g_skbRect.y = m->rect[1];
		g_skbRect.w = m->rect[2];
		g_skbRect.h = m->rect[3];
		break;

	case TEXTIM_RET_MODEBAR:
	case 6:
	case 7:
		break;
	}
}

/* Draws a string with the default font (PLTM_DrawString). */
static void ResDrawString(int halfW, int fullW, long long pen, int baseline, int unused8, int count, int start,
    PLTM_String *str, const PltmColor *color)
{
	PLTM_DrawString(Font::Get(0), halfW, fullW, pen, baseline, unused8, count, start, str, color);
}

/* Passes the default font to PLTM_GetTextRect. */
static int ResGetTextRect(int halfW, int fullW, PLTM_String *str)
{
	return PLTM_GetTextRect(Font::Get(0), halfW, fullW, str);
}

/* Starts the IME with the callbacks of this file and the system settings. */
static void ImSetup()
{
	TextIM_ArgTable cfg;

	pthread_mutex_init(&g_padMutex, 0);
	memset(&cfg, 0, sizeof(cfg));
	cfg.interlace = 0;
	cfg.frameRate = 60;
	cfg.scaleX = (float)SysOption.getResWidth() / 640.0f;
	cfg.scaleY = (float)SysOption.getResHeight() / 448.0f;
	cfg.flags = 0;
	/* The ATOK key binding enables both drags, and TextIM_Init takes any flag as the ATOK key map */
	if (SysOption.getAtokKeyBind() == 1)
		cfg.flags = TEXTIM_FLAG_DRAG_SKB | TEXTIM_FLAG_DRAG_BAR;
	cfg.repeatTime1 = 500;
	cfg.repeatTime2 = 50;
	cfg.kbdDelay = KbdDelayFromSetting(SysOption.getKeyboardRepeatWait());
	cfg.kbdRate = KbdRateFromSetting(SysOption.getKeyboardRepeatSpeed());
	cfg.dragThreshold = 20;
	cfg.focusFollowsMouse = 0;
	cfg.alloc = malloc;
	cfg.memalign = memalign;
	cfg.free = free;
	cfg.alloc2 = ResMalloc;
	cfg.mem.alloc = ResTexAlloc;
	cfg.mem.free = ResTexFree;
	cfg.flush = ResTexAddDma;
	cfg.sendBack = ImPostMessage;
	cfg.setImage = ResTexCreate;
	cfg.texUse = Texture::Use;
	cfg.texRelease = Texture::Release;
	cfg.newString = PLTM_CreateStringFromUtf8;
	cfg.newString2 = PLTM_CreateStringFromUtf8_2;
	cfg.destroyString = PLTM_DestroyString;
	/* The IME passes the same ten words with its own types */
	cfg.drawString = (void *(*)(long long, long long, long long, int, int, void *, void *))ResDrawString;
	cfg.getTextRect = ResGetTextRect;
	cfg.screen.maxX = SysOption.getResWidth();
	cfg.screen.maxY = SysOption.getResHeight();
	cfg.screen.minX = 32;
	cfg.screen.marginX = 32;
	cfg.screen.minY = 70;
	cfg.screen.marginY = 70;
	cfg.listMinX = 32;
	cfg.listMarginX = 32;
	cfg.listMinY = 32;
	cfg.listMarginY = 32;
	cfg.unused98 = 8;

	s_stopped = 0;
	s_opened = 0;
	g_clientObj = 0;
	g_padQueue.erase(g_padQueue.begin(), g_padQueue.end());
	memset(g_chars, 0, sizeof(g_chars));
	g_charsAllowOnly = 0;
	if (TextIM_Init(&cfg)) {
		TextIM_Create(0);
		TextIM_SkbMove(95, 140, 1);
		TextIM_SkbMoveModebar(cfg.screen.maxX, cfg.screen.maxY, 1);
		TextIM_SkbClose();
		TextIM_SetKanalock(SysOption.getAtokMode());
		s_initialized = 1;
	} else {
		s_initialized = 0;
	}
}

static int KbdDelayFromSetting(int mode)
{
	int v = KBD_DELAY_NORMAL;

	if (mode == 0)
		v = KBD_DELAY_SHORT;
	else if (mode == 2)
		v = KBD_DELAY_LONG;
	return v;
}

static int KbdRateFromSetting(int mode)
{
	int v = KBD_PERIOD_NORMAL;

	if (mode == 0)
		v = KBD_PERIOD_FAST;
	else if (mode == 2)
		v = KBD_PERIOD_SLOW;
	return v;
}

/* Saves the keyboard settings to the system ini and shuts the IME down. */
static void ImTeardown()
{
	if (s_initialized) {
		s_initialized = 0;
		syscnf_setKbdOnOff(s_skbShown);
		if (!(g_openFlags & TEXTIM_LOCK_KEYBOARD))
			syscnf_setKbdQwerty(s_skbQwerty);
		systemini_write(0, 0);
		TextIM_SkbClose();
		TextIM_Delete();
		TextIM_Destroy();
		TextIM_Destroy_noreuse();
	}
	SetSeVolume(SE_VOLUME);
}

void TextIM::Init()
{
	s_initialized = 0;
	LockUsbKB(0);
	g_atokModeOn = SysOption.getAtokMode() != 0;
	s_skbShown = SysOption.getSoftkbOnOff() != 0;
	s_skbQwerty = SysOption.getSoftkbQwerty() != 0;
	int rate = KbdRateFromSetting(SysOption.getKeyboardRepeatSpeed());
	int delay = KbdDelayFromSetting(SysOption.getKeyboardRepeatWait());
	/* The keymap first: conkbd_init builds its key table from the keymap of
	   the kernel (conkbd_mapupdate). */
	UpdateKeyboardType();
	TextIM_Init0(rate, delay);
	UpdateAtokMode();
}

void TextIM::Shutdown()
{
	TextIM_Destroy0();
	s_initialized = 0;
}

/* Modify-verify callback of a TextField: rejects an insertion past the length limit of Open. */
static void CheckLimitTextField(TextField::CallData_ModifyVerify *m)
{
	switch (g_lengthUnit) {
	case TEXTIM_LENGTH_BYTES: {
		string s;

		m->editor->GetOption(OPT_UTF8, s);
		unsigned int n = sceCccStrlenUTF16((unsigned short *)m->data) * 4 + 1;
		char *q = (char *)malloc(n);
		sceCccUTF16toUTF8((unsigned char *)q, n, (unsigned short *)m->data);
		unsigned int len = strlen(q);
		free(q);
		if (g_maxLength < s.size() + len + 1)
			m->allow = 0;
		break;
	}
	case TEXTIM_LENGTH_CHARS: {
		int n = 0;

		m->editor->GetOption(OPT_LEN, n, 1);
		if (g_maxLength < n + ResUcs2Len((const short *)m->data))
			m->allow = 0;
		break;
	}
	}
}

/* Modify-verify callback of a SimpleTextEdit: rejects an edit past the length limit of Open, and pasting. */
static void CheckLimitTextEdit(SimpleTextEdit::CallData_ModifyVerify *m)
{
	switch (m->option) {
	case 1:
	case 2:
	case 3:
	case 4:
		m->allow = 1;
		break;

	case STE_VERIFY_NEW_LINE:
		switch (g_lengthUnit) {
		case TEXTIM_LENGTH_BYTES:
			if (g_maxLength < m->textBytes + 2)
				m->allow = 0;
			break;
		case TEXTIM_LENGTH_CHARS:
			if (g_maxLength < m->textLength + 1)
				m->allow = 0;
			break;
		}
		break;

	case STE_VERIFY_PASTE:
		m->allow = 0;
		break;

	case STE_VERIFY_UCS2:
		switch (g_lengthUnit) {
		case TEXTIM_LENGTH_BYTES: {
			if (!m->data) {
				m->allow = 0;
				return;
			}
			unsigned int n = sceCccStrlenUTF16((unsigned short *)m->data) * 4 + 1;
			char *q = (char *)malloc(n);
			if (!q) {
				m->allow = 0;
				return;
			}
			sceCccUTF16toUTF8((unsigned char *)q, n, (unsigned short *)m->data);
			unsigned int len = strlen(q);
			free(q);
			if (g_maxLength < m->textBytes + len + 1)
				m->allow = 0;
			return;
		}
		case TEXTIM_LENGTH_CHARS:
			if (!m->data) {
				m->allow = 0;
				return;
			}
			if (g_maxLength < m->textLength + ResUcs2Len((const short *)m->data))
				m->allow = 0;
			return;
		}
		/* Another unit falls through to the UTF-8 check */

	case STE_VERIFY_UTF8:
		switch (g_lengthUnit) {
		case TEXTIM_LENGTH_BYTES: {
			if (!m->data) {
				m->allow = 0;
				break;
			}
			unsigned int len = strlen((const char *)m->data);
			if (g_maxLength < m->textBytes + len + 1)
				m->allow = 0;
			break;
		}
		case TEXTIM_LENGTH_CHARS: {
			if (!m->data) {
				m->allow = 0;
				break;
			}
			unsigned int n = (strlen((const char *)m->data) + 1) * 2;
			short *q = (short *)malloc(n);
			if (!q) {
				m->allow = 0;
				break;
			}
			sceCccUTF8toUTF16((unsigned short *)q, n, (unsigned char *)m->data);
			unsigned int len2 = ResUcs2Len(q);
			free(q);
			if (g_maxLength < m->textLength + len2)
				m->allow = 0;
			break;
		}
		}
		break;
	}
}

/* Destroy callback of a client object: closes the IME if the object is the one using it. */
static void CloseIfOwner(Hook *o, void *, void *)
{
	if (o == g_clientObj)
		TextIM::Close();
}

/* Opens the IME on a TextField or SimpleTextEdit: notify gets the text when the IME closes. chars (0-terminated)
 * are the only characters allowed, or with allowOnly false the forbidden ones; disabledKeys (0-terminated, at
 * most 15) are SKB_CODE_* keys to grey out. */
int TextIM::Open(Object *obj, void (*notify)(bool, const string &), int keyboard, int inputMode, int flags,
    int lengthUnit, unsigned int maxLength, int *chars, bool allowOnly, unsigned int *disabledKeys)
{
	ImSetup();
	if (!s_initialized)
		return 0;

	g_clientObj = obj;
	g_notify = notify;

	TextField *pa = dynamic_cast<TextField *>(obj);
	SimpleTextEdit *pb = dynamic_cast<SimpleTextEdit *>(g_clientObj);
	if (pa) {
		pa->SetModifyVerifyCallback(CheckLimitTextField);
	} else if (pb) {
		pb->SetModifyVerifyCallback(CheckLimitTextEdit);
		TextIM_SkbMove(60, 165, 1);
	}

	if (!g_clientObj->GetUserData(USERDATA_TDCS)) {
		g_clientObj->SetUserData(USERDATA_TDCS, (void *)1);
		g_clientObj->SetCallback(HOOK_DESTROY, CloseIfOwner, 0);
	}
	TextIM_SkbHide();

	static SkbCodeList s_charList;
	static SkbCodeList *s_keyList; /* s_charList once it holds disabled keys */
	static int s_charItems[MAX_CHARS][SKB_CODE_SEQ_LEN];
	int *p = chars;
	memset(s_charItems, 0, sizeof(s_charItems));
	memset(g_chars, 0, sizeof(g_chars));

	int n = 0;
	while (*p != 0 && n < MAX_CHARS) {
		s_charItems[n][0] = *p;
		g_chars[n] = (unsigned short)*p;
		n++;
		p++;
	}

	if (disabledKeys == 0) {
		if (keyboard == TEXTIM_KEYBOARD_QWERTY && inputMode == TEXTIM_INPUT_DIRECT
		    && flags == (TEXTIM_LOCK_KEYBOARD | TEXTIM_LOCK_INPUT_MODE | TEXTIM_KANA_LOCK_FIXED)) {
			s_charItems[n][0] = SKB_CODE_KANA;
			n++;
			s_keyList = &s_charList;
			s_charItems[n][0] = SKB_CODE_ABC_QWERTY;
			n++;
		} else if (flags & (TEXTIM_HALF_WIDTH | TEXTIM_FULL_WIDTH)) {
			s_charItems[n][0] = SKB_CODE_KANA;
			n++;
			s_keyList = &s_charList;
		}
	} else {
		s_keyList = &s_charList;
		int j = 0;
		while (disabledKeys[j] != 0 && j < 15) {
			s_charItems[n][0] = disabledKeys[j];
			n++;
			j++;
		}
	}
	s_charList.count = n;
	s_charList.seq = s_charItems;

	g_lengthUnit = lengthUnit;
	g_maxLength = maxLength;
	int mode;
	if (allowOnly) {
		g_charsAllowOnly = 1;
		TextIM_SkbOpen(0, &s_charList, s_keyList);
	} else {
		g_charsAllowOnly = 0;
		TextIM_SkbOpen(&s_charList, 0, s_keyList);
	}
	mode = 0;

	/* mode: the button of the mode bar (hiragana, katakana, ABC, numbers, symbols) */
	switch (keyboard) {
	case TEXTIM_KEYBOARD_DEFAULT:
		break;
	case TEXTIM_KEYBOARD_HIRAGANA:
		mode = 0;
		TextIM_SkbChangeMode(0, -1);
		break;
	case TEXTIM_KEYBOARD_KATAKANA:
		mode = 1;
		TextIM_SkbChangeMode(1, -1);
		break;
	case TEXTIM_KEYBOARD_ABC:
		mode = 2;
		TextIM_SkbChangeMode(2, 0);
		break;
	case TEXTIM_KEYBOARD_QWERTY:
		mode = 2;
		TextIM_SkbChangeMode(2, 1);
		break;
	case TEXTIM_KEYBOARD_NUMBERS:
		mode = 3;
		TextIM_SkbChangeMode(3, -1);
		break;
	case TEXTIM_KEYBOARD_SYMBOLS:
		mode = 4;
		TextIM_SkbChangeMode(4, -1);
		break;
	case TEXTIM_KEYBOARD_ALPHANUMERIC:
		TextIM_SetKbdCombinationType(1);
		break;
	}

	if (inputMode != TEXTIM_INPUT_DEFAULT) {
		if (inputMode >= 0) {
			if (inputMode < TEXTIM_INPUT_COUNT)
				TextIM_SetInputMode(inputMode - TEXTIM_INPUT_HIRAGANA);
		}
	}

	g_openFlags = flags;
	if (SysOption.getAtokMode() == 1 && inputMode != TEXTIM_INPUT_DIRECT) {
		flags |= TEXTIM_KANA_LOCK;
		if (inputMode == TEXTIM_INPUT_DEFAULT)
			TextIM_SetInputMode(FEPBAR_MODE_HIRAGANA);
		TextIM_SetKanamode(1);
	}
	TextIM_SetKanalock((flags & TEXTIM_KANA_LOCK) != 0);
	TextIM_SetKanalockFix((flags & TEXTIM_KANA_LOCK_FIXED) != 0);

	/* 0: the width key free, 1: half width, 2: full width */
	int width = (keyboard == TEXTIM_KEYBOARD_ABC || keyboard == TEXTIM_KEYBOARD_QWERTY);
	int fixedInput = (flags & TEXTIM_FIXED_INPUT) != 0;
	if (flags & TEXTIM_HALF_WIDTH)
		width = 1;
	else if (flags & TEXTIM_FULL_WIDTH)
		width = 2;
	TextIM_SetSoftkbdFixinput(fixedInput, width);
	TextIM_SetModeLock((flags & TEXTIM_LOCK_INPUT_MODE) != 0, flags & TEXTIM_LOCK_KEYBOARD);

	if (!(flags & TEXTIM_LOCK_KEYBOARD))
		TextIM_SkbChangeMode(mode, s_skbQwerty);

	TextIM_SkbResetCursorpos();
	if (s_skbShown != 0 || (flags & TEXTIM_SHOW_KEYBOARD) != 0)
		TextIM_SkbShow();
	else
		TextIM_SkbHide();

	int px = 0, py = 0;
	px = 0;
	py = 0;
	TextIM_SkbGetMode(&px, &py);
	SetPadHelpStrings();
	s_opened = 1;
	g_accepted = false;
	LockUsbKB(1);
	sceSdRemote(1, 5424, 1, TEXTIM_SE_HELP);
	return 1;
}

/* Passes the text of the client to the notify callback, saves the keyboard state and shuts the IME down. */
void TextIM::Close()
{
	LockUsbKB(0);
	if (!s_initialized)
		return;
	if (g_notify && g_clientObj) {
		string s;
		g_clientObj->GetOption(OPT_UTF8, s);
		g_notify(g_accepted, s);
	}
	g_clientObj = 0;
	s_opened = 0;
	s_skbShown = TextIM_SkbCheckShownSKB() != 0;
	int mode, sub;
	TextIM_SkbGetMode(&mode, &sub);
	s_skbQwerty = sub != 0;
	TextIM_SkbClose();
	ImTeardown();
	g_closedPadCalls = 2;
}

void TextIM::Stop()
{
	s_stopped = 1;
}

void TextIM::Restart()
{
	s_stopped = 0;
}

/* Position of the object in the scene window, scaled to window coordinates. */
static vec4 GetClientPos(Object *o)
{
	int sw, sh, sd;
	int rx, ry, rw, rh;

	GetSceneWindow(o)->GetScreen(sw, sh, sd);
	GetSceneWindow(o)->GetRect(rx, ry, rw, rh);
	Object *ow = GetSceneWindow(o)->disp2d;
	vec4 r = o->GetPos(ow, vec4(0, 0, 0, 1));
	r.x = r.x * rw / sw;
	r.y = r.y * rh / sh;
	return r;
}

/* Point (x, y) scaled from screen to window coordinates. */
static FepRect ScreenToWindow(Object *o, int x, int y)
{
	FepRect r;
	int sw, sh, sd;
	int rt, rw, rh;

	GetSceneWindow(o)->GetScreen(sw, sh, sd);
	GetSceneWindow(o)->GetRect(rt, rt, rw, rh);
	r.x = x * rw / sw;
	r.y = y * rh / sh;
	return r;
}

/* Runs the IME for one frame and draws the preedit and the software keyboard. */
void TextIM::Draw()
{
	/* last drawn state */
	static int s_lastHasWidth;
	static FepRect s_lastTextRect; /* unused, but part of the layout */

	SimpleTextEdit *px = dynamic_cast<SimpleTextEdit *>(g_clientObj);

	if (s_initialized && !s_stopped) {
		myUsbKeyboard_Clear();
		if (g_clientObj) {
			UpdatePadHelp();
			vec4 rc = GetClientPos(g_clientObj);
			FepRect pre;
			FepRect text;
			int sx, sy, room;
			int cols, preeditX, hasWidth, curX, curY;

			/* Once the position is read, rc holds the text rectangle */
			FepRect *textRect = (FepRect *)&rc;
			sx = (int)rc.x;
			sy = (int)rc.y;
			g_clientObj->GetOption(OPT_W64, cols, 1);
			cols = cols / 64;
			TextIM_MakeDrawPreedit(&preeditX, &pre, 0);
			TextIM_GetTextRect(textRect, &hasWidth);
			if (hasWidth != s_lastHasWidth)
				g_clientObj->SetOption(OPT_CRSW, hasWidth == 0, 1);
			g_clientObj->GetOption(OPT_CX64, curX, 1);
			if (px)
				g_clientObj->GetOption(OPT_CY64, curY, 1);
			else
				curY = 0;

			FepRect rect = ScreenToWindow(g_clientObj, curX, curY);
			text = rect;
			curX = (int)text.x;
			curY = (int)text.y;
			if (curX / 64 + pre.w < cols) {
				room = curX / 64;
			} else {
				room = cols - pre.w;
				if (cols < pre.w)
					room = 0;
			}
			memset(&rect, 0, sizeof(rect));
			rect.w = cols - room;
			rect.h = 20;
			text = rect;
			rect = FepRect();
			rect.w = cols;
			rect.h = 20;
			TextIM_TxtMove(room + sx, curY / 64 + sy, text, rect);
			TextIM_MakeDrawPreedit(&preeditX, &pre, 1);
			s_lastHasWidth = hasWidth;
			s_lastTextRect = *(FepRect *)&rc;
		} else {
			int preeditX;
			FepRect pre;
			TextIM_MakeDrawPreedit(&preeditX, &pre, 1);
		}
		TextIM_Run();
	} else {
		myUsbKeyboard_Run();
	}
}

int TextIM::IsOpened()
{
	if (g_closedPadCalls > 0)
		return 1;
	int result = 0;
	if (s_initialized)
		result = s_opened != 0;
	return result;
}

Object *TextIM::GetClientObject()
{
	return g_clientObj;
}

/* Passes the pad buttons to the IME, then delivers the messages it sent back. */
void TextIM::Pad(unsigned short pad)
{
	if (s_initialized && !s_stopped) {
		TextIMMsg msg;
		msg.type = TEXTIM_MSG_PAD;
		if (s_opened)
			msg.body.pad[0] = pad;
		else
			msg.body.pad[0] = 0;
		msg.body.pad[1] = 0;
		TextIM_SendMessage(&msg);

		for (;;) {
			pthread_mutex_lock(&g_padMutex);
			if (g_padQueue.begin() == g_padQueue.end()) {
				pthread_mutex_unlock(&g_padMutex);
				break;
			}
			TextIM_ReturnMessage_t ev = *g_padQueue.begin();
			pthread_mutex_unlock(&g_padMutex);
			PadDispatch(&ev);
			if (ev.type == TEXTIM_RET_TEXT)
				free(ev.u.text);
			pthread_mutex_lock(&g_padMutex);
			g_padQueue.erase(g_padQueue.begin());
			pthread_mutex_unlock(&g_padMutex);
		}
	}
	if (g_closedPadCalls > 0)
		g_closedPadCalls--;
}

void TextIM::GetSkbRect(int &x, int &y, int &w, int &h)
{
	x = g_skbRect.x;
	y = g_skbRect.y;
	w = g_skbRect.w;
	h = g_skbRect.h;
}

int TextIM::LockUsbKB(int lock)
{
	return TextIM_SetUsbkbdStatus(lock) != 0;
}

void TextIM::SoftKbMove(int x, int y, bool immediate)
{
	TextIM_SkbMove(x, y, immediate);
}

void TextIM::SoftKbMoveModebar(int x, int y, bool immediate)
{
	TextIM_SkbMoveModebar(x, y, immediate);
}

static const char *g_keymaps[] = {
	"/usr/lib/kbd/keymaps/i386/qwerty/jp106.kmap.gz",
	"/usr/lib/kbd/keymaps/i386/qwerty/us.kmap.gz",
	"/usr/lib/kbd/keymaps/i386/azerty/fr.kmap.gz",
	"/usr/lib/kbd/keymaps/i386/qwerty/es.kmap.gz",
	"/usr/lib/kbd/keymaps/i386/qwerty/gr.kmap.gz",
	"/usr/lib/kbd/keymaps/i386/qwerty/it.kmap.gz",
	"/usr/lib/kbd/keymaps/i386/qwerty/nl.kmap.gz",
	"/usr/lib/kbd/keymaps/i386/qwerty/gr.kmap.gz",
	"/usr/lib/kbd/keymaps/i386/qwerty/uk.kmap.gz",
	"/usr/lib/kbd/keymaps/i386/qwerty/cf.kmap.gz",
};

/* Loads the console keymap of the keyboard type chosen in the system settings. */
void TextIM::UpdateKeyboardType()
{
	int status;
	int pid = fork();
	if (pid == -1)
		return;
	if (pid == 0) {
		execl("/bin/loadkeys", "/bin/loadkeys", "-d", g_keymaps[SysOption.getKeyboardType()], 0);
		_exit(1);
	}
	waitpid(pid, &status, 0);
}

void TextIM::UpdateKbdRate(int type, int mode)
{
	Stop();
	int rate = KBD_PERIOD_NORMAL;
	switch (type) {
	case 0:
		rate = KBD_PERIOD_FAST;
		break;
	case 2:
		rate = KBD_PERIOD_SLOW;
		break;
	}
	int delay = KBD_DELAY_NORMAL;
	if (mode != 0) {
		if (mode == 2)
			delay = KBD_DELAY_LONG;
	} else {
		delay = KBD_DELAY_SHORT;
	}
	TextIM_SetKbdrate(rate, delay);
	Restart();
}

void TextIM::UpdateAtokMode()
{
	Stop();
	TextIM_SetKanamode(SysOption.getAtokMode());
	Restart();
}

void TextIM::UpdateAtokKeyBind()
{}

/* Sets the pad buttons whose help is shown: circle and cross, square when there is a character at the cursor
 * or a preedit, and triangle with a preedit or a conversion, except in fixed input modes. */
static void UpdatePadHelp()
{
	if (!TextIM_SkbCheckShownSKB()) {
		SystemParam::padhelp_onoff = PADHELP_CIRCLE | PADHELP_CROSS;
	} else if (TextIM_SkbCheckShownSKBHELP()) {
		SystemParam::padhelp_onoff = PADHELP_CROSS;
	} else {
		int pre = TextIM_SkbCheckHavePreedit() != 0;
		int conv = TextIM_SkbCheckRunningConvert() != 0;
		int bits = PADHELP_SQUARE;

		if (g_clientObj) {
			int cpos = 0;
			int len = 0;

			g_clientObj->GetOption(OPT_CPOS, cpos, 1);
			g_clientObj->GetOption(OPT_LEN, len, 1);
			if (!pre) {
				int r = TextIM_SkbCheckPressR1();

				if (r == 1)
					bits = (cpos < len) ? PADHELP_SQUARE : 0;
				else
					bits = (cpos < 1) ? 0 : PADHELP_SQUARE;
			} else {
				bits = 0;
				if (!TextIM_SkbCheckPressR1() && !TextIM_SkbCheckRunningConvert())
					bits = PADHELP_SQUARE;
			}
		}
		int e = PADHELP_TRIANGLE;
		unsigned char mode = TextIM_GetInputMode();

		if (!(conv || pre) || (mode >= FEPBAR_MODE_FIXED && mode <= FEPBAR_MODE_FIXED + FEPBAR_MODE_HALF_ALNUM))
			e = 0;
		int v = bits | PADHELP_CIRCLE | PADHELP_CROSS;

		SystemParam::padhelp_onoff = e | v;
	}
}

/* Sets the labels of the pad help buttons. */
static void SetPadHelpStrings()
{
	SystemParam::padhelp_str_rr = GetText(2);
	SystemParam::padhelp_str_rd = GetText(1);
	SystemParam::padhelp_str_ru = GetText(3);
	SystemParam::padhelp_str_rl = GetText(0);
}
