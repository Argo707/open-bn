/*
 * The bit reader of the demultiplexer, over a ring buffer of the program stream.
 */

#ifndef MPEG_SYSBIT_H
#define MPEG_SYSBIT_H

/* The next bit of the program stream is at the top of the 64-bit window. */
typedef struct {
	unsigned long long window;
	unsigned char *start; /* the first byte read */
	unsigned char *next;  /* the next byte to load into the window */
	unsigned int bits;    /* the bits loaded into the window */
	unsigned long long position; /* bits consumed since start */
	unsigned char *base;  /* the ring buffer */
	unsigned char *end;
	int size;
} SysBit;

void _sysbitInit(SysBit *s, unsigned char *start, unsigned char *base, int size);
unsigned int _sysbitNext(SysBit *s, int bits);
unsigned int _sysbitGet(SysBit *s, int bits);
unsigned int _sysbitMarker(SysBit *s);
void _sysbitJump(SysBit *s, int bytes);
unsigned char *_sysbitPtr(SysBit *s, int bit);

#endif
