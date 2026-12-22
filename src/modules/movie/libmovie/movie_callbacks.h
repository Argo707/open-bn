/*
 * The stream callbacks of the demuxer, which copy the video and audio packets into their rings.
 */

#ifndef MOVIE_CALLBACKS_H
#define MOVIE_CALLBACKS_H

#include "mpeg.h"

int videoCallback(sceMpeg *mpeg, sceMpegCbDataStr *str, void *arg);
int pcmCallback(sceMpeg *mpeg, sceMpegCbDataStr *str, void *arg);
int copy2area(unsigned char *d0, int dn0, unsigned char *d1, int dn1, unsigned char *s0, int sn0, unsigned char *s1,
    int sn1);

#endif
