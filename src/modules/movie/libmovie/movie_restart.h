/*
 * Where a new pass of the player resumes the movie: the picture on screen when the request came,
 * and the audio data that goes with it.
 */

#ifndef MOVIE_RESTART_H
#define MOVIE_RESTART_H

#include <pthread.h>
#include "movie_spec.h"
#include "movie_strfile.h"
#include "movie_demux.h"
#include "movie_vobuf.h"
#include "movie_audio.h"

typedef struct {
	int state; /* the MOVIE_STATE_* of the next pass */
	PictureInfo intra, display; /* the last I-picture decoded up to the picture on screen, and that picture */
	int hasFirstAudio;
	long long firstAudio; /* the file position of the first audio packet, which holds the audio header */
	long long audioPos; /* of the audio packet to resume from */
	int skip; /* the audio bytes of that packet to skip */
	pthread_mutex_t lock;
} MovieRestart;

void restartInitRestart(MovieRestart *r);
void restartTermRestart(MovieRestart *r);
void restartSetRestart(MovieRestart *r, int state);
int restartAdjustData(MovieRestart *r, MovieStatus *status, StrFile *f, Demux *d, AudioDec *audio);

#endif
