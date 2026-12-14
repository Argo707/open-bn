/*
 * Tests of the GS memory allocator of the texture manager (src/gfx/tm_mgr.c,
 * tm_texture.c): the blocks a small image spans, the sizes textures and
 * CLUTs are created with, and long runs of allocations of every size, where
 * no live block may overlap another and none smaller than a page may cross
 * into the next one.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "unity.h"
#include "support/testutil.h"

extern "C" {
#include "gfx/tm_int.h"
}

static void *testAlloc(unsigned int size)
{
	return malloc(size);
}

static void testFree(void *p)
{
	free(p);
}

void setUp(void)
{}

void tearDown(void)
{}

/* The last block an image covers in the page, plus one; 0 past one page or
   for a format whose blocks are laid out otherwise. */
static void test_span(void)
{
	TEST_ASSERT_EQUAL_INT(1, _tmGsSpan(1, 1, PS2_GS_PSMCT32));
	TEST_ASSERT_EQUAL_INT(1, _tmGsSpan(8, 8, PS2_GS_PSMCT32));
	TEST_ASSERT_EQUAL_INT(2, _tmGsSpan(16, 8, PS2_GS_PSMCT32));
	TEST_ASSERT_EQUAL_INT(3, _tmGsSpan(8, 16, PS2_GS_PSMCT32));
	TEST_ASSERT_EQUAL_INT(6, _tmGsSpan(24, 8, PS2_GS_PSMCT32)); /* sampled as 32x8 */
	TEST_ASSERT_EQUAL_INT(16, _tmGsSpan(32, 32, PS2_GS_PSMCT32));
	TEST_ASSERT_EQUAL_INT(32, _tmGsSpan(64, 32, PS2_GS_PSMCT32));
	TEST_ASSERT_EQUAL_INT(0, _tmGsSpan(65, 32, PS2_GS_PSMCT32));
	TEST_ASSERT_EQUAL_INT(0, _tmGsSpan(64, 33, PS2_GS_PSMCT32));
	TEST_ASSERT_EQUAL_INT(1, _tmGsSpan(16, 16, PS2_GS_PSMT8));
	TEST_ASSERT_EQUAL_INT(4, _tmGsSpan(32, 32, PS2_GS_PSMT8));
	TEST_ASSERT_EQUAL_INT(32, _tmGsSpan(128, 64, PS2_GS_PSMT8));
	TEST_ASSERT_EQUAL_INT(0, _tmGsSpan(129, 64, PS2_GS_PSMT8));
	TEST_ASSERT_EQUAL_INT(0, _tmGsSpan(128, 65, PS2_GS_PSMT8));
	TEST_ASSERT_EQUAL_INT(0, _tmGsSpan(8, 8, PS2_GS_PSMCT16));
	TEST_ASSERT_EQUAL_INT(0, _tmGsSpan(8, 8, PS2_GS_PSMT4));
}

static struct TmImage *texture(TmHandle mgr, int width, int height, unsigned int flags)
{
	TmHandle h = tmCreateTexture(mgr, width, height, flags);

	TEST_ASSERT_TRUE_MESSAGE(h > 0, "tmCreateTexture failed");
	return (struct TmImage *)h;
}

static struct TmImage *clut(TmHandle mgr, int fmt, int flags)
{
	TmHandle h = tmCreateClut(mgr, fmt, flags);

	TEST_ASSERT_TRUE_MESSAGE(h > 0, "tmCreateClut failed");
	return (struct TmImage *)h;
}

/* A one-level texture or a CLUT smaller than a page asks for the blocks it
   spans; mipmaps, render targets and larger images ask for whole pages. The
   images are made with TM_USER_IMAGE (or TM_NO_IMAGE), so no DMA chain is
   built for them. */
static void test_create_sizes(void)
{
	struct TmInitInfo info = { testAlloc, testFree };
	TmHandle mgr;

	tmInitialize(&info);
	mgr = tmCreateManager(0, 64 * 32);
	TEST_ASSERT_TRUE(mgr > 0);

	TEST_ASSERT_EQUAL_INT(1, texture(mgr, 16, 16, TM_USER_IMAGE | PS2_GS_PSMT8)->cache_size);
	TEST_ASSERT_EQUAL_INT(16, texture(mgr, 32, 32, TM_USER_IMAGE | PS2_GS_PSMCT32)->cache_size);
	TEST_ASSERT_EQUAL_INT(32, texture(mgr, 64, 32, TM_USER_IMAGE | PS2_GS_PSMCT32)->cache_size);
	TEST_ASSERT_EQUAL_INT(64, texture(mgr, 128, 128, TM_USER_IMAGE | PS2_GS_PSMT8)->cache_size);
	TEST_ASSERT_EQUAL_INT(32, texture(mgr, 16, 16, TM_USER_IMAGE | PS2_GS_PSMCT16)->cache_size);
	TEST_ASSERT_EQUAL_INT(32, texture(mgr, 32, 32, TM_NO_IMAGE | PS2_GS_PSMCT32)->cache_size);
	TEST_ASSERT_EQUAL_INT(_tmCalcMipmap(32, 2),
	    texture(mgr, 32, 32, TM_USER_IMAGE | (1 << 24) | PS2_GS_PSMCT32)->cache_size);

	TEST_ASSERT_EQUAL_INT(4, clut(mgr, PS2_GS_PSMT8, TM_USER_IMAGE | PS2_GS_PSMCT32)->alloc_size_request);
	TEST_ASSERT_EQUAL_INT(1, clut(mgr, PS2_GS_PSMT4, TM_USER_IMAGE | PS2_GS_PSMCT32)->alloc_size_request);
	TEST_ASSERT_EQUAL_INT(32, clut(mgr, PS2_GS_PSMT8, TM_USER_IMAGE | PS2_GS_PSMCT16)->alloc_size_request);
}

struct Block {
	int base;
	int size;
	int front; /* region: 1 front, 0 back */
	int gen;
};

static unsigned int s_seed;

static int rnd(int n)
{
	s_seed = s_seed * 1103515245 + 12345;
	return (int)((s_seed >> 16) % (unsigned int)n);
}

/* A request as the texture manager makes them: the span of a small image of
   PSMCT32 or PSMT8, whole pages for a larger one, sometimes enough pages to
   go to the front region. */
static int request(void)
{
	int kind = rnd(10);
	int span;

	if (kind < 6) {
		do
			span = _tmGsSpan(1 + rnd(64), 1 + rnd(32), rnd(2) ? PS2_GS_PSMCT32 : PS2_GS_PSMT8);
		while (span == 0);
		return span;
	}
	if (kind < 9)
		return 32 * (1 + rnd(4));
	return 32 * (5 + rnd(4));
}

static int pow2(int n)
{
	int p = 1;

	while (p < n)
		p <<= 1;
	return p;
}

/* Allocations of every size in managers of a few pages, so that both regions
   wrap around often: the live blocks (those of the current generation of
   their region) stay inside the manager and never overlap, a block smaller
   than a page starts at a multiple of its power-of-two size, a larger one at
   a page boundary. */
static void test_alloc_runs(void)
{
	static struct Block live[1024];
	char msg[160];
	int run;

	s_seed = 1;
	for (run = 0; run < 100; run++) {
		GsAllocCtx ctx;
		int pages = 8 + rnd(24);
		int nlive = 0;
		int i, j;

		memset(&ctx, 0, sizeof(ctx));
		ctx.front_start = 0;
		ctx.back_start = pages * 32;
		ctx.front_next = ctx.front_start;
		ctx.back_next = ctx.back_start;

		for (i = 0; i < 1000; i++) {
			int size = request();
			int used = -1;
			int base = _tmGsAlloc(&ctx, &used, size);
			int asize = size < 32 ? size : (size + 31) & ~31;
			int front = asize >= 129;
			int n = 0;

			sprintf(msg, "run %d (%d pages), allocation %d of %d blocks at %d", run, pages, i, size, base);
			TEST_ASSERT_TRUE_MESSAGE(base >= 0, msg);
			TEST_ASSERT_TRUE_MESSAGE(base >= ctx.front_start && base + asize <= ctx.back_start, msg);
			if (asize < 32)
				TEST_ASSERT_TRUE_MESSAGE(base % pow2(asize) == 0, msg);
			else
				TEST_ASSERT_TRUE_MESSAGE(base % 32 == 0, msg);
			TEST_ASSERT_EQUAL_INT_MESSAGE(front ? ctx.front_gen : ctx.back_gen, used, msg);

			/* drop the blocks whose region has moved to a new generation */
			for (j = 0; j < nlive; j++)
				if (live[j].gen == (live[j].front ? ctx.front_gen : ctx.back_gen))
					live[n++] = live[j];
			nlive = n;
			for (j = 0; j < nlive; j++)
				if (base < live[j].base + live[j].size && live[j].base < base + asize) {
					sprintf(msg, "run %d, allocation %d: [%d, %d) overlaps the live [%d, %d)", run,
					    i, base, base + asize, live[j].base, live[j].base + live[j].size);
					TEST_FAIL_MESSAGE(msg);
				}
			TEST_ASSERT_TRUE(nlive < 1024);
			live[nlive].base = base;
			live[nlive].size = asize;
			live[nlive].front = front;
			live[nlive].gen = used;
			nlive++;
		}
	}
}

/* crt1 calls main, which is bn's: the link wraps it (ld --wrap main). */
extern "C" int __wrap_main(int, char **)
{
	startTests();
	UNITY_BEGIN();
	RUN_TEST(test_span);
	RUN_TEST(test_create_sizes);
	RUN_TEST(test_alloc_runs);
	return UNITY_END();
}
