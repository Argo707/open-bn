/*
 * The interface of the movie player library: start a movie, request a playback state, and call
 * movieUpdateStatus once per frame for the DMA chain of the picture to display.
 */

#ifndef LIBMOVIE_H
#define LIBMOVIE_H

#include "movie_spec.h"

/* The DMA allocation callbacks work in whole pages: physical memory is contiguous only within one. */
#define DMA_PAGE_SIZE 4096

#ifdef __cplusplus
extern "C" {
#endif

void movieSetDmaMemAllocCallback(void *(*callback)(int, unsigned *));
void movieSetDmaMemFreeCallback(int (*callback)(void *, int));
int movieDmaMemAlloc(void);
int movieDmaMemFree(void);
int movieInitializeMovie(void);
int movieTerminateMovie(void);
int movieStart(MovieSpec *spec);
int movieStop(void);
int moviePause(void);
int movieResume(void);
int movieFastForward(void);
int movieFastReverse(void);
int movieSlowForward(void);
int movieSlowReverse(void);
int movieStepForward(void);
int movieStepReverse(void);
unsigned movieUpdateStatus(int vblanks);
void movieEndFrame(void);
int movieIsWaitingAtFinalPicture(void);
int movieIsFinished(void);
void movieGetMovieStatus(MovieStatus *status);
void movieSetMovieErr(int err);
int movieGetMovieErr(void);

/* movie_duration.c */
long long movieGetMovieAlltime(const char *name);

#ifdef __cplusplus
}
#endif

#endif
