/*
 * The request that starts a movie (MovieSpec) and the status the player reports back (MovieStatus),
 * shared by the player library and the bn module that drives it.
 */

#ifndef MOVIE_SPEC_H
#define MOVIE_SPEC_H

#define MOVIE_PATH_SIZE 4095

/* The unit of MovieStatus.time and .duration: 90 kHz ticks, as in the MPEG time stamps. */
#define MOVIE_CLOCK_HZ 90000
#define SECONDS_PER_MINUTE 60
#define SECONDS_PER_HOUR 3600

/* Whether a MovieSpec.name is on a PFS partition */
#define MOVIE_NAME_IS_PFS(name) (strncmp(name, "pfs", 3) == 0)

/* Playback states: MovieStatus.state, and the state a request asks for (g_nextMode in movie_data.h). */
enum {
	MOVIE_STATE_PLAY = 1,
	MOVIE_STATE_STOP, /* requested only: it ends playback */
	MOVIE_STATE_PAUSE,
	MOVIE_STATE_RESUME, /* playing again after a pause */
	MOVIE_STATE_FAST_FORWARD, /* I-pictures only */
	MOVIE_STATE_FAST_REVERSE, /* I-pictures only, the file read backwards */
	MOVIE_STATE_SLOW_FORWARD,
	MOVIE_STATE_SLOW_REVERSE /* see movie_stepback.c */
};
/* Any speed but the normal one: the sound is off */
#define MOVIE_STATE_IS_TRICK(state) ((state) >= MOVIE_STATE_FAST_FORWARD && (state) <= MOVIE_STATE_SLOW_REVERSE)

/* MovieStatus.error */
enum {
	MOVIE_ERR_START = -53100, /* the file or the decoder could not be set up */
	MOVIE_ERR_FINISH = -53101, /* the file could not be closed at the end of a pass */
	MOVIE_ERR_FILE_TYPE = -53110, /* unknown extension */
	MOVIE_ERR_OPEN = -53111,
	MOVIE_ERR_SEEK = -53112,
	MOVIE_ERR_CLOSE = -53113,
	MOVIE_ERR_READ = -53114,
	MOVIE_ERR_MOUNT = -53120, /* the PFS partition of the file */
	MOVIE_ERR_UMOUNT = -53121,
	MOVIE_ERR_MPEG = -53130, /* sceMpegInit or sceMpegCreate failed */
	MOVIE_ERR_SIZE = -53131, /* the pictures are too large, as 720x576 */
	MOVIE_ERR_DEMUX_PARTIAL = -53190, /* backwards, the demuxer did not take a whole read unit */
	MOVIE_ERR_NO_PACK = -53196, /* backwards, no pack header in a read unit */
	MOVIE_ERR_DEMUX = -53200, /* the demuxer took nothing */
	MOVIE_ERR_AUDIO = -53500 /* the PSS audio header is missing, or of a format that is not played */
};

typedef struct {
	char name[MOVIE_PATH_SIZE]; /* the file (MOVIE_NAME_IS_PFS) */
	int mounted; /* the partition is already mounted: do not mount it */
	char device[MOVIE_PATH_SIZE], mount[MOVIE_PATH_SIZE]; /* the partition and its mount point */
	int useExternalDsp, dsp; /* play through the caller's open dsp instead of /dev/dsp2 */
} MovieSpec;

typedef struct {
	int state; /* MOVIE_STATE_* */
	int audio; /* play the audio stream */
	long long duration; /* the PTS of the last video packet of the file, in MOVIE_CLOCK_HZ ticks */
	/* The latest time of the pictures shown (in reverse, the earliest), in MOVIE_CLOCK_HZ ticks */
	volatile long long time;
	int error; /* MOVIE_ERR_*, 0 */
} MovieStatus;

#endif
