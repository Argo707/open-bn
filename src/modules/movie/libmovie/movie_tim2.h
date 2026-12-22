/*
 * The TIM2 reader of the control panel: finds the first picture of a TIM2 file in memory.
 */

#ifndef MOVIE_TIM2_H
#define MOVIE_TIM2_H
#include "gfx/tim2.h"

#define MOVIE_NO_PSM (-1) /* no image or no CLUT */

/* A picture: sizes in texels, GS pixel formats, and its image and CLUT in the file. */
typedef struct {
	int width, height;
	int imagePsm, clutPsm;
	void *image;
	void *clut;
	int imageSize, clutSize;
} MovieTexture;

int parsetim2(TIM2_FILE_HEAD *file, MovieTexture *texture);
#endif
