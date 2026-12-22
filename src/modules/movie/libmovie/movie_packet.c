/*
 * The packet table (movie_packet.h). After each demux call the packets it collected join the table
 * at its newer or its older end, as the file is read forwards or backwards.
 */

#include "movie_data.h"
#include "movie_debug.h"

#define FAR_DISTANCE (1000LL * 1024 * 1024 * 1024) /* more than any distance in a file */

void packetInitMoviePacketInfo(MoviePacketInfo *f)
{
	pthread_mutex_init(&f->lock, 0);
	f->audio = 0;
	packetInitPacketTable(f);
	packetInitTmpPacketTable(f);
}

void packetTermMoviePacketInfo(MoviePacketInfo *f)
{
	pthread_mutex_destroy(&f->lock);
}

void packetInitPacketTable(MoviePacketInfo *f)
{
	int i;

	pthread_mutex_lock(&f->lock);
	f->maxNum = PACKET_TABLE_SIZE;
	f->put = 0;
	f->num = 0;
	for (i = 0; i < f->maxNum; i++)
		packetInitPacket(&f->packets[i]);
	pthread_mutex_unlock(&f->lock);
}

void packetInitTmpPacketTable(MoviePacketInfo *f)
{
	int i;

	pthread_mutex_lock(&f->lock);
	f->tmpMax = PACKET_TMP_SIZE;
	f->tmpNum = 0;
	for (i = 0; i < f->tmpMax; i++)
		packetInitTmpPacket(&f->tmp[i]);
	pthread_mutex_unlock(&f->lock);
}

void packetInitPacket(MoviePacket *p)
{
	p->type = 0; /* the record is empty while position is -1 */
	p->position = -1;
	p->size = 0;
	p->pts = -1;
	p->dts = -1;
	p->serial = -1;
	p->offset = -1;
}

void packetInitTmpPacket(MovieTmpPacket *p)
{
	p->type = 0; /* the record is empty while position is -1 */
	p->position = -1;
	p->size = 0;
	p->pts = -1;
	p->dts = -1;
}

void packetPreProcessForDemux(MoviePacketInfo *f)
{
	packetInitTmpPacketTable(f);
}

int packetPostProcessForDemux(MoviePacketInfo *f)
{
	return packetCopyTmpTableToPacketTable(f);
}

void packetAddTmpPacket(MoviePacketInfo *f, int type, long long pos, int size, long long pts, long long dts)
{
	MovieTmpPacket p;

	pthread_mutex_lock(&f->lock);
	p.type = type;
	p.position = pos;
	p.size = size;
	p.pts = pts;
	p.dts = dts;
	if (f->tmpNum < f->tmpMax) {
		f->tmp[f->tmpNum] = p;
		f->tmpNum++;
	}
	if (type == PACKET_AUDIO)
		f->audio = 1;
	pthread_mutex_unlock(&f->lock);
}

static void setPacket(MoviePacket *p, int type, long long pos, int size, long long pts, long long dts, long long serial,
    long long offset)
{
	if (type != PACKET_AUDIO)
		offset = -1;
	p->type = type;
	p->position = pos;
	p->size = size;
	p->pts = pts;
	p->dts = dts;
	p->serial = serial;
	p->offset = offset;
}

/*
 * Adds the collected packets that the table does not hold yet, numbering them and their audio
 * offsets on from the packets next to them. Returns -1 when that would overwrite the packets near
 * the one being decoded.
 */
int packetCopyTmpTableToPacketTable(MoviePacketInfo *f)
{
	MoviePacket current;
	TimeStamp ts;
	int first = (f->put - f->num + f->maxNum) % f->maxNum;
	int head = first;
	int last = (f->put - 1 + f->maxNum) % f->maxNum;
	int tail = last;
	int dist;
	int active = packetGetCurrentVideoPacket(f, &current, &ts);
	int i;
	long long serial, offset;

	pthread_mutex_lock(&f->lock);
	if (!f->tmpNum) {
		pthread_mutex_unlock(&f->lock);
		return 0;
	}
	if (!f->num) {
		serial = 0;
		offset = 0;
		for (i = 0; i < f->tmpNum; i++) {
			setPacket(&f->packets[f->put], f->tmp[i].type, f->tmp[i].position, f->tmp[i].size,
			    f->tmp[i].pts, f->tmp[i].dts, serial, offset);
			f->put = (f->put + 1 + f->maxNum) % f->maxNum;
			f->num = f->num + 1 > f->maxNum ? f->maxNum : f->num + 1;
			serial++;
			if (f->tmp[i].type == PACKET_AUDIO)
				offset += f->tmp[i].size;
		}
	} else {
		if (f->tmp[0].position >= f->packets[first].position
		    && f->tmp[f->tmpNum - 1].position <= f->packets[tail].position) {
			pthread_mutex_unlock(&f->lock);
			return 0;
		}
		if (f->tmp[0].position < f->packets[head].position) {
			int start;
			if (active >= 0) {
				dist = active < first ? first - active : f->maxNum - active + first;
				if (dist < 2 * f->tmpNum) {
					dbgPrintPacket(&current);
					pthread_mutex_unlock(&f->lock);
					return -1;
				}
			}
			start = f->tmpNum;
			if (f->tmp[f->tmpNum - 1].position >= f->packets[head].position) {
				for (i = 0; i < f->tmpNum; i++) {
					if (f->packets[head].position == f->tmp[i].position) {
						start = i;
						break;
					}
				}
			}
			offset = -1;
			for (i = 0; i < f->num; i++) {
				int k = (first + i + f->maxNum) % f->maxNum;
				if (f->packets[k].type == PACKET_AUDIO) {
					offset = f->packets[k].offset;
					break;
				}
			}
			serial = f->packets[head].serial;
			for (i = start - 1; i >= 0; i--) {
				head = (head - 1 + f->maxNum) % f->maxNum;
				f->num = f->num + 1 > f->maxNum ? f->maxNum : f->num + 1;
				serial--;
				if (f->tmp[i].type == PACKET_AUDIO)
					offset -= f->tmp[i].size;
				setPacket(&f->packets[head], f->tmp[i].type, f->tmp[i].position, f->tmp[i].size,
				    f->tmp[i].pts, f->tmp[i].dts, serial, offset);
			}
			f->put = (head + f->num) % f->maxNum;
		} else if (f->tmp[f->tmpNum - 1].position > f->packets[tail].position) {
			int start, k;
			if (active >= 0) {
				dist = last < active ? active - last : f->maxNum - last + active;
				if (dist < 2 * f->tmpNum) {
					dbgPrintPacket(&current);
					pthread_mutex_unlock(&f->lock);
					return -1;
				}
			}
			start = -1;
			if (f->tmp[0].position <= f->packets[tail].position) {
				for (i = 0; i < f->tmpNum; i++) {
					if (f->packets[tail].position == f->tmp[i].position) {
						start = i;
						break;
					}
				}
			}
			offset = -1;
			k = -1;
			for (i = f->num - 1; i >= 0; i--) {
				k = (first + i + f->maxNum) % f->maxNum;
				if (f->packets[k].type == PACKET_AUDIO) {
					offset = f->packets[k].offset;
					break;
				}
			}
			if (offset == -1)
				offset = 0;
			else
				offset += f->packets[k].size;
			serial = f->packets[tail].serial + 1;
			for (i = start + 1; i < f->tmpNum; i++) {
				setPacket(&f->packets[f->put], f->tmp[i].type, f->tmp[i].position, f->tmp[i].size,
				    f->tmp[i].pts, f->tmp[i].dts, serial, offset);
				f->put = (f->put + 1 + f->maxNum) % f->maxNum;
				f->num = f->num + 1 > f->maxNum ? f->maxNum : f->num + 1;
				serial++;
				if (f->tmp[i].type == PACKET_AUDIO)
					offset += f->tmp[i].size;
			}
		}
	}
	pthread_mutex_unlock(&f->lock);
	return 0;
}

/*
 * Finds the packet of the picture the decoder started last; returns its slot, -1 when it is not in
 * the table, -2 before the first picture.
 */
int packetGetCurrentVideoPacket(MoviePacketInfo *f, MoviePacket *out, volatile TimeStamp *ts)
{
	int i, first, found = -1;

	viBufGetVideoTimeStamp(&videoDec.vibuf, ts);
	if (ts->filePos < 0)
		return -2;

	pthread_mutex_lock(&f->lock);
	first = (f->put - f->num + f->maxNum) % f->maxNum;
	for (i = 0; i < f->num; i++) {
		int k = (first + i + f->maxNum) % f->maxNum;
		if (f->packets[k].position == ts->filePos) {
			found = k;
			break;
		}
	}
	if (found >= 0)
		*out = f->packets[found];
	pthread_mutex_unlock(&f->lock);
	return found;
}

/* Returns the place of the packet at pos from the oldest one, -1 when it is not in the table. */
int packetGetIndex(MoviePacketInfo *f, long long pos)
{
	int first = (f->put - f->num + f->maxNum) % f->maxNum;
	int i, found = -1;

	for (i = 0; i < f->num; i++) {
		int k = (first + i + f->maxNum) % f->maxNum;
		MoviePacket *p = &f->packets[k];
		if (p->position == pos) {
			found = i;
			break;
		}
	}
	return found;
}

static long long distance(long long a, long long b)
{
	return a > b ? a - b : b - a;
}

/*
 * Sets out to the newest audio packet at or before the audio offset, else to the audio packet nearest pos. Returns 0
 * when the table has no audio packet.
 */
int packetGetRestartAudioPacket(MoviePacketInfo *f, MoviePacket *out, long long offset, long long pos)
{
	int i, last, found = -1, nearest = -1;
	long long min = FAR_DISTANCE;

	pthread_mutex_lock(&f->lock);
	last = (f->put - 1 + f->maxNum) % f->maxNum;
	for (i = 0; i < f->num; i++) {
		int k = (last - i + f->maxNum) % f->maxNum;
		if (f->packets[k].type == PACKET_AUDIO) {
			long long dist;
			if (f->packets[k].offset <= offset) {
				found = k;
				break;
			}
			dist = distance(f->packets[k].position, pos);
			if (dist < min) {
				min = dist;
				nearest = k;
			}
		}
	}
	if (found >= 0)
		*out = f->packets[found];
	else if (nearest >= 0)
		*out = f->packets[nearest];
	pthread_mutex_unlock(&f->lock);
	return found >= 0 || nearest >= 0;
}

/* Sets out to the audio packet nearest pos in the file; returns 0 when the table has none. */
int packetGetRestartAudioPacket2(MoviePacketInfo *f, MoviePacket *out, long long pos)
{
	int i, last, nearest = -1;
	long long min = FAR_DISTANCE;

	pthread_mutex_lock(&f->lock);
	last = (f->put - 1 + f->maxNum) % f->maxNum;
	for (i = 0; i < f->num; i++) {
		int k = (last - i + f->maxNum) % f->maxNum;
		if (f->packets[k].type == PACKET_AUDIO) {
			long long dist = distance(f->packets[k].position, pos);
			if (dist < min) {
				min = dist;
				nearest = k;
			}
		}
	}
	if (nearest >= 0)
		*out = f->packets[nearest];
	pthread_mutex_unlock(&f->lock);
	return nearest >= 0;
}
