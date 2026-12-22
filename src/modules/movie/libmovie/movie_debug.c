/*
 * Debug output of the player (movie_debug.h): dbgPrint writes to stdout; the other functions still
 * walk the time stamp and packet rings, but the printing of each record is compiled out.
 */

#include <stdarg.h>
#include <stdio.h>

#include "movie_data.h"
#include "movie_debug.h"

void dbgPrint(const char *format, ...)
{
	char text[1024];
	va_list ap;

	va_start(ap, format);
	vsprintf(text, format, ap);
	va_end(ap);
	printf("%s", text);
	fflush(stdout);
}

void dbgPrintTimeStampBuf(volatile TimeStamp *buf, int size, int count, int put)
{
	int start = (put - count + size) % size;
	int i;

	for (i = 0; i < count; i++)
		dbgPrintTimeStamp(&buf[(start + i + size) % size]);
}

void dbgPrintTimeStamp(volatile TimeStamp *stamp)
{}

void dbgPrintMoviePacketInfo(MoviePacketInfo *f)
{
	int start = (f->put - f->num + f->maxNum) % f->maxNum;
	int i;

	for (i = 0; i < f->tmpNum; i++)
		DPRINTF(("%d %lld\n", f->tmp[i].type, f->tmp[i].position));
	for (i = 0; i < f->num; i++)
		dbgPrintPacket(&f->packets[(start + i + f->maxNum) % f->maxNum]);
}

void dbgPrintMovieTmpPacket(MoviePacketInfo *f)
{
	int i;

	for (i = 0; i < f->tmpNum; i++)
		DPRINTF(("%d %lld\n", f->tmp[i].type, f->tmp[i].position));
}

void dbgPrintPacket(MoviePacket *packet)
{}

void dbgPrintOneMoviePacketInfo(MoviePacketInfo *f, long long serial)
{
	int start = (f->put - f->num + f->maxNum) % f->maxNum;
	int i;

	for (i = 0; i < f->num; i++) {
		MoviePacket *packet = &f->packets[(start + i + f->maxNum) % f->maxNum];
		if (packet->serial == serial)
			dbgPrintPacket(packet);
	}
}
