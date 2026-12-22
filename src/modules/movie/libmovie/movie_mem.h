/*
 * DMA memory of the player and the DMA chains that upload the decoded pictures to the GS and draw them.
 */

#ifndef MOVIE_MEM_H
#define MOVIE_MEM_H
#include "libmovie.h"
#include "movie_gif.h"
#include "movie_vobuf.h"

#define DMA_PAGE_WORDS (DMA_PAGE_SIZE / 4)
#define PAGES(size) (((size) + DMA_PAGE_SIZE - 1) / DMA_PAGE_SIZE)

/* A DMA chain that the caller sends with CALL: it ends with a RET tag. */
typedef struct {
	unsigned *start;
} MovieChain;

/*
 * g_chain[i][CHAIN_UPLOAD_AND_DRAW] uploads output picture i to the GS and draws it.
 * g_chain[i][CHAIN_REDRAW] draws again the picture already in GS memory, whatever i: there the first
 * index only selects the filtering, bilinear for REDRAW_FILTERED.
 */
enum {
	CHAIN_UPLOAD_AND_DRAW,
	CHAIN_REDRAW,
	CHAINS_PER_PICTURE
};
enum {
	REDRAW_PLAIN,
	REDRAW_FILTERED
};
extern MovieChain g_chain[VO_BUF_SIZE][CHAINS_PER_PICTURE];

#ifdef __cplusplus
extern "C" {
#endif

int memDmaMemAllocate(void);
int memDmaMemFree(void);
void *memAllocDma(int size, unsigned *pages);
int memFreeDma(void *p, int size);
unsigned memGetPhysAddr(const unsigned *pages, void *area, void *p);
unsigned memGetPhysAddrForDmaTag(void *p);
void memMakeDmaTag(int width, int height);

#ifdef __cplusplus
}
#endif
#endif
