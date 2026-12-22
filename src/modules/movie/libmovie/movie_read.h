/*
 * The read thread of the forward modes and the fast reverse: it reads the movie file into the read
 * ring and demuxes it, unless the decode thread is demuxing.
 */

#ifndef MOVIE_READ_H
#define MOVIE_READ_H

#include "movie_strfile.h"

int readNextUnit(StrFile *f, int throttle);
int demuxReadData(int throttle);
void ReadThreadEntry(void *arg);

#endif
