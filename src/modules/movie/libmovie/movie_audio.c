/*
 * The audio decoder (movie_audio.h): the stereo ring and the mono ring, the sound device, and the
 * fade-out when playback stops.
 */

#include "movie_data.h"
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/soundcard.h>
#include <asm/ps2/sound.h>

#define PS2SDCTL_SET_OUTPUT _IO('V',11)

#define AUDIO_CHANNELS 2
#define AUDIO_VOLUME 128 /* the volume playback starts at */
#define AUDIO_FRAGMENTS 8
#define AUDIO_FRAGMENT_SHIFT 15 /* 32 KB fragments */
#define AUDIO_BYTES_PER_VBLANK 3200 /* of 48 kHz 16-bit stereo during one 1/60 s field */

static void resetCounters(AudioDec *a);
static int setupDsp(int fd);
static void setVolume(AudioDec *a, int volume);
static void setPcmVolume(AudioDec *a, int volume);

int audioDecCreate(AudioDec *a)
{
	pthread_mutex_init(&a->lock, 0);
	a->state = AUDIO_IDLE;
	a->fd = 0;
	a->mixer = 0;
	a->block = 0;
	a->type = AUDIO_TYPE_PSS;
	a->data = 0;
	a->size = 0;
	a->volume = 0;
	a->fade = 0;
	resetCounters(a);
	monoBufCreate(&a->mono);
	monoBufClear(&a->mono);
	return 0;
}

int audioDecDestroy(AudioDec *a)
{
	pthread_mutex_destroy(&a->lock);
	a->state = AUDIO_IDLE;
	monoBufDestroy(&a->mono);
	return 0;
}

/* Opens the sound device and the mixer, and sets the rings up. */
int audioDecInit(AudioDec *a, unsigned char *data, int size, unsigned char *mono, int monoSize, int type)
{
	if (g_movieSpec.useExternalDsp) {
		if (g_movieSpec.dsp < 0) {
			/* NOTE: bug: unlocks a mutex it does not hold (undefined in POSIX), here and below */
			pthread_mutex_unlock(&a->lock);
			return -1;
		}
		a->fd = g_movieSpec.dsp;
	} else {
		a->fd = open("/dev/dsp2", O_WRONLY);
		if (a->fd < 0) {
			pthread_mutex_unlock(&a->lock);
			return -1;
		}
	}
	a->mixer = open("/dev/mixer", O_WRONLY);
	if (a->mixer < 0) {
		pthread_mutex_unlock(&a->lock);
		return -1;
	}
	if (setupDsp(a->fd)) {
		pthread_mutex_unlock(&a->lock);
		return -1;
	}
	ioctl(a->fd, SNDCTL_DSP_GETBLKSIZE, &a->block);
	if (ioctl(a->fd, PS2SDCTL_SET_OUTPUT, 1) < 0)
		return -1;
	a->type = type;
	a->data = data;
	a->size = size;
	a->volume = 0;
	a->fade = 0;
	resetCounters(a);
	a->state = AUDIO_READY;
	monoBufInit(&a->mono, mono, monoSize);
	monoBufClear(&a->mono);
	return 0;
}

int audioDecTerm(AudioDec *a)
{
	setVolume(a, 0);
	setPcmVolume(a, 0);
	ioctl(a->fd, PS2SDCTL_SET_OUTPUT, 0);
	if (!g_movieSpec.useExternalDsp && a->fd >= 0) {
		close(a->fd);
		a->fd = -1;
	}
	if (a->mixer >= 0) {
		close(a->mixer);
		a->mixer = -1;
	}
	a->state = AUDIO_CLOSED;
	return 0;
}

void audioDecReset(AudioDec *a)
{
	resetCounters(a);
	monoBufClear(&a->mono);
}

static void resetCounters(AudioDec *a)
{
	a->put = 0;
	a->count = 0;
	a->total = 0;
	a->sent = 0;
	a->get = 0;
	a->writing = 0;
}

static int setupDsp(int fd)
{
	int value = 0;

	if (ioctl(fd, SNDCTL_DSP_RESET, &value))
		return -1;
	value = AFMT_S16_LE;
	if (ioctl(fd, SNDCTL_DSP_SETFMT, &value))
		return -1;
	value = AUDIO_CHANNELS;
	if (ioctl(fd, SNDCTL_DSP_CHANNELS, &value))
		return -1;
	value = AUDIO_RATE;
	if (ioctl(fd, SNDCTL_DSP_SPEED, &value))
		return -1;
	value = PS2SD_INTMODE_512;
	if (ioctl(fd, PS2SDCTL_SET_INTMODE, &value))
		return -1;
	value = (AUDIO_FRAGMENTS << 16) | AUDIO_FRAGMENT_SHIFT;
	if (ioctl(fd, SNDCTL_DSP_SETFRAGMENT, &value))
		return -1;
	return 0;
}

/* Starts the sound once a block is buffered, in the modes that play it. */
int audioDecStart(AudioDec *a)
{
	if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE
	    || g_movieStatus.state == MOVIE_STATE_SLOW_FORWARD || g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE
	    || g_movieStatus.state == MOVIE_STATE_PAUSE)
		return 0;
	if (a->count < a->block)
		return 0;
	pthread_mutex_lock(&a->lock);
	a->state = AUDIO_PLAYING;
	a->volume = AUDIO_VOLUME;
	pthread_mutex_unlock(&a->lock);
	setVolume(a, a->volume);
	setPcmVolume(a, a->volume);
	return audioDecSendToIOP(a);
}

/* Starts a fade-out that ends when the sound already queued in the device has played. */
void audioDecStop(AudioDec *a)
{
	int delay;

	pthread_mutex_lock(&a->lock);
	a->state = AUDIO_STOPPING;
	pthread_mutex_unlock(&a->lock);
	/* The global audioDec, not a: the same object for every caller */
	ioctl(audioDec.fd, SNDCTL_DSP_GETODELAY, &delay);
	if (delay > 0 && a->volume > 0)
		a->fade = a->volume / (delay / AUDIO_BYTES_PER_VBLANK + 1) + 1;
}

void audioDecBeginPut(AudioDec *a, unsigned char **p0, int *n0, unsigned char **p1, int *n1)
{
	int space;

	pthread_mutex_lock(&a->lock);
	space = a->size - a->count;
	if (space <= a->size - a->put) {
		*p0 = a->data + a->put;
		*n0 = space;
		*p1 = 0;
		*n1 = 0;
	} else {
		*p0 = a->data + a->put;
		*n0 = a->size - a->put;
		*p1 = a->data;
		*n1 = space - (a->size - a->put);
	}
	pthread_mutex_unlock(&a->lock);
}

void audioDecEndPut(AudioDec *a, int size)
{
	pthread_mutex_lock(&a->lock);
	a->put = (a->put + size) % a->size;
	a->count += size;
	a->total += size;
	pthread_mutex_unlock(&a->lock);
}

/*
 * Writes to the device as much of the stereo ring as it takes, at most a block; until the demuxer
 * has finished, only a whole block. Returns the bytes written.
 */
int audioDecSendToIOP(AudioDec *a)
{
	audio_buf_info info;
	int size, next, n0, n1;
	unsigned char *p0, *p1;

	if (g_movieStatus.state == MOVIE_STATE_FAST_FORWARD || g_movieStatus.state == MOVIE_STATE_FAST_REVERSE
	    || g_movieStatus.state == MOVIE_STATE_SLOW_FORWARD || g_movieStatus.state == MOVIE_STATE_SLOW_REVERSE
	    || g_movieStatus.state == MOVIE_STATE_PAUSE)
		return 0;
	if (pthread_mutex_trylock(&a->lock))
		return 0;
	if (a->writing == 1 || a->state != AUDIO_PLAYING) {
		pthread_mutex_unlock(&a->lock);
		return 0;
	}
	ioctl(a->fd, SNDCTL_DSP_GETOSPACE, &info);
	if (!info.bytes) {
		pthread_mutex_unlock(&a->lock);
		return 0;
	}
	size = a->count;
	if (size > info.bytes)
		size = info.bytes;
	if (size > a->block)
		size = a->block;
	if (!demuxFinished(&g_demux))
		size = size / a->block * a->block;
	if (!size) {
		pthread_mutex_unlock(&a->lock);
		return 0;
	}
	next = (a->get + size) % a->size;
	p0 = 0;
	n0 = 0;
	p1 = 0;
	n1 = 0;
	if (a->get < next) {
		p0 = a->data + a->get;
		n0 = next - a->get;
	} else if (a->get > next) {
		p0 = a->data + a->get;
		n0 = a->size - a->get;
		p1 = a->data;
		n1 = next;
	}
	a->writing = 1;
	if (n0 > 0)
		write(a->fd, p0, n0);
	if (n1 > 0)
		write(a->fd, p1, n1);
	a->get = next;
	a->count -= size;
	a->writing = 0;
	a->sent += size;
	pthread_mutex_unlock(&a->lock);
	return size;
}

void audioDecCutDownVolume(AudioDec *a)
{
	if (a->state == AUDIO_STOPPING) {
		int v = a->volume - a->fade;
		if (v < 0)
			v = 0;
		a->volume = v;
		setVolume(a, a->volume);
		setPcmVolume(a, a->volume);
	}
}

/* Returns whether the device has at most two blocks left to play. */
int audioDecFinishedPlayAudio(AudioDec *a)
{
	int delay;

	ioctl(a->fd, SNDCTL_DSP_GETODELAY, &delay);
	return delay <= a->block * 2;
}

static void setVolume(AudioDec *a, int volume)
{
	int v = (volume << 8) | volume; /* right and left */

	ioctl(a->mixer, SOUND_MIXER_WRITE_VOLUME, &v);
}

static void setPcmVolume(AudioDec *a, int volume)
{
	int v = (volume << 8) | volume;

	ioctl(a->mixer, SOUND_MIXER_WRITE_PCM, &v);
}

/* Reads the audio header of the stream; only PCM at 48 kHz with a 512-byte interleave is played. */
int audioDecReadHeader(AudioDec *a, unsigned char *p)
{
	pthread_mutex_lock(&a->lock);
	memcpy(&a->header, p, sizeof(a->header));
	memcpy(&a->body, p + sizeof(a->header), sizeof(a->body));
	if (a->header.format != PSS_AUDIO_PCM || a->header.rate != AUDIO_RATE
	    || a->header.interleave != AUDIO_INTERLEAVE) {
		g_movieStatus.error = MOVIE_ERR_AUDIO;
		g_abort = 1;
		pthread_mutex_unlock(&a->lock);
		return -1;
	}
	pthread_mutex_unlock(&a->lock);
	return 0;
}

/* Copies one interleave of mono twice, as the left and the right channel. */
static void duplicateBlock(unsigned char **src, int *left, unsigned char **dst, int *space)
{
	memcpy(*dst, *src, AUDIO_INTERLEAVE);
	*dst += AUDIO_INTERLEAVE;
	*space -= AUDIO_INTERLEAVE;
	memcpy(*dst, *src, AUDIO_INTERLEAVE);
	*dst += AUDIO_INTERLEAVE;
	*space -= AUDIO_INTERLEAVE;
	*src += AUDIO_INTERLEAVE;
	*left -= AUDIO_INTERLEAVE;
}

static void convertMono(unsigned char *s0, int sn0, unsigned char *s1, int sn1, unsigned char *d0, int dn0,
    unsigned char *d1, int dn1, int *readBytes, int *written)
{
	unsigned char *src = s0, *dst = d0;
	int left = sn0, space = dn0;
	int srcWrapped = 0, dstWrapped = 0;

	*readBytes = 0;
	*written = 0;
	for (;;) {
		while (space > 0 && left > 0) {
			duplicateBlock(&src, &left, &dst, &space);
			*readBytes += AUDIO_INTERLEAVE;
			*written += 2 * AUDIO_INTERLEAVE;
		}
		if (!left) {
			if (srcWrapped)
				break;
			srcWrapped = 1;
			src = s1;
			left = sn1;
		}
		if (!space) {
			if (dstWrapped)
				break;
			dstWrapped = 1;
			dst = d1;
			space = dn1;
		}
	}
}

/* Moves the whole interleaves of the mono ring into the stereo ring. */
void audioDecConvertMonoToStereo(AudioDec *a)
{
	unsigned char *d0, *d1, *s0, *s1;
	int dn0, dn1, sn0, sn1, readBytes, written, size;

	audioDecBeginPut(a, &d0, &dn0, &d1, &dn1);
	audioDecBeginGetMono(a, &s0, &sn0, &s1, &sn1);
	size = sn0 + sn1;
	size = size / AUDIO_INTERLEAVE * AUDIO_INTERLEAVE;
	if (sn1 == 0) {
		sn0 = size;
		sn1 = 0;
	} else {
		sn0 = sn0 < size ? sn0 : size;
		sn1 = size - sn0;
	}
	convertMono(s0, sn0, s1, sn1, d0, dn0, d1, dn1, &readBytes, &written);
	audioDecEndGetMono(a, readBytes);
	audioDecEndPut(a, written);
}

void audioDecBeginGetMono(AudioDec *a, unsigned char **p0, int *n0, unsigned char **p1, int *n1)
{
	monoBufBeginGet(&a->mono, p0, n0, p1, n1);
}

void audioDecEndGetMono(AudioDec *a, int size)
{
	monoBufEndGet(&a->mono, size);
}

void audioDecBeginPutMono(AudioDec *a, unsigned char **p0, int *n0, unsigned char **p1, int *n1)
{
	monoBufBeginPut(&a->mono, p0, n0, p1, n1);
}

void audioDecEndPutMono(AudioDec *a, int size)
{
	monoBufEndPut(&a->mono, size);
}

void monoBufBeginGet(MonoBuf *b, unsigned char **p0, int *n0, unsigned char **p1, int *n1)
{
	int get, size, left;

	pthread_mutex_lock(&b->lock);
	get = (b->put + b->size - b->count) % b->size;
	size = b->count;
	left = b->size - get;
	if (size <= left) {
		*p0 = b->data + get;
		*n0 = size;
		*p1 = 0;
		*n1 = 0;
	} else {
		*p0 = b->data + get;
		*n0 = left;
		*p1 = b->data;
		*n1 = size - (left);
	}
	pthread_mutex_unlock(&b->lock);
}

void monoBufEndGet(MonoBuf *b, int size)
{
	pthread_mutex_lock(&b->lock);
	b->count -= size;
	pthread_mutex_unlock(&b->lock);
}

void monoBufBeginPut(MonoBuf *b, unsigned char **p0, int *n0, unsigned char **p1, int *n1)
{
	int space;

	pthread_mutex_lock(&b->lock);
	space = b->size - b->count;
	if (space <= b->size - b->put) {
		*p0 = b->data + b->put;
		*n0 = space;
		*p1 = 0;
		*n1 = 0;
	} else {
		*p0 = b->data + b->put;
		*n0 = b->size - b->put;
		*p1 = b->data;
		*n1 = space - (b->size - b->put);
	}
	pthread_mutex_unlock(&b->lock);
}

void monoBufEndPut(MonoBuf *b, int size)
{
	pthread_mutex_lock(&b->lock);
	b->put = (b->put + size) % b->size;
	b->count += size;
	b->total += size;
	pthread_mutex_unlock(&b->lock);
}

void monoBufCreate(MonoBuf *b)
{
	pthread_mutex_init(&b->lock, 0);
}

void monoBufDestroy(MonoBuf *b)
{
	pthread_mutex_destroy(&b->lock);
}

void monoBufInit(MonoBuf *b, unsigned char *data, int size)
{
	b->data = data;
	b->size = size;
}

void monoBufClear(MonoBuf *b)
{
	b->put = 0;
	b->count = 0;
	b->total = 0;
}
