/*
 * ATOK engine client: loads the two engine modules (atokcodeconv.so and
 * atok12engine.so) with dlopen, configures a session and exchanges
 * messages with it for the front-end processor.
 */

#include <pwd.h>
#include <unistd.h>
#include <dlfcn.h>
#include "textim_debug.h"
#include "atok.h"
#include "atok_tables.h"
#include "fepbar.h"
#include "feplist.h"
#include "fepmain.h"
#include <string.h>

typedef void *AtokHandle;

/* Functions of pAtokCommunicate. */
#define ATOK_FN_ON 1          /* turns the conversion on */
#define ATOK_FN_OFF 2         /* turns it off */
#define ATOK_FN_KANAMODE 28   /* kana.mode */
#define ATOK_FN_INPUTMODE 37  /* args.param 1, or 2 for half-width direct input */
#define ATOK_FN_SUBMODE 47    /* args.param: a submode of ict_conv_table */
#define ATOK_FN_TABLE 178     /* loads a table: AtokOpenMsg */
#define ATOK_FN_KEY 352       /* key.code, and key.arg for ATOK_KEY_UCS2 */
#define ATOK_FN_CANDLIST 822  /* args.param: the candidate to choose, or 0xFFFF to read them all */

/* Key codes of ATOK_FN_KEY besides FEP_KEY_*. */
#define ATOK_KEY_NONE 0xffff  /* no key, as in the key maps; sent around every request */
#define ATOK_KEY_UCS2 0x7ffb  /* key.arg is a UCS-2 character */

static AtokHandle g_atokHandle = 0;
static int g_atokInited = 0;  /* atok_connect succeeded */
int atok_havepreedit, atok_preeditcurpos, atok_halfchar_flag;
static int g_atokModeActive;  /* the conversion is on */

/* Argument block of a request, at +0x100 of the message buffer. */
typedef struct {
	/* 0x00 */ unsigned short param;
	/* 0x02 */ unsigned char pad_02[4];
	/* 0x06 */ unsigned short count;  /* candidates returned */
	/* 0x08 */ unsigned char pad_08[28];
	/* 0x24 */ short *textPtr;           /* receives the texts, one after the other */
	/* 0x28 */ unsigned char *lenSrcPtr;  /* receives their lengths */
	/* 0x2C */ void *extraPtr;
} AtokArgs;

/* Engine state after a request, at +0x44 of the message buffer. */
typedef struct {
	/* 0x00 */ unsigned short preeditLen;
	/* 0x02 */ unsigned char pad_02[4];
	/* 0x06 */ unsigned short cursorPos;
	/* 0x08 */ unsigned char pad_08[16];
	/* 0x18 */ unsigned char inputMode;  /* 1: conversion on */
	/* 0x19 */ unsigned char pad_19[1];
	/* 0x1A */ unsigned short modeFlags;  /* ATOK_MODE_* */
} AtokState;

/* AtokState::modeFlags. */
#define ATOK_MODE_HIRAGANA 0x01
#define ATOK_MODE_KATAKANA 0x02
#define ATOK_MODE_ALNUM 0x04
#define ATOK_MODE_HALF 0x08   /* half-width katakana or alphanumerics */
#define ATOK_MODE_FIXED 0x10  /* fixed input */

static union {
	unsigned char raw[352];
	struct {  /* ATOK_FN_KEY */
		/* 0x00 */ unsigned short pad_00;
		/* 0x02 */ unsigned short code;
		/* 0x04 */ unsigned char pad_04[14];
		/* 0x12 */ unsigned short arg;
	} key;
	struct {
		/* 0x00 */ unsigned char pad_00[68];
		/* 0x44 */ AtokState state;
		/* 0x60 */ unsigned char pad_60[256 - 68 - sizeof(AtokState)];
		/* 0x100 */ AtokArgs args;
	} body;
	struct {  /* ATOK_FN_KANAMODE */
		/* 0x00 */ char pad_00[256];
		/* 0x100 */ short mode;
	} kana;
} g_atokMsg;

static unsigned char g_candLenSrc[FEPLIST_MAX_CANDS];
static unsigned char g_candExtra[FEPLIST_MAX_CANDS];
static short g_candTextBuf[1450];
static int g_candLenOut[FEPLIST_MAX_CANDS];
static short *g_candPtrOut[FEPLIST_MAX_CANDS];

const char szAtokEnginePath[] = "/usr/lib/locale/ja/atokserver/";
const char szAtokUsersBasePath[] = "/var/locale/ja/atokserver/users/";

void *atok_handle = 0;
void *conv_handle = 0;
int (*pAtokEngineAttach)(void *, void *);
int (*pAtokEngineDettach)(void);
AtokHandle (*pAtokCreateSession)(void *);
void (*pAtokDestroySession)(AtokHandle);
int (*pAtokCommunicate)(int code, AtokHandle h, void *msg);
void *psjis2ucs;
void *pucs2sjis;
void *peuc2ucs;
void *pucs2euc;

/* Loads the code converter and engine modules and resolves their
 * symbols. */
static int atok_connect(void)
{
	char path[4416];

	strcpy(path, szAtokEnginePath);
	strcat(path, "atokcodeconv.so");
	conv_handle = dlopen(path, RTLD_LAZY);
	if (conv_handle == 0)
		return 0;
	psjis2ucs = dlsym(conv_handle, "sjis2ucs");
	pucs2sjis = dlsym(conv_handle, "ucs2sjis");
	peuc2ucs = dlsym(conv_handle, "euc2ucs");
	pucs2euc = dlsym(conv_handle, "ucs2euc");
	if (psjis2ucs == 0 || pucs2sjis == 0 || peuc2ucs == 0 || pucs2euc == 0) {
		dlclose(conv_handle);
		conv_handle = 0;
		return 0;
	}

	strcpy(path, szAtokEnginePath);
	strcat(path, "atok12engine.so");
	atok_handle = dlopen(path, RTLD_LAZY);
	if (atok_handle == 0) {
		dlclose(conv_handle);
		conv_handle = 0;
		return 0;
	}
	pAtokEngineAttach = dlsym(atok_handle, "AtokEngineAttach");
	pAtokEngineDettach = dlsym(atok_handle, "AtokEngineDettach");
	pAtokCreateSession = dlsym(atok_handle, "AtokCreateSession");
	pAtokDestroySession = dlsym(atok_handle, "AtokDestroySession");
	pAtokCommunicate = dlsym(atok_handle, "AtokCommunicate");
	if (pAtokEngineAttach == 0 || pAtokEngineDettach == 0 || pAtokCreateSession == 0 || pAtokDestroySession == 0
	    || pAtokCommunicate == 0) {
		dlclose(atok_handle);
		atok_handle = 0;
		dlclose(conv_handle);
		conv_handle = 0;
		return 0;
	}
	return pAtokEngineAttach(psjis2ucs, pucs2sjis);
}

/* Reads at most maxlen characters from the cursor *pp and parses them as
 * hex. Returns 0xFFFF if the cursor is null or at the end of the string. */
static int unicode_readhex(unsigned char **pp, int maxlen)
{
	unsigned char *p;
	int i;
	int val;

	p = *pp;
	if (p == 0 || *p == 0)
		return 0xffff;
	{
		char buf[maxlen + 1];

		i = 0;
		while (i < maxlen && *p != 0)
			buf[i++] = *p++;
		buf[i] = 0;
		sscanf(buf, "%x", &val);
	}
	*pp = p;
	return val;
}

/* Key map: for each group the range [first, end) of its entries, then the entries, each
 * four key codes (ATOK_KEY_NONE when unused) and the engine function they call. */
#define ATOK_KEYMAP_GROUPS 16
#define ATOK_KEYMAP_ENTRIES 800
#define ATOK_KEYMAP_ENTRY 5  /* shorts per entry */

/* Parses a key map from 4-digit hex fields. Returns the number of entries. */
static int unicode_parsetable(unsigned char *s, unsigned short *keyIndex, unsigned short *keyData)
{
	unsigned int i;
	unsigned short *d;

	if (s == 0)
		return 0;

	i = 0;
	d = keyIndex;
	do {
		if (*s == 0)
			return 0;
		d[0] = unicode_readhex(&s, 4);
		d[1] = unicode_readhex(&s, 4);
		d += 2;
		i++;
	} while (i < ATOK_KEYMAP_GROUPS);

	i = 0;
	d = keyData;
	do {
		if (*s == 0)
			break;
		d[0] = unicode_readhex(&s, 4);
		d[1] = unicode_readhex(&s, 4);
		d[2] = unicode_readhex(&s, 4);
		d[3] = unicode_readhex(&s, 4);
		d[4] = unicode_readhex(&s, 4);
		d += ATOK_KEYMAP_ENTRY;
		i++;
	} while (i < ATOK_KEYMAP_ENTRIES);

	return i;
}

#define ATOK_ROMA_CHARS 96  /* ASCII 0x20..0x7F */

/* Romaji table: entries sorted by their romaji, each a romaji sequence and the kana it gives,
 * both in text. The meaning of unk_04 is known only to the engine. */
struct AtokRomaTable {
	/* 0x0000 */ int count;
	/* 0x0004 */ int unk_04;
	/* 0x0008 */ int index[ATOK_ROMA_CHARS];  /* per character: first entry << 16 | entries starting with it */
	/* 0x0188 */ struct {
		unsigned short offset;    /* into text */
		unsigned char romajiLen;
		unsigned char kanaLen;    /* UCS-2 characters after the romaji */
	} ent[550];
	/* 0x0A20 */ unsigned short text[3300];
}; /* size = 0x23E8 */

/* Parses a romaji table from hex fields. Returns the number of entries. */
static int unicode_parseblob(unsigned char *s, struct AtokRomaTable *t)
{
	unsigned int i;
	unsigned int n;

	if (s == 0 || t == 0)
		return 0;

	t->count = unicode_readhex(&s, 8);
	t->unk_04 = unicode_readhex(&s, 8);

	i = 0;
	do {
		t->index[i] = unicode_readhex(&s, 8);
		i++;
	} while (i < ATOK_ROMA_CHARS);

	i = 0;
	n = t->count;
	if (n != 0) {
		do {
			t->ent[i].offset = unicode_readhex(&s, 4);
			t->ent[i].romajiLen = unicode_readhex(&s, 2);
			t->ent[i].kanaLen = unicode_readhex(&s, 2);
			i++;
		} while (i < n);
	}

	n = t->ent[i - 1].offset + t->ent[i - 1].romajiLen + t->ent[i - 1].kanaLen;
	if (n != 0) {
		i = 0;
		do {
			t->text[i] = unicode_readhex(&s, 4);
			i++;
		} while (i < n);
	}

	return t->count;
}

/* Key and romaji conversion tables of the two engines, serialized as hex strings. */
unsigned char atok12n_key[] = {
#include "../assets/ime/atok12n_key.inc"
};
unsigned char atok12n_roma[] = {
#include "../assets/ime/atok12n_roma.inc"
};
unsigned char ps2ime_key[] = {
#include "../assets/ime/ps2ime_key.inc"
};
unsigned char ps2ime_roma[] = {
#include "../assets/ime/ps2ime_roma.inc"
};

/* Engine configuration given to pAtokCreateSession. The engine is a separate
 * library, so most fields are known only by the defaults atok_bind writes; the
 * fields it does not set keep the 0xFF of its fill. */
struct AOP12Conf {
	/* 0x000 */ short unk_00;
	/* 0x002 */ short pad_02[3];
	/* 0x008 */ int unk_08;
	/* 0x00C */ unsigned short *userName;  /* wide */
	/* 0x010 */ int unk_10;
	/* 0x014 */ int pad_14[3];
	/* 0x020 */ unsigned char unk_20[20];
	/* 0x034 */ short speed;
	/* 0x036 */ short unk_36;
	/* 0x038 */ unsigned char unk_38[4];
	/* 0x03C */ int pad_3C;
	/* 0x040 */ short unk_40[74];
	/* 0x0D4 */ char pad_D4[44];
	/* 0x100 */ unsigned short *dicNames[7][16];  /* paths of the dictionaries, by group */
	/* 0x2C0 */ unsigned char unk_2C0[3][16];
	/* 0x2F0 */ unsigned char pad_2F0[32];
	/* 0x310 */ short unk_310[3];
	/* 0x316 */ char pad_316[26];
	/* 0x330 */ unsigned char dicAttr[7][16];  /* one byte per dictionary slot of dicNames */
	/* 0x3A0 */ char pad_3A0[96];
}; /* size = 0x400 */

#define AOP12_OPT_PS2IME_TABLES 38  /* unk_40 entry: 1 with the ps2ime key map and romaji table */

struct AOP12Conf stAOP12_conf;
unsigned short stAOP12_keyindex[ATOK_KEYMAP_GROUPS * 2];
unsigned short stAOP12_keydata[ATOK_KEYMAP_ENTRIES * ATOK_KEYMAP_ENTRY];
struct AtokRomaTable stAOP12_romainfo;
char szUserName[4095];
unsigned short wzUserName[4095];
char szAtokDicPath[4095];
char szUsrDicName1[4095];
char szUsrDicName2[4095];
char szUsrDicName3[4095];
char szUsrDicName4[4095];
char szSystemDicName1[4095];
char szSystemDicName2[4095];
char szSystemDicName3[4095];
char szSystemDicName4[4095];
char szSystemDicName5[4095];
unsigned short szDummyName[1] = { 0 };

/* Fills the engine configuration stAOP12_conf: wide user name, user and
 * system dictionary paths, key map and romaji table. mode selects the tables
 * (0 = ps2ime, else atok12n); a positive speed is clamped to 30..100. */
static int atok_bind(int mode, int speed)
{
	struct passwd *pw;
	struct passwd pwbuf; /* unused, but part of the layout */
	char buf[1024];  /* unused, but part of the layout */
	int i;

	pw = getpwuid(getuid());
	printf(" <UserName=%s>\n", pw->pw_name);
	strcpy(szUserName, pw->pw_name);
	for (i = 0;; i++) {
		wzUserName[i] = szUserName[i];
		if (szUserName[i] == 0)
			break;
	}
	strcpy(szAtokDicPath, szAtokUsersBasePath);
	strcat(szAtokDicPath, szUserName);
	strcat(szAtokDicPath, "/");

	memset(&stAOP12_conf, 0xff, sizeof(stAOP12_conf));
	stAOP12_conf.unk_08 = 0;
	stAOP12_conf.userName = wzUserName;
	stAOP12_conf.unk_10 = 0;
	stAOP12_conf.unk_00 = 2;
	stAOP12_conf.unk_40[20] = 0;
	stAOP12_conf.unk_20[0] = 0;
	stAOP12_conf.unk_20[1] = 1;
	stAOP12_conf.unk_20[2] = 0;
	stAOP12_conf.unk_20[3] = 15;
	stAOP12_conf.unk_20[4] = 0;
	stAOP12_conf.unk_20[5] = 2;
	stAOP12_conf.unk_20[12] = 1;
	stAOP12_conf.unk_20[14] = 0;
	stAOP12_conf.unk_20[15] = 7;
	stAOP12_conf.unk_20[16] = 7;
	stAOP12_conf.unk_20[18] = 31;
	stAOP12_conf.unk_20[19] = 1;
	stAOP12_conf.unk_36 = 2;
	stAOP12_conf.unk_38[2] = 0;
	stAOP12_conf.unk_38[3] = 7;
	stAOP12_conf.unk_40[0] = 15;
	stAOP12_conf.unk_40[2] = 0;
	stAOP12_conf.unk_40[3] = 0;
	stAOP12_conf.unk_40[4] = 0;
	stAOP12_conf.unk_40[5] = 13;
	stAOP12_conf.unk_40[6] = 0;
	stAOP12_conf.unk_40[7] = 15;
	stAOP12_conf.unk_40[8] = 1;
	stAOP12_conf.unk_40[9] = 0;
	stAOP12_conf.unk_40[10] = 1;
	stAOP12_conf.unk_40[18] = 0;
	stAOP12_conf.unk_40[21] = 0;
	stAOP12_conf.unk_40[34] = 1;
	stAOP12_conf.unk_40[40] = 1;
	stAOP12_conf.unk_40[44] = 1;
	stAOP12_conf.unk_40[45] = 0;
	stAOP12_conf.unk_40[46] = 0;
	stAOP12_conf.unk_40[48] = 0;
	stAOP12_conf.unk_40[49] = 0;
	stAOP12_conf.unk_40[50] = 1;
	stAOP12_conf.unk_40[51] = 1;
	stAOP12_conf.unk_40[56] = 0;
	stAOP12_conf.unk_40[57] = 0;
	stAOP12_conf.unk_40[58] = 0;
	stAOP12_conf.unk_40[59] = 0;
	stAOP12_conf.unk_40[60] = 19;
	stAOP12_conf.unk_40[61] = 0;
	stAOP12_conf.unk_40[64] = 1;
	stAOP12_conf.unk_40[65] = 0;
	stAOP12_conf.unk_40[66] = 1;
	stAOP12_conf.unk_40[67] = 2;
	stAOP12_conf.unk_40[70] = 0;
	stAOP12_conf.unk_40[71] = 0;
	stAOP12_conf.unk_40[72] = 0;
	stAOP12_conf.unk_40[73] = 0;
	if (speed > 0) {
		if (speed < 30)
			speed = 30;
		if (speed > 100)
			speed = 100;
		stAOP12_conf.speed = speed;
	}

	strcpy(szUsrDicName1, szAtokDicPath);
	strcpy(szUsrDicName2, szUsrDicName1);
	strcpy(szUsrDicName3, szUsrDicName1);
	strcpy(szUsrDicName4, szUsrDicName1);
	strcpy(szSystemDicName1, szUsrDicName1);
	strcpy(szSystemDicName2, szUsrDicName1);
	strcpy(szSystemDicName3, szUsrDicName1);
	strcpy(szSystemDicName4, szUsrDicName1);
	strcpy(szSystemDicName5, szUsrDicName1);
	strcat(szUsrDicName1, "atok12u1.dic");
	strcat(szUsrDicName2, "atok12u2.dic");
	strcat(szUsrDicName3, "atok12u3.dic");
	strcat(szUsrDicName4, "atok12u4.dic");
	strcat(szSystemDicName1, "atok12.dic");
	strcat(szSystemDicName2, "atok12tk.dic");
	strcat(szSystemDicName3, "atok12y7.dic");
	strcat(szSystemDicName4, "facemi12.dic");
	strcat(szSystemDicName5, "atok12yc.dic");

	stAOP12_conf.unk_310[1] = 0;
	stAOP12_conf.unk_310[2] = 0;
	stAOP12_conf.unk_310[0] = 0;
	for (i = 0; i < 10; i++) {
		stAOP12_conf.dicNames[0][i] = szDummyName;
		stAOP12_conf.dicNames[1][i] = szDummyName;
		stAOP12_conf.dicNames[2][i] = szDummyName;
		stAOP12_conf.dicNames[3][i] = szDummyName;
		stAOP12_conf.dicNames[4][i] = szDummyName;
		stAOP12_conf.dicNames[5][i] = szDummyName;
		stAOP12_conf.dicNames[6][i] = szDummyName;
		stAOP12_conf.unk_2C0[0][i] = 1;
		stAOP12_conf.unk_2C0[1][i] = 1;
		stAOP12_conf.unk_2C0[2][i] = 2;
		stAOP12_conf.dicAttr[0][i] = 3;
		stAOP12_conf.dicAttr[1][i] = 1;
		stAOP12_conf.dicAttr[2][i] = 1;
		stAOP12_conf.dicAttr[3][i] = 1;
		stAOP12_conf.dicAttr[4][i] = 1;
		stAOP12_conf.dicAttr[5][i] = 1;
		stAOP12_conf.dicAttr[6][i] = 3;
	}
	stAOP12_conf.dicNames[1][0] = (unsigned short *)szUsrDicName1;
	stAOP12_conf.dicNames[1][1] = (unsigned short *)szUsrDicName2;
	stAOP12_conf.dicNames[1][2] = (unsigned short *)szUsrDicName3;
	stAOP12_conf.dicNames[1][3] = (unsigned short *)szUsrDicName4;
	stAOP12_conf.dicNames[2][0] = (unsigned short *)szSystemDicName1;
	stAOP12_conf.dicNames[2][1] = (unsigned short *)szSystemDicName2;
	stAOP12_conf.dicNames[2][2] = (unsigned short *)szSystemDicName3;
	stAOP12_conf.dicNames[2][3] = (unsigned short *)szSystemDicName4;
	stAOP12_conf.dicNames[3][2] = (unsigned short *)szSystemDicName5;

	if (mode == 0) {
		stAOP12_conf.unk_40[AOP12_OPT_PS2IME_TABLES] = 1;
		memset(stAOP12_keydata, 0, sizeof(stAOP12_keydata));
		unicode_parsetable(ps2ime_key, stAOP12_keyindex, stAOP12_keydata);
		memset(&stAOP12_romainfo, 0, sizeof(stAOP12_romainfo));
		unicode_parseblob(ps2ime_roma, &stAOP12_romainfo);
	} else {
		stAOP12_conf.unk_40[AOP12_OPT_PS2IME_TABLES] = 0;
		memset(stAOP12_keydata, 0, sizeof(stAOP12_keydata));
		unicode_parsetable(atok12n_key, stAOP12_keyindex, stAOP12_keydata);
		memset(&stAOP12_romainfo, 0, sizeof(stAOP12_romainfo));
		unicode_parseblob(atok12n_roma, &stAOP12_romainfo);
	}
	return 1;
}

/* Message of ATOK_FN_TABLE; the same local is reused for both tables, so
 * fields not rewritten keep the first call's values. */
typedef struct {
	/* 0x000 */ unsigned char pad_000[256];
	/* 0x100 */ unsigned short type;
	/* 0x102 */ unsigned short table;  /* ATOK_TABLE_* */
	/* 0x104 */ unsigned short indexCount;
	/* 0x106 */ unsigned short dataCount;
	/* 0x108 */ unsigned char pad_108[24];
	/* 0x120 */ void *p[16];  /* the parts of the table */
} AtokOpenMsg;

#define ATOK_TABLE_KEYMAP 0
#define ATOK_TABLE_ROMAJI 2

/* The message buffer after a request, as atok_cmmu reads it. The engine is a separate
 * library: unk_120 and unk_124 are known only by the store made on them here. */
typedef struct {
	/* 0x00 */ unsigned short type;  /* ATOK_EV_KEY, 17: answered with request 294 */
	/* 0x02 */ unsigned char pad_02[10];
	/* 0x0C */ unsigned short keyCode;  /* ATOK_EV_KEY: a key the engine gives back */
	/* 0x0E */ unsigned char candAction;  /* 128, 144: the current candidate moved */
	/* 0x0F */ unsigned char pad_0F[3];
	/* 0x12 */ unsigned short ucs2;  /* the character of an ATOK_KEY_UCS2 key */
	/* 0x14 */ unsigned short candCount;
	/* 0x16 */ unsigned short candIndex;
	/* 0x18 */ unsigned char pad_18[40];
	/* 0x40 */ unsigned short update;  /* 0 = nothing to do */
	/* 0x42 */ unsigned short flags;  /* ATOK_EV_* */
	/* 0x44 */ unsigned short preeditLen;
	/* 0x46 */ unsigned char pad_46[8];
	/* 0x4E */ unsigned short commitLen;
	/* 0x50 */ unsigned char pad_50[48];
	/* 0x80 */ unsigned short *preedit;  /* preedit characters */
	/* 0x84 */ unsigned short *preeditAttr;  /* preedit attributes */
	/* 0x88 */ unsigned char pad_88[16];
	/* 0x98 */ unsigned short *commit;  /* committed text */
	/* 0x9C */ unsigned char pad_9C[132];
	/* 0x120 */ int unk_120;  /* cleared for request 294 */
	/* 0x124 */ int unk_124;
} AtokEvent;

#define ATOK_EV_KEY 1  /* AtokEvent::type: a key the engine gives back */

/* AtokEvent::flags. */
#define ATOK_EV_PREEDIT 0x0001    /* the preedit changed */
#define ATOK_EV_COMMIT 0x0010     /* text was committed */
#define ATOK_EV_CANDLIST 0x5000   /* a new candidate list (either bit) */
#define ATOK_EV_CANDCLOSE 0x2000  /* the candidate list is closed */

/* Fetches the candidate list from the engine into the g_cand* tables and
 * hands it to feplist, or closes or moves the list. */
__inline__ void atok_setcandlist(AtokHandle h, AtokEvent *info)
{
	unsigned short flags = info->flags;

	if (flags & ATOK_EV_CANDLIST) {
		AtokArgs *args = &g_atokMsg.body.args;
		int i, off;

		feplist_open();

		args->param = 0xffff;
		args->textPtr = g_candTextBuf;
		args->lenSrcPtr = g_candLenSrc;
		args->extraPtr = g_candExtra;
		pAtokCommunicate(ATOK_FN_CANDLIST, h, g_atokMsg.raw);

		off = 0;
		for (i = 0; i < g_atokMsg.body.args.count; i++) {
			g_candLenOut[i] = g_candLenSrc[i];
			g_candPtrOut[i] = g_candTextBuf + off;
			off += g_candLenSrc[i];
		}
		feplist_setstring(info->candIndex, info->candCount, g_candLenOut, g_candPtrOut);
	} else if (flags & ATOK_EV_CANDCLOSE) {
		feplist_close();
	} else {
		feplist_setcurrent(info->candIndex, info->candCount);
	}
}

/* Sends request code and handles the result: a key given back, the committed text, the
 * preedit, the candidate list and the input mode. Returns 1 if the engine updated its state. */
int atok_cmmu(AtokHandle h, int code, AtokEvent *msg)
{
	unsigned int type;
	unsigned short flags;

	if (!pAtokCommunicate(code & 0xffff, h, msg))
		return 0;

	type = msg->type;
	switch (type) {
	case 0x8540:  /* nothing to do */
		break;
	case 0x100:  /* nothing to do for these */
	case 0x9000:
	case 0xa000:
	case 0xb000:
		break;
	case 17:
		msg->unk_120 = 0;
		msg->unk_124 = 0;
		pAtokCommunicate(294, h, msg);
		break;
	case ATOK_EV_KEY:
		if (msg->keyCode != ATOK_KEY_UCS2)
			fepmain_recvkey(msg->keyCode);
		else
			fepmain_recvucs2(msg->ucs2);
		break;
	}

	if (msg->update == 0)
		return 0;

	if (msg->flags & ATOK_EV_COMMIT)
		fepmain_setcommit(msg->commitLen, msg->commit);
	if (msg->flags & ATOK_EV_PREEDIT)
		fepmain_setpreedit(msg->preeditLen, msg->preedit, msg->preeditAttr);

	flags = msg->flags;
	if ((flags & (ATOK_EV_CANDLIST | ATOK_EV_CANDCLOSE)) || msg->candAction == 128 || msg->candAction == 144)
		atok_setcandlist(h, msg);

	atok_havepreedit = g_atokMsg.body.state.preeditLen != 0;
	atok_preeditcurpos = g_atokMsg.body.state.cursorPos;

	if (msg->update == 0)
		return 0;

	switch (g_atokMsg.body.state.inputMode) {
	case 0:
		atok_halfchar_flag = 1;
		fepbar_disp_mode(FEPBAR_MODE_DIRECT);
		return 1;
	case 2:
		atok_halfchar_flag = 1;
		fepbar_disp_mode(FEPBAR_MODE_DIRECT);
		return 1;
	case 1:
		atok_halfchar_flag = 0;
		if (g_atokMsg.body.state.modeFlags & ATOK_MODE_HIRAGANA) {
			if (g_atokMsg.body.state.modeFlags & ATOK_MODE_FIXED)
				fepbar_disp_mode(FEPBAR_MODE_FIXED + FEPBAR_MODE_HIRAGANA);
			else
				fepbar_disp_mode(FEPBAR_MODE_HIRAGANA);
		}

		if (g_atokMsg.body.state.modeFlags & ATOK_MODE_KATAKANA) {
			if (g_atokMsg.body.state.modeFlags & ATOK_MODE_HALF) {
				if (g_atokMsg.body.state.modeFlags & ATOK_MODE_FIXED)
					fepbar_disp_mode(FEPBAR_MODE_FIXED + FEPBAR_MODE_HALF_KATAKANA);
				else
					fepbar_disp_mode(FEPBAR_MODE_HALF_KATAKANA);
			} else {
				if (g_atokMsg.body.state.modeFlags & ATOK_MODE_FIXED)
					fepbar_disp_mode(FEPBAR_MODE_FIXED + FEPBAR_MODE_KATAKANA);
				else
					fepbar_disp_mode(FEPBAR_MODE_KATAKANA);
			}
		}

		if (g_atokMsg.body.state.modeFlags & ATOK_MODE_ALNUM) {
			if (g_atokMsg.body.state.modeFlags & ATOK_MODE_HALF) {
				if (g_atokMsg.body.state.modeFlags & ATOK_MODE_FIXED)
					fepbar_disp_mode(FEPBAR_MODE_FIXED + FEPBAR_MODE_HALF_ALNUM);
				else
					fepbar_disp_mode(FEPBAR_MODE_HALF_ALNUM);
			} else {
				if (g_atokMsg.body.state.modeFlags & ATOK_MODE_FIXED)
					fepbar_disp_mode(FEPBAR_MODE_FIXED + FEPBAR_MODE_ALNUM);
				else
					fepbar_disp_mode(FEPBAR_MODE_ALNUM);
			}
		}
		break;
	default:
		atok_halfchar_flag = 1;
		fepbar_disp_mode(FEPBAR_MODE_DIRECT);
		break;
	}
	return 1;
}

int atok_sendmsg(int type, int code)
{
	unsigned short c = (unsigned short)code;
	AtokHandle h = g_atokHandle;

	if (!h)
		return 0;

	switch (type) {
	case ATOK_SEND_KEY:
		g_atokMsg.key.code = c;
		g_atokMsg.key.arg = 0;
		atok_cmmu(h, ATOK_FN_KEY, g_atokMsg.raw);
		break;
	case ATOK_SEND_UCS2:
		g_atokMsg.key.code = ATOK_KEY_UCS2;
		g_atokMsg.key.arg = c;
		atok_cmmu(h, ATOK_FN_KEY, g_atokMsg.raw);
		break;
	case ATOK_SEND_CLEAR:
		atok_sendmsg(ATOK_SEND_KEY, ATOK_KEY_NONE);
		while (atok_havepreedit) {
			g_atokMsg.key.code = FEP_KEY_ESCAPE;
			g_atokMsg.key.arg = 0;
			atok_cmmu(h, ATOK_FN_KEY, g_atokMsg.raw);
		}
		atok_sendmsg(ATOK_SEND_KEY, ATOK_KEY_NONE);
		break;
	case ATOK_SEND_SELECT:
		atok_sendmsg(ATOK_SEND_KEY, ATOK_KEY_NONE);
		g_atokMsg.body.args.param = c;
		atok_cmmu(h, ATOK_FN_CANDLIST, g_atokMsg.raw);
		g_atokMsg.key.code = FEP_KEY_KEYPAD | FEP_KEY_ESCAPE;
		g_atokMsg.key.arg = 0;
		atok_cmmu(h, ATOK_FN_KEY, g_atokMsg.raw);
		atok_sendmsg(ATOK_SEND_KEY, ATOK_KEY_NONE);
		break;
	default:
		break;
	}
	return 1;
}

/* mode 1 turns the conversion on, 0 off, 2 toggles it; then sub selects a submode
 * (ict_conv_table), 0 for half-width direct input. A negative sub skips the submode. */
int atok_set_inputmode(int mode, int sub)
{
	AtokHandle h = g_atokHandle;
	int halfchar;

	if (!h)
		return 0;

	atok_sendmsg(ATOK_SEND_KEY, ATOK_KEY_NONE);

	if (!g_atokModeActive) {
		if (mode > 0) {
			atok_cmmu(h, ATOK_FN_ON, g_atokMsg.raw);
			g_atokModeActive = 1;
		}
	} else {
		if (mode == 0 || mode == 2) {
			atok_cmmu(h, ATOK_FN_OFF, g_atokMsg.raw);
			g_atokModeActive = 0;
		}
	}

	atok_sendmsg(ATOK_SEND_KEY, ATOK_KEY_NONE);

	if (sub < 0) {
		int inactive = !g_atokModeActive;
		atok_halfchar_flag = inactive;
		if (inactive)
			fepbar_disp_mode(FEPBAR_MODE_DIRECT);
		return -1;
	}

	if (sub == 0) {
		g_atokMsg.body.args.param = 2;
		atok_cmmu(h, ATOK_FN_INPUTMODE, g_atokMsg.raw);
	} else {
		g_atokMsg.body.args.param = (unsigned short)sub;
		atok_cmmu(h, ATOK_FN_SUBMODE, g_atokMsg.raw);
		g_atokMsg.body.args.param = 1;
		atok_cmmu(h, ATOK_FN_INPUTMODE, g_atokMsg.raw);
	}

	atok_sendmsg(ATOK_SEND_KEY, ATOK_KEY_NONE);

	halfchar = 0;
	if (sub == 0 || g_atokModeActive == 0)
		halfchar = 1;
	atok_halfchar_flag = halfchar;
	if (halfchar)
		fepbar_disp_mode(FEPBAR_MODE_DIRECT);
	return 1;
}

__inline__ int atok_set_kanamode(int mode)
{
	AtokHandle h = g_atokHandle;
	if (!h)
		return 0;
	atok_sendmsg(ATOK_SEND_KEY, ATOK_KEY_NONE);
	g_atokMsg.kana.mode = (short)mode;
	atok_cmmu(h, ATOK_FN_KANAMODE, &g_atokMsg.kana);
	atok_sendmsg(ATOK_SEND_KEY, ATOK_KEY_NONE);
	return 1;
}

/* Creates the engine session with the atok_bind configuration and sends it
 * the key map and the romaji table. */
int atok_open(void)
{
	AtokOpenMsg msg;
	void *handle;
	void *h;
	unsigned short empty[2];

	empty[0] = 0;
	handle = pAtokCreateSession(&stAOP12_conf);
	if (!handle) {
		h = 0;
	} else {
		msg.indexCount = ATOK_KEYMAP_GROUPS;
		msg.dataCount = ATOK_KEYMAP_ENTRIES;
		msg.type = 0;
		msg.table = ATOK_TABLE_KEYMAP;
		msg.p[0] = stAOP12_keyindex;
		msg.p[1] = stAOP12_keydata;
		pAtokCommunicate(ATOK_FN_TABLE, handle, &msg);

		msg.type = 0;
		msg.table = ATOK_TABLE_ROMAJI;
		msg.p[0] = &stAOP12_romainfo.count;
		msg.p[1] = &stAOP12_romainfo.unk_04;
		msg.p[2] = stAOP12_romainfo.index;
		msg.p[3] = stAOP12_romainfo.ent;
		msg.p[4] = stAOP12_romainfo.text;
		pAtokCommunicate(ATOK_FN_TABLE, handle, &msg);
		h = handle;
	}
	g_atokHandle = h;
	if (g_atokHandle) {
		atok_preeditcurpos = 0;
		atok_havepreedit = 0;
		fepmain_setpreedit(0, empty, empty);
		atok_set_inputmode(1, 1);
		atok_set_kanamode(0);
		return 1;
	}
	return 0;
}

__inline__ int atok_init(int mode, int speed)
{
	atok_havepreedit = 0;
	atok_preeditcurpos = 0;
	atok_halfchar_flag = 0;
	g_atokHandle = 0;
	{
		int inited = g_atokInited;
		g_atokModeActive = 0;
		if (inited)
			goto success;
	}
	if (atok_connect()) {
		g_atokInited = 1;
		atok_bind(mode, speed);
		goto success;
	}
	return 0;
success:
	return 1;
}

__inline__ void atok_close(void)
{
	if (g_atokHandle) {
		pAtokDestroySession(g_atokHandle);
		g_atokHandle = 0;
	}
}

__inline__ void atok_shutdown(void)
{
	atok_close();
	if (g_atokInited) {
		if (conv_handle) {
			dlclose(conv_handle);
			conv_handle = 0;
		}
		if (atok_handle) {
			pAtokEngineDettach();
			dlclose(atok_handle);
			atok_handle = 0;
		}
		g_atokInited = 0;
	}
}
