/*
 * Reads the first picture of a TIM2 file (see gfx/tim2.h) into a MovieTexture.
 */

#include <linux/ps2/gs.h>
#include "movie_tim2.h"

#define TIM2_MAX_VERSION 4
#define TIM2_CLUT_TYPE_MASK 0x3f /* the other bits of clutType are the storage mode */
#define TIM2_FILE_HEAD_SIZE 16
#define TIM2_FILE_HEAD_PADDED 128 /* formatId 1 */

/* Pixel type to GS format (see TIM2_FORMAT), indexed by type - 1. */
static TIM2_FORMAT formats[] = {
	{ PS2_GS_PSMCT16, 2, 1 },
	{ PS2_GS_PSMCT24, 3, 1 },
	{ PS2_GS_PSMCT32, 4, 1 },
	{ PS2_GS_PSMT4, 1, 2 },
	{ PS2_GS_PSMT8, 1, 1 },
	{ MOVIE_NO_PSM, 0, 0 },
};

static int parsePicture(TIM2_FILE_HEAD *file, TIM2_PIC_HEAD *pic, MovieTexture *texture)
{
	unsigned char *image = (unsigned char *)pic + pic->headerSize;
	unsigned char *clut;
	int imagePsm = formats[pic->imageType - 1].psm;
	int clutPsm;
	int width = pic->width;
	int height = pic->height;

	if (pic->imageType != TIM2_IDTEX4 && pic->imageType != TIM2_IDTEX8) {
		clut = 0;
		clutPsm = MOVIE_NO_PSM;
	} else {
		clut = image + pic->imageSize;
		clutPsm = formats[(pic->clutType & TIM2_CLUT_TYPE_MASK) - 1].psm;
	}
	texture->width = width;
	texture->height = height;
	texture->imagePsm = imagePsm;
	texture->clutPsm = clutPsm;
	texture->imageSize = pic->imageSize;
	texture->clutSize = pic->clutSize;
	texture->image = image;
	texture->clut = clut;
	return 1;
}

/* Returns 1 and fills texture if the file holds a supported picture, 0 otherwise. */
int parsetim2(TIM2_FILE_HEAD *file, MovieTexture *texture)
{
	TIM2_PIC_HEAD *pic;
	int type;

	if (file->fileId != TIM2_MAGIC || file->formatVersion > TIM2_MAX_VERSION || file->formatId > 1)
		return 0;
	pic = (TIM2_PIC_HEAD *)((char *)file + (file->formatId == 1 ? TIM2_FILE_HEAD_PADDED : TIM2_FILE_HEAD_SIZE));
	type = pic->imageType;
	if (type > TIM2_IDTEX8)
		return 0;
	if (!type)
		return 0;
	return parsePicture(file, pic, texture);
}
