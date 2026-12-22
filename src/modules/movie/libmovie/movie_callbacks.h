/*
 * The stream callbacks of the demuxer, which copy the video and audio packets into their rings.
 */

#ifndef MOVIE_CALLBACKS_H
#define MOVIE_CALLBACKS_H

#include "mpeg.h"

int videoCallback(sceMpeg *mpeg, sceMpegCbDataStr *str, void *arg);
int pcmCallback(sceMpeg *mpeg, sceMpegCbDataStr *str, void *arg);

#endif
