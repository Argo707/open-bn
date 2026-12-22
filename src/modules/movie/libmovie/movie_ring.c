/*
 * The parts of a ring buffer (movie_ring.h).
 */

#include "movie_ring.h"
#include <string.h>

/* Makes the span of the size bytes from start on, which may be past the end of the ring. */
void ringMakeSpan(RingSpan *span, unsigned char *ring, int ringSize, unsigned char *start, int size)
{
	int left;

	if (start >= ring + ringSize)
		start -= ringSize;
	left = ring + ringSize - start;
	span->first = start;
	span->firstSize = size < left ? size : left;
	span->second = ring;
	span->secondSize = size - span->firstSize;
}

/* Copies size bytes at offset in the span, which has room for them. */
static void copyAt(const RingSpan *to, int offset, const unsigned char *data, int size)
{
	int left = to->firstSize - offset;

	if (left > 0) {
		int n = size < left ? size : left;
		memcpy(to->first + offset, data, n);
		data += n;
		offset += n;
		size -= n;
	}
	if (size > 0)
		memcpy(to->second + offset - to->firstSize, data, size);
}

/* The copies return the bytes copied: all of them, or 0 when they do not fit. */
int ringCopyData(const RingSpan *to, const unsigned char *data, int size)
{
	if (size > RING_SPAN_SIZE(to))
		return 0;
	copyAt(to, 0, data, size);
	return size;
}

int ringCopySpan(const RingSpan *to, const RingSpan *from)
{
	if (RING_SPAN_SIZE(from) > RING_SPAN_SIZE(to))
		return 0;
	copyAt(to, 0, from->first, from->firstSize);
	copyAt(to, from->firstSize, from->second, from->secondSize);
	return RING_SPAN_SIZE(from);
}
