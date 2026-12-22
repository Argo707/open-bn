/*
 * The bit reader of the demultiplexer: reads and skips bits of a program stream that wraps around a ring buffer.
 */

#include "sysbit.h"

static void advance(SysBit *s, int bits);

void _sysbitInit(SysBit *s, unsigned char *start, unsigned char *base, int size)
{
	s->window = 0;
	s->start = start;
	s->next = start;
	s->bits = 0;
	s->position = 0;
	s->base = base;
	s->end = base + size;
	s->size = size;
	advance(s, 0);
}

unsigned int _sysbitNext(SysBit *s, int bits)
{
	return s->window >> (64 - bits);
}

static void advance(SysBit *s, int bits)
{
	s->window <<= bits;
	s->bits -= bits;
	while (s->bits <= 56) {
		s->window |= (unsigned long long)*s->next++ << (56 - s->bits);
		if (s->next >= s->end)
			s->next = s->base;
		s->bits += 8;
	}
	s->position += bits;
}

unsigned int _sysbitGet(SysBit *s, int bits)
{
	unsigned int value = _sysbitNext(s, bits);

	advance(s, bits);
	return value;
}

unsigned int _sysbitMarker(SysBit *s)
{
	unsigned int marker = _sysbitNext(s, 1);

	advance(s, 1);
	return marker;
}

void _sysbitJump(SysBit *s, int bytes)
{
	s->window = 0;
	s->bits = 0;
	s->position += bytes * 8;
	s->next = s->start + (s->position >> 3);
	if (s->next >= s->end)
		s->next -= s->size;
	advance(s, 0);
}

unsigned char *_sysbitPtr(SysBit *s, int bit)
{
	unsigned char *p = s->start + (bit >> 3);

	if (p >= s->end)
		p -= s->size;
	return p;
}
