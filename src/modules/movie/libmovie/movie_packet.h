/*
 * The packet table: the file position and the time stamps of the video and audio packets around
 * the one being decoded, so that a new pass can resume the audio where the picture on screen is.
 * Each demux call collects its packets in the temporary table first.
 */

#ifndef MOVIE_PACKET_H
#define MOVIE_PACKET_H

#include <pthread.h>
#include "movie_vibuf.h"

#define PACKET_TABLE_SIZE 8192
#define PACKET_TMP_SIZE 512

/* MoviePacket.type */
enum {
	PACKET_VIDEO,
	PACKET_AUDIO
};

typedef struct {
	int type; /* PACKET_* */
	long long position; /* in the file */
	int size; /* of the data */
	long long pts, dts;
} MovieTmpPacket;

typedef struct {
	int type; /* PACKET_* */
	long long position; /* in the file */
	int size; /* of the data */
	long long pts, dts;
	long long serial; /* consecutive over the table */
	long long offset; /* of an audio packet in the audio stream, -1 for video */
} MoviePacket;

typedef struct {
	pthread_mutex_t lock;
	int audio; /* an audio packet has been seen */
	MoviePacket packets[PACKET_TABLE_SIZE]; /* a ring, num of them up to put */
	int maxNum, put, num;
	MovieTmpPacket tmp[PACKET_TMP_SIZE];
	int tmpMax, tmpNum;
} MoviePacketInfo;

void packetInitMoviePacketInfo(MoviePacketInfo *f);
void packetTermMoviePacketInfo(MoviePacketInfo *f);
void packetInitPacketTable(MoviePacketInfo *f);
void packetInitTmpPacketTable(MoviePacketInfo *f);
void packetInitPacket(MoviePacket *p);
void packetInitTmpPacket(MovieTmpPacket *p);
void packetPreProcessForDemux(MoviePacketInfo *f);
int packetPostProcessForDemux(MoviePacketInfo *f);
void packetAddTmpPacket(MoviePacketInfo *f, int type, long long pos, int size, long long pts, long long dts);
int packetCopyTmpTableToPacketTable(MoviePacketInfo *f);
int packetGetCurrentVideoPacket(MoviePacketInfo *f, MoviePacket *out, volatile TimeStamp *ts);
int packetGetIndex(MoviePacketInfo *f, long long pos);
int packetGetRestartAudioPacket(MoviePacketInfo *f, MoviePacket *out, long long offset, long long pos);
int packetGetRestartAudioPacket2(MoviePacketInfo *f, MoviePacket *out, long long pos);

#endif
