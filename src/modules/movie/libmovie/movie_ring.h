/*
 * The parts of a ring buffer: the bytes to read or write next, which may wrap around its end.
 */

#ifndef MOVIE_RING_H
#define MOVIE_RING_H

/* Bytes of a ring: firstSize up to its end at most, then secondSize from its start. */
typedef struct {
	unsigned char *first, *second;
	int firstSize, secondSize;
} RingSpan;

#define RING_SPAN_SIZE(span) ((span)->firstSize + (span)->secondSize)

void ringMakeSpan(RingSpan *span, unsigned char *ring, int ringSize, unsigned char *start, int size);
int ringCopyData(const RingSpan *to, const unsigned char *data, int size);
int ringCopySpan(const RingSpan *to, const RingSpan *from);

#endif
