/*
 * The demuxer: hands the data of the read ring to sceMpegDemuxPssRing, whose stream callbacks
 * (movie_callbacks.c) copy it into the video and audio rings.
 */

#ifndef MOVIE_DEMUX_H
#define MOVIE_DEMUX_H

#include <pthread.h>

/* Demux.state */
enum {
	DEMUX_RUNNING,
	DEMUX_VIDEO_FULL, /* the video ring had no room for a packet */
	DEMUX_AUDIO_FULL, /* the audio ring had no room for a packet */
	DEMUX_SCAN_PENDING, /* the scan buffer still holds data for the video ring */
	DEMUX_PACKET_ERROR, /* the packet table could not take the packets */
	DEMUX_DRAINING, /* the data is all demuxed: the scan buffer is still to be sent */
	DEMUX_END, /* the data is all demuxed: the end code is still to be put in the video ring */
	DEMUX_FINISHED, /* the end code is in the video ring */
	DEMUX_ERROR /* failed: every call puts end codes in the video ring */
};

typedef struct Demux {
	int busy; /* a thread is demuxing */
	pthread_mutex_t lock;
	int state; /* DEMUX_* */
	long long remaining, processed; /* the bytes of the file still to demux, and those demuxed */
	int packetResult; /* of the last packetPostProcessForDemux */
} Demux;

void demuxInit(Demux *d, long long size);
void demuxTerm(Demux *d);
void demuxDemux(Demux *d, int limit);
int demuxStopped(Demux *d);
int demuxFinished(Demux *d);

#endif
