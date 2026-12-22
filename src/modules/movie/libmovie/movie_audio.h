/*
 * The audio decoder: the PCM of a PSS audio stream, buffered in a ring and written to the sound
 * device. Mono data is buffered apart and doubled into the stereo ring.
 */

#ifndef MOVIE_AUDIO_H
#define MOVIE_AUDIO_H

#include <pthread.h>

#define AUDIO_RATE 48000
#define AUDIO_INTERLEAVE 512 /* bytes of one channel before the next channel's */
#define AUDIO_BLOCK (2 * AUDIO_INTERLEAVE) /* one interleave of each stereo channel */

/* AudioDec.type, from the extension of the movie */
enum {
	AUDIO_TYPE_PSS, /* ".pss", ".psm" */
	AUDIO_TYPE_MPEG /* ".mpg", ".mpeg", ".gigapo": the audio is not played */
};

/* AudioDec.state */
enum {
	AUDIO_IDLE,
	AUDIO_READY, /* the device is open */
	AUDIO_PLAYING,
	AUDIO_STOPPING, /* fading out */
	AUDIO_CLOSED
};

/* PssAudioHeader.format: 16-bit little-endian PCM, the format the sound device is set to */
#define PSS_AUDIO_PCM 1
/* PssAudioHeader.channels */
#define PSS_AUDIO_MONO 1
#define PSS_AUDIO_STEREO 2

/* The "SShd" chunk at the start of a PSS audio stream. */
typedef struct {
	char id[4]; /* "SShd" */
	int size; /* of the rest of the chunk */
	int format; /* PSS_AUDIO_PCM is the only one played */
	int rate;
	int channels; /* PSS_AUDIO_MONO, PSS_AUDIO_STEREO */
	int interleave;
	int loopStart, loopEnd;
} PssAudioHeader;

/* The head of the "SSbd" chunk that follows it: the sound data. */
typedef struct {
	char id[4]; /* "SSbd" */
	int size;
} PssAudioBody;

typedef struct {
	pthread_mutex_t lock;
	unsigned char *data;
	int size;
	volatile int put, count, total; /* the write offset, the bytes buffered, the bytes ever put */
} MonoBuf;

typedef struct AudioDec {
	pthread_mutex_t lock;
	int state; /* AUDIO_* */
	int fd, mixer;
	int block; /* the device's block size: the most written at once */
	int type; /* AUDIO_TYPE_* */
	PssAudioHeader header;
	PssAudioBody body;
	unsigned char *data; /* the stereo ring */
	int size, volume;
	int fade; /* the volume taken off at each movieUpdateStatus while stopping */
	volatile int put, count, total; /* the write offset, the bytes buffered, the bytes ever put */
	volatile int sent; /* bytes written to the device */
	volatile int get; /* the read offset */
	int writing; /* a write to the device is under way */
	MonoBuf mono;
} AudioDec;

int audioDecCreate(AudioDec *a);
int audioDecDestroy(AudioDec *a);
int audioDecInit(AudioDec *a, unsigned char *data, int size, unsigned char *mono, int monoSize, int type);
int audioDecTerm(AudioDec *a);
void audioDecReset(AudioDec *a);
int audioDecStart(AudioDec *a);
void audioDecStop(AudioDec *a);
void audioDecBeginPut(AudioDec *a, unsigned char **p0, int *n0, unsigned char **p1, int *n1);
void audioDecEndPut(AudioDec *a, int size);
int audioDecSendToIOP(AudioDec *a);
void audioDecCutDownVolume(AudioDec *a);
int audioDecFinishedPlayAudio(AudioDec *a);
int audioDecReadHeader(AudioDec *a, unsigned char *p);
void audioDecConvertMonoToStereo(AudioDec *a);
void audioDecBeginGetMono(AudioDec *a, unsigned char **p0, int *n0, unsigned char **p1, int *n1);
void audioDecEndGetMono(AudioDec *a, int size);
void audioDecBeginPutMono(AudioDec *a, unsigned char **p0, int *n0, unsigned char **p1, int *n1);
void audioDecEndPutMono(AudioDec *a, int size);
void monoBufBeginGet(MonoBuf *b, unsigned char **p0, int *n0, unsigned char **p1, int *n1);
void monoBufEndGet(MonoBuf *b, int size);
void monoBufBeginPut(MonoBuf *b, unsigned char **p0, int *n0, unsigned char **p1, int *n1);
void monoBufEndPut(MonoBuf *b, int size);
void monoBufCreate(MonoBuf *b);
void monoBufDestroy(MonoBuf *b);
void monoBufInit(MonoBuf *b, unsigned char *data, int size);
void monoBufClear(MonoBuf *b);

#endif
