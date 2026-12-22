/*
 * The video output ring (movie_vobuf.h). Each slot also keeps the last I-picture decoded up to its
 * picture, where a new pass resumes from.
 */

#include "movie_data.h"

void voBufClean(VoBuf *buf)
{
	int i;

	for (i = VO_BUF_SIZE - 1; i >= 0; i--)
		buf->data[i] = 0;
	buf->size = 0;
	buf->writeCount = 0;
	buf->readCount = 0;
	for (i = 0; i < VO_BUF_SIZE; i++)
		CleanPictureInfo(&buf->picture[i]);
	for (i = 0; i < VO_BUF_SIZE; i++)
		CleanPictureInfo(&buf->intra[i]);
	CleanPictureInfo(&buf->lastIntra);
}

void voBufCreate(VoBuf *buf, void **data, int size)
{
	int i;

	for (i = 0; i < size; i++)
		buf->data[i] = data[i];
	buf->size = size;
	buf->writeCount = 0;
	buf->readCount = 0;
}

void voBufDelete(VoBuf *buf)
{}

int voBufCount(VoBuf *buf)
{
	/* The global voBuf, not buf: the same object for every caller */
	return voBuf.writeCount - voBuf.readCount;
}

int voBufIsEmpty(VoBuf *buf)
{
	return buf->writeCount == buf->readCount;
}

int voBufIsFull(VoBuf *buf)
{
	return buf->writeCount - buf->readCount == buf->size;
}

int voBufGetWriteIndex(VoBuf *buf)
{
	int index;

	if (!voBufIsFull(buf))
		index = buf->writeCount % buf->size;
	else
		index = -1;
	return index;
}

int voBufGetReadIndex(VoBuf *buf)
{
	int index;

	if (!voBufIsEmpty(buf))
		index = buf->readCount % buf->size;
	else
		index = -1;
	return index;
}

void voBufSetPictureInfo(VoBuf *buf, PictureInfo *info)
{
	int index = buf->writeCount % buf->size;

	SetPictureInfo(&buf->picture[index], info);
	if (info->coding.bits.pictureType == I_TYPE)
		SetPictureInfo(&buf->lastIntra, info);
	buf->intra[index] = buf->lastIntra;
}
