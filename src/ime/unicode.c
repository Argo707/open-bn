/*
 * IME charset conversions (EUC-JP, UCS2, UTF8, SJIS) through cached iconv
 * handles; the result is allocated with TextIM_arg.alloc.
 */

#include <iconv.h>
#include <string.h>

#include "lib/ccc.h"

#include "textim_debug.h"
#include "textim_arg.h"
#include "unicode.h"

/* Cached iconv handles, by conversion; -1 means not open. g_cdUnused1 and g_cdUnused2 are
 * reset and closed, but no conversion uses them. */
static iconv_t g_cdEucToUcs2 = (iconv_t)-1, g_cdUcs2ToEuc = (iconv_t)-1, g_cdUnused1 = (iconv_t)-1,
               g_cdUnused2 = (iconv_t)-1, g_cdEucToUtf8 = (iconv_t)-1, g_cdUcs2ToUtf8 = (iconv_t)-1;

static const char g_csUcs2[] = "UCS2";
static const char g_csEucJp[] = "EUC-JP";
static const char g_csUtf8[] = "UTF8";

int unicode_strlen(unsigned short *s)
{
	int n = 0;
	if (*s != 0) {
		do {
			s++;
			n++;
		} while (*s != 0);
	}
	return n;
}

int unicode_init(void)
{
	g_cdEucToUcs2 = (iconv_t)-1;
	g_cdUcs2ToEuc = (iconv_t)-1;
	g_cdUnused1 = (iconv_t)-1;
	g_cdUnused2 = (iconv_t)-1;
	g_cdEucToUtf8 = (iconv_t)-1;
	g_cdUcs2ToUtf8 = (iconv_t)-1;
	return 1;
}

void unicode_shutdown(void)
{
	if (g_cdEucToUcs2 != (iconv_t)-1) {
		iconv_close(g_cdEucToUcs2);
		g_cdEucToUcs2 = (iconv_t)-1;
	}
	if (g_cdUcs2ToEuc != (iconv_t)-1) {
		iconv_close(g_cdUcs2ToEuc);
		g_cdUcs2ToEuc = (iconv_t)-1;
	}
	if (g_cdUnused1 != (iconv_t)-1) {
		iconv_close(g_cdUnused1);
		g_cdUnused1 = (iconv_t)-1;
	}
	if (g_cdUnused2 != (iconv_t)-1) {
		iconv_close(g_cdUnused2);
		g_cdUnused2 = (iconv_t)-1;
	}
	if (g_cdEucToUtf8 != (iconv_t)-1) {
		iconv_close(g_cdEucToUtf8);
		g_cdEucToUtf8 = (iconv_t)-1;
	}
	if (g_cdUcs2ToUtf8 != (iconv_t)-1) {
		iconv_close(g_cdUcs2ToUtf8);
		g_cdUcs2ToUtf8 = (iconv_t)-1;
	}
}

void *unicode_euc2uni(const char *in, int inlen)
{
	char buf[4096];
	char *outp;
	unsigned int outleft;
	iconv_t old;

	old = g_cdEucToUcs2;
	if (old == (iconv_t)-1) {
		g_cdEucToUcs2 = iconv_open(g_csUcs2, g_csEucJp);
		if (g_cdEucToUcs2 == old)
			return 0;
	}
	outp = buf;
	outleft = sizeof(buf) - 2;
	iconv(g_cdEucToUcs2, 0, 0, 0, 0);
	iconv(g_cdEucToUcs2, (char **)&in, (unsigned int *)&inlen, &outp, &outleft);
	*(unsigned short *)outp = 0;
	outleft = (sizeof(buf) - 2) - outleft;
	outleft += 2;
	outp = (char *)TextIM_arg.alloc(outleft);
	if (!outp)
		return 0;
	memcpy(outp, buf, outleft);
	return outp;
}

void *unicode_uni2euc(const unsigned short *in, int inlen)
{
	char buf[2048];
	unsigned int inleft;
	char *outp;
	unsigned int outleft;
	iconv_t old;

	old = g_cdUcs2ToEuc;
	if (old == (iconv_t)-1) {
		g_cdUcs2ToEuc = iconv_open(g_csEucJp, g_csUcs2);
		if (g_cdUcs2ToEuc == old)
			return 0;
	}
	inleft = inlen * 2;
	outp = buf;
	outleft = sizeof(buf) - 1;
	iconv(g_cdUcs2ToEuc, 0, 0, 0, 0);
	iconv(g_cdUcs2ToEuc, (char **)&in, &inleft, &outp, &outleft);
	*outp = 0;
	outleft = (sizeof(buf) - 1) - outleft;
	outleft += 1;
	outp = (char *)TextIM_arg.alloc(outleft);
	if (!outp)
		return 0;
	memcpy(outp, buf, outleft);
	return outp;
}

void *unicode_sjis2uni(char *s, int len)
{
	unsigned short buf[2048];
	unsigned int count;
	int c, w;
	void *dst;
	unsigned int size;

	count = 0;
	while ((c = sceCccDecodeSJIS_forceErrCode((const unsigned char **)&s, 0)) != 0 && count < 2047
	    && (w = sceCccJIStoUCS(c, 0)) != 0) {
		buf[count] = (unsigned short)w;
		count++;
	}
	buf[count] = 0;
	count++;
	size = count * 2;
	dst = TextIM_arg.alloc(size);
	if (dst == 0)
		return 0;
	memcpy(dst, buf, size);
	return dst;
}

void *unicode_euc2utf8(const char *in, int inlen)
{
	char buf[2048];
	char *outp;
	unsigned int outleft;
	iconv_t old;

	old = g_cdEucToUtf8;
	if (old == (iconv_t)-1) {
		g_cdEucToUtf8 = iconv_open(g_csUtf8, g_csEucJp);
		if (g_cdEucToUtf8 == old)
			return 0;
	}
	outp = buf;
	outleft = sizeof(buf) - 1;
	iconv(g_cdEucToUtf8, 0, 0, 0, 0);
	iconv(g_cdEucToUtf8, (char **)&in, (unsigned int *)&inlen, &outp, &outleft);
	*outp = 0;
	outleft = (sizeof(buf) - 1) - outleft;
	outp = (char *)TextIM_arg.alloc(outleft + 1);
	if (!outp)
		return 0;
	memcpy(outp, buf, outleft + 1);
	return outp;
}

void *unicode_uni2utf8(const unsigned short *in, int inbytes)
{
	char buf[2048];
	char *outp;
	unsigned int outleft;
	unsigned int size;
	iconv_t old;

	old = g_cdUcs2ToUtf8;
	if (old == (iconv_t)-1) {
		g_cdUcs2ToUtf8 = iconv_open(g_csUtf8, g_csUcs2);
		if (g_cdUcs2ToUtf8 == old)
			return 0;
	}
	outp = buf;
	outleft = sizeof(buf) - 1;
	iconv(g_cdUcs2ToUtf8, 0, 0, 0, 0);
	iconv(g_cdUcs2ToUtf8, (char **)&in, (unsigned int *)&inbytes, &outp, &outleft);
	*outp = 0;
	outleft = (sizeof(buf) - 1) - outleft;
	size = outleft + 4;
	outleft += 2;
	outp = (char *)TextIM_arg.alloc(size);
	if (!outp)
		return 0;
	memcpy(outp, buf, outleft + 2);
	return outp;
}
