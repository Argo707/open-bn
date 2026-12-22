/*
 * Debug output of the player. The dumps of the individual records are compiled out.
 */

#ifndef MOVIE_DEBUG_H
#define MOVIE_DEBUG_H

#include "movie_vibuf.h"
#include "movie_packet.h"

/* Debug output, compiled out. */
#define DPRINTF(x)

void dbgPrint(const char *format, ...);
void dbgPrintTimeStampBuf(volatile TimeStamp *buf, int size, int count, int put);
void dbgPrintTimeStamp(volatile TimeStamp *stamp);
void dbgPrintMoviePacketInfo(MoviePacketInfo *f);
void dbgPrintMovieTmpPacket(MoviePacketInfo *f);
void dbgPrintPacket(MoviePacket *packet);
void dbgPrintOneMoviePacketInfo(MoviePacketInfo *f, long long serial);

#endif
