/*
 * Where a new pass resumes (movie_restart.h).
 */

#include "movie_data.h"

void restartInitRestart(MovieRestart *r)
{
	r->state = 0;
	CleanPictureInfo(&r->display);
	CleanPictureInfo(&r->intra);
	r->hasFirstAudio = 0;
	r->firstAudio = -1;
	r->audioPos = -1;
	r->skip = 0;
	pthread_mutex_init(&r->lock, 0);
}

void restartTermRestart(MovieRestart *r)
{
	pthread_mutex_destroy(&r->lock);
}

/* Saves the state of the next pass and, unless paused, the picture on screen. */
void restartSetRestart(MovieRestart *r, int state)
{
	pthread_mutex_lock(&r->lock);
	r->state = state;
	if (g_movieStatus.state != MOVIE_STATE_PAUSE) {
		r->display = g_dispPicInfo;
		r->intra = g_ipicInfo;
	}
	pthread_mutex_unlock(&r->lock);
}

/*
 * Sets the state, the time and the file range of a resumed pass: from the saved I-picture, or from
 * its audio when that starts earlier (not in the fast forward); in the fast reverse, backwards from
 * one read unit after it. The audio resumes at the first whole block of the packet nearest the picture.
 */
int restartAdjustData(MovieRestart *r, MovieStatus *status, StrFile *f, Demux *d, AudioDec *audio)
{
	PictureInfo pic;
	MoviePacket packet;

	if (!g_doRestart)
		return 0;
	{
		int state;
		pthread_mutex_lock(&r->lock);
		state = r->state;
		status->state = state;
		if (state == MOVIE_STATE_FAST_REVERSE)
			pic = r->intra;
		else
			pic = r->display;
		if (pic.time >= 0)
			status->time = pic.time;
		if (g_movieStatus.audio && g_moviePacketInfo.audio) {
			long long offset;
			if (packetGetRestartAudioPacket2(&g_moviePacketInfo, &packet, pic.filePos)) {
				offset = packet.offset;
				r->skip = (offset + AUDIO_BLOCK - 1) / AUDIO_BLOCK * AUDIO_BLOCK - offset;
				r->audioPos = packet.position;
			} else {
				r->skip = 0;
				r->audioPos = r->intra.filePos;
			}
		}
		if (r->state == MOVIE_STATE_FAST_REVERSE) {
			long long pos = r->intra.filePos + READ_UNIT;
			if (pos >= f->size)
				pos = f->size;
			f->start = pos;
		} else if (r->state != MOVIE_STATE_FAST_FORWARD && g_movieStatus.audio && g_moviePacketInfo.audio) {
			long long pos = r->intra.filePos;
			if (pos >= r->audioPos)
				pos = r->audioPos;
			f->start = pos;
		} else
			f->start = r->intra.filePos;
		if (r->state == MOVIE_STATE_FAST_REVERSE || r->state == MOVIE_STATE_SLOW_REVERSE) {
			f->reverse = 1;
			f->remaining = d->remaining = f->start - f->headerSize;
		} else {
			f->reverse = 0;
			f->remaining = d->remaining = f->size - f->start;
		}
		pthread_mutex_unlock(&r->lock);
	}
	return 0;
}
