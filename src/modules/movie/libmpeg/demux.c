/*
 * The demultiplexer of MPEG-2 program streams: it parses the packs and the PES packets and passes each packet
 * to the callback of its stream.
 */

#include "decoder.h"
#include "sysbit.h"

/* The start codes of the program stream that mpeg.h does not define */
#define MPEG_PROGRAM_END_CODE 0x000001b9
#define SYSTEM_HEADER_START_CODE 0x000001bb

/* stream_id */
#define PROGRAM_STREAM_MAP 0xbc
#define PRIVATE_STREAM_1 0xbd
#define PADDING_STREAM 0xbe
#define PRIVATE_STREAM_2 0xbf
#define AUDIO_STREAM 0xc0 /* 0xc0-0xdf */
#define ECM_STREAM 0xf0
#define EMM_STREAM 0xf1
#define DSMCC_STREAM 0xf2
#define H222_1_TYPE_E_STREAM 0xf8
#define PROGRAM_STREAM_DIRECTORY 0xff

/* PTS_DTS_flags */
#define HAS_PTS 2
#define HAS_PTS_DTS 3
#define TIMESTAMP_PART_BITS 15 /* the bits of the second and of the third part of a time stamp */

#define SEARCH_LIMIT 62500 /* the bytes searched for the first start code */

/*
 * The id of a packet: the stream_id in bits 39..32 and, for the private streams, the first four bytes of the
 * payload in bits 31..0 (the sub-stream id, then for PSS the type and a 16-bit channel).
 */
typedef unsigned long long StreamId;
#define STREAM_ID_SHIFT 32
#define SUBSTREAM_ID_SHIFT 24
#define PSS_TYPE_SHIFT 16
#define PACKET_ID(streamId) ((StreamId)(streamId) << STREAM_ID_SHIFT)
#define SUBSTREAM_ID(sub) (PACKET_ID(PRIVATE_STREAM_1) | (StreamId)(sub) << SUBSTREAM_ID_SHIFT)
#define PSS_ID(type) (SUBSTREAM_ID(PSS_SUBSTREAM) | (StreamId)(type) << PSS_TYPE_SHIFT)

/* The parts of a packet id each kind of stream is matched on */
#define STREAM_MASK PACKET_ID(0xff)
#define SUBSTREAM_MASK (STREAM_MASK | (StreamId)0xff << SUBSTREAM_ID_SHIFT)
#define PSS_TYPE_MASK (SUBSTREAM_MASK | (StreamId)0xff << PSS_TYPE_SHIFT)
#define PSS_CHANNEL_MASK 0xffff
#define PRIVATE_MASK (PSS_TYPE_MASK | PSS_CHANNEL_MASK)
/* The mask of an id without the low bits that number the channels of a stream */
#define CHANNEL_KEY(mask, channels, shift) ((mask) & ~((StreamId)((channels) - 1) << (shift)))

/* sub_stream_id of private_stream_1 */
#define SUBPICTURE_SUBSTREAM 0x20 /* 0x20-0x3f */
#define AC3_SUBSTREAM 0x80        /* 0x80-0x87 */
#define DTS_SUBSTREAM 0x88        /* 0x88-0x8f */
#define SDDS_SUBSTREAM 0x90       /* 0x90-0x97 */
#define LPCM_SUBSTREAM 0xa0       /* 0xa0-0xa7 */
#define PSS_SUBSTREAM 0xff        /* followed by the PSS type and a 16-bit channel */

/* The PSS types */
#define PSS_IPU 0xc0
#define PSS_PCM 0xa0
#define PSS_ADPCM 0xa1
#define PSS_DATA 0x90

/* The streams of each kind, numbered by the low bits of their id: the channel */
#define VIDEO_STREAMS 16
#define AUDIO_STREAMS 32
#define SUBPICTURE_STREAMS 32
#define AUDIO_SUBSTREAMS 8

#define PRIVATE_ID_BYTES 4 /* the bytes of the payload in the id of a private stream packet */
#define PES_HEADER_FIXED_BYTES 3 /* the two flag bytes and PES_header_data_length */

/* The id and mask of each sceMpegStrType */
struct {
	StreamId id, mask;
} _strmap[] = {
	{ PACKET_ID(VIDEO_STREAM), STREAM_MASK }, /* sceMpegStrM2V */
	{ PSS_ID(PSS_IPU), PRIVATE_MASK }, /* sceMpegStrIPU */
	{ PSS_ID(PSS_PCM), PRIVATE_MASK }, /* sceMpegStrPCM */
	{ PSS_ID(PSS_ADPCM), PRIVATE_MASK }, /* sceMpegStrADPCM */
	{ PSS_ID(PSS_DATA), PRIVATE_MASK }, /* sceMpegStrDATA */
	{ PACKET_ID(AUDIO_STREAM), STREAM_MASK }, /* sceMpegStrMPA */
	{ SUBSTREAM_ID(AC3_SUBSTREAM), SUBSTREAM_MASK }, /* sceMpegStrAC3 */
	{ SUBSTREAM_ID(LPCM_SUBSTREAM), SUBSTREAM_MASK }, /* sceMpegStrLPCM */
	{ SUBSTREAM_ID(DTS_SUBSTREAM), SUBSTREAM_MASK }, /* sceMpegStrDTS */
	{ SUBSTREAM_ID(SDDS_SUBSTREAM), SUBSTREAM_MASK }, /* sceMpegStrSDDS */
};

StreamId _type2id(int type, int channel)
{
	StreamId id = 0;
	int shift = 0;

	if ((unsigned)type < MPEG_STR_TYPES) {
		switch (_strmap[type].mask) {
		case PRIVATE_MASK:
			shift = 0;
			break;
		case SUBSTREAM_MASK:
			shift = SUBSTREAM_ID_SHIFT;
			break;
		case STREAM_MASK:
			shift = STREAM_ID_SHIFT;
			break;
		}
		id = _strmap[type].id | ((StreamId)channel << shift);
	}
	return id;
}

int _id2type(int *type, int *channel, StreamId id)
{
	int found = 0;
	int i;
	StreamId key, mask, code;

	for (i = 0; i < (unsigned)MPEG_STR_TYPES && !found; i++) {
		switch (_strmap[i].mask) {
		case PRIVATE_MASK:
			key = id & PSS_TYPE_MASK;
			if (key == _strmap[i].id) {
				*type = i;
				*channel = id & PSS_CHANNEL_MASK;
				found = 1;
			}
			break;
		case SUBSTREAM_MASK:
			code = _strmap[i].id;

			switch (code) {
			case SUBSTREAM_ID(SUBPICTURE_SUBSTREAM):
				key = id & CHANNEL_KEY(SUBSTREAM_MASK, SUBPICTURE_STREAMS, SUBSTREAM_ID_SHIFT);
				mask = SUBPICTURE_STREAMS - 1;
				break;
			case SUBSTREAM_ID(AC3_SUBSTREAM):
			case SUBSTREAM_ID(DTS_SUBSTREAM):
			case SUBSTREAM_ID(SDDS_SUBSTREAM):
			case SUBSTREAM_ID(LPCM_SUBSTREAM):
				key = id & CHANNEL_KEY(SUBSTREAM_MASK, AUDIO_SUBSTREAMS, SUBSTREAM_ID_SHIFT);
				mask = AUDIO_SUBSTREAMS - 1;
				break;
			default:
				key = id & SUBSTREAM_MASK;
				mask = 0;
				break;
			}
			if (key == code) {
				*type = i;
				*channel = (id >> SUBSTREAM_ID_SHIFT) & mask;
				found = 1;
			}
			break;
		case STREAM_MASK:
			code = _strmap[i].id;

			if (code == PACKET_ID(VIDEO_STREAM)) {
				key = id & CHANNEL_KEY(STREAM_MASK, VIDEO_STREAMS, STREAM_ID_SHIFT);
				mask = VIDEO_STREAMS - 1;
			} else if (code == PACKET_ID(AUDIO_STREAM)) {
				key = id & CHANNEL_KEY(STREAM_MASK, AUDIO_STREAMS, STREAM_ID_SHIFT);
				mask = AUDIO_STREAMS - 1;
			} else {
				key = id & STREAM_MASK;
				mask = 0;
			}
			if (key == code) {
				*type = i;
				*channel = (id >> STREAM_ID_SHIFT) & mask;
				found = 1;
			}
			break;
		}
	}
	return found;
}

/* A PES packet; start and header are bit positions in the stream, size is in bytes. */
typedef struct {
	StreamId id;
	int length, scrambling;
	long long pts, dts;
	int start, size, header;
} PesPacket;

typedef struct {
	unsigned long long scr; /* system_clock_reference_base */
	unsigned scrExtension;
	int systemHeader;
	PesPacket packet;
} Pack;

int _pack_header(SysBit *bits, Pack *pack);
int _system_header(SysBit *bits, Pack *pack);
int _PES_packet(MpegDecoder *d, SysBit *bits, PesPacket *packet);

/*
 * Parses the packs from data, in a ring buffer of ringSize bytes at base, and passes each packet to the callback
 * of its stream until a callback returns 0. Returns the bytes up to the end of the last packet accepted.
 */
int sceMpegDemuxPssRing(sceMpeg *mpeg, unsigned char *data, int size, unsigned char *base, int ringSize)
{
	SysBit sys, *bits;
	Pack packHeader, *pack = &packHeader;
	sceMpegCbDataStr cb;
	int ok = 1;
	sceMpegStrCallback fallback = 0;
	void *arg = 0;
	MpegDecoder *d = mpeg->decoder;
	MpegStream *streams = d->streams;
	int i, j, consumed = 0;

	_sysbitInit(&sys, data, base, ringSize);
	bits = &sys;
	/* No sceMpegStrType has this id, so fallback stays 0 */
	for (i = 0; !fallback && i < d->streamCount; i++) {
		if (streams[i].id == PSS_ID(0)) {
			fallback = streams[i].func;
			arg = streams[i].arg;
		}
	}
	mpeg->skipBytes = 0;
	for (j = 0; j < SEARCH_LIMIT; j++) {
		if (_sysbitNext(bits, 24) == START_CODE_PREFIX) {
			mpeg->skipBytes = bits->position >> 3;
			break;
		}
		_sysbitGet(bits, 8);
		if (bits->position >= size * 8)
			break;
	}
	do {
		if (_sysbitNext(bits, 32) == PACK_START_CODE)
			_pack_header(bits, pack);
		if (_sysbitNext(bits, 32) == MPEG_PROGRAM_END_CODE)
			_sysbitGet(bits, 32);
		while (_sysbitNext(bits, 24) == START_CODE_PREFIX && _sysbitNext(bits, 32) != PACK_START_CODE
		    && _sysbitNext(bits, 32) != MPEG_PROGRAM_END_CODE && bits->position < size * 8 && ok) {
			_PES_packet(d, bits, &pack->packet);
			if (bits->position <= size * 8) {
				for (i = 0; i < d->streamCount; i++) {
					if (streams[i].id == (pack->packet.id & streams[i].mask)) {
						cb.type = sceMpegCbStr;
						cb.header = _sysbitPtr(bits, pack->packet.header);
						cb.data = _sysbitPtr(bits, pack->packet.start);
						cb.len = pack->packet.size;
						cb.pts = pack->packet.pts;
						cb.dts = pack->packet.dts;
						ok = streams[i].func(mpeg, &cb, streams[i].arg);
						break;
					}
				}
				if (i == d->streamCount && fallback) {
					cb.type = sceMpegCbStr;
					cb.header = _sysbitPtr(bits, pack->packet.header);
					cb.data = _sysbitPtr(bits, pack->packet.start);
					cb.len = pack->packet.size;
					cb.pts = pack->packet.pts;
					cb.dts = pack->packet.dts;
					ok = fallback(mpeg, &cb, arg);
				}
				if (ok)
					consumed = bits->position >> 3;
			}
		}
		if (bits->position > size * 8)
			return consumed;
	} while (_sysbitNext(bits, 32) == PACK_START_CODE);
	return consumed;
}

int sceMpegDemuxPss(sceMpeg *mpeg, unsigned char *data, int size)
{
	return sceMpegDemuxPssRing(mpeg, data, size, 0, -1);
}

sceMpegStrCallback sceMpegAddStrCallback(sceMpeg *mpeg, int type, int channel, sceMpegStrCallback func, void *arg)
{
	sceMpegStrCallback previous = 0;
	MpegDecoder *d = mpeg->decoder;
	MpegStream *streams = d->streams;
	StreamId id = _type2id(type, channel);
	int i;

	for (i = 0; i < d->streamCount; i++) {
		if (id == streams[i].id) {
			previous = streams[i].func;
			break;
		}
	}
	if (i < MPEG_MAX_STREAMS) {
		streams[i].id = id;
		streams[i].mask = _strmap[type].mask;
		streams[i].func = func;
		streams[i].arg = arg;
		if (i == d->streamCount)
			d->streamCount++;
	}
	return previous;
}

/* Reads a 33-bit time stamp, split in three parts each followed by a marker bit. */
static unsigned long long readTimestamp(SysBit *bits)
{
	unsigned long long value;

	value = _sysbitGet(bits, 3);
	_sysbitMarker(bits);
	value = value << TIMESTAMP_PART_BITS | _sysbitGet(bits, TIMESTAMP_PART_BITS);
	_sysbitMarker(bits);
	value = value << TIMESTAMP_PART_BITS | _sysbitGet(bits, TIMESTAMP_PART_BITS);
	_sysbitMarker(bits);
	return value;
}

int _pack_header(SysBit *bits, Pack *pack)
{
	unsigned stuffing, i;

	_sysbitGet(bits, 34); /* pack_start_code, '01' */
	pack->scr = readTimestamp(bits);
	pack->scrExtension = _sysbitGet(bits, 9);
	_sysbitGet(bits, 30); /* marker_bit, program_mux_rate, two marker_bits, reserved */
	stuffing = _sysbitGet(bits, 3);
	for (i = 0; i < stuffing; i++)
		_sysbitGet(bits, 8);
	if (_sysbitNext(bits, 32) == SYSTEM_HEADER_START_CODE) {
		pack->systemHeader = 1;
		_system_header(bits, pack);
	} else
		pack->systemHeader = 0;
	return 1;
}

/* Skips the system header: its fixed fields, then the stream_id entries. */
int _system_header(SysBit *bits, Pack *pack)
{
	_sysbitGet(bits, 56); /* system_header_start_code, header_length, marker_bit, rate_bound (7 bits) */
	_sysbitGet(bits, 40); /* rate_bound (15 bits) up to reserved_bits */
	while (_sysbitNext(bits, 1) == 1) /* a stream_id follows: its first bit is set */
		_sysbitGet(bits, 24); /* stream_id, '11', P-STD_buffer_bound_scale, P-STD_buffer_size_bound */
	return 1;
}

/* Reads the header of a PES packet and skips its payload. */
int _PES_packet(MpegDecoder *d, SysBit *bits, PesPacket *packet)
{
	int start, headerLength;
	/* The bits of the optional fields ES_rate, DSM_trick_mode, additional_copy_info and PES_CRC, by their flags */
	unsigned char optionalBits[16] = { 0, 16, 8, 24, 8, 24, 16, 32, 24, 40, 32, 48, 32, 48, 40, 56 };
	int len, stuffing;

	packet->header = bits->position;
	_sysbitGet(bits, 24); /* packet_start_code_prefix */
	packet->id = PACKET_ID(_sysbitGet(bits, 8));
	packet->length = _sysbitGet(bits, 16);
	packet->pts = packet->dts = -1;
	if (packet->id != PACKET_ID(PROGRAM_STREAM_MAP) && packet->id != PACKET_ID(PADDING_STREAM)
	    && packet->id != PACKET_ID(PRIVATE_STREAM_2) && packet->id != PACKET_ID(ECM_STREAM)
	    && packet->id != PACKET_ID(EMM_STREAM) && packet->id != PACKET_ID(PROGRAM_STREAM_DIRECTORY)
	    && packet->id != PACKET_ID(DSMCC_STREAM) && packet->id != PACKET_ID(H222_1_TYPE_E_STREAM)) {
		unsigned timestamps, escr, flags, extension;
		int payload;
		_sysbitGet(bits, 2); /* '10' */
		packet->scrambling = _sysbitGet(bits, 2);
		_sysbitGet(bits, 4); /* priority, data_alignment_indicator, copyright, original_or_copy */
		timestamps = _sysbitGet(bits, 2); /* PTS_DTS_flags */
		escr = _sysbitGet(bits, 1);
		flags = _sysbitGet(bits, 4);
		extension = _sysbitGet(bits, 1);
		headerLength = _sysbitGet(bits, 8);
		start = bits->position;
		if (timestamps & HAS_PTS) {
			_sysbitGet(bits, 4); /* '0010' or '0011' */
			packet->pts = readTimestamp(bits);
		}
		if (timestamps == HAS_PTS_DTS) {
			_sysbitGet(bits, 4); /* '0001' */
			packet->dts = readTimestamp(bits);
		}
		if (escr == 1)
			_sysbitGet(bits, 48);
		if (flags)
			_sysbitGet(bits, optionalBits[flags]);
		if (extension == 1) {
			unsigned privateData, packHeader, sequence, buffer, extension2, i, n;
			privateData = _sysbitGet(bits, 1);
			packHeader = _sysbitGet(bits, 1);
			sequence = _sysbitGet(bits, 1);
			buffer = _sysbitGet(bits, 1);
			_sysbitGet(bits, 3); /* reserved */
			extension2 = _sysbitGet(bits, 1);
			if (privateData == 1) { /* PES_private_data, 128 bits */
				_sysbitGet(bits, 48);
				_sysbitGet(bits, 48);
				_sysbitGet(bits, 32);
			}
			if (packHeader == 1) {
				_Error(d, "pack_header_field_flag needs to be '0' in PS\n");
				return 0;
			}
			if (sequence == 1)
				_sysbitGet(bits, 16);
			if (buffer == 1)
				_sysbitGet(bits, 16);
			if (extension2 == 1) {
				_sysbitMarker(bits);
				n = _sysbitGet(bits, 7);
				for (i = 0; i < n; i++)
					_sysbitGet(bits, 8);
			}
		}
		stuffing = headerLength - ((bits->position - start) >> 3);
		if (stuffing)
			_sysbitJump(bits, stuffing);
		packet->size = payload = packet->length - headerLength - PES_HEADER_FIXED_BYTES;
		packet->start = bits->position;
		if (packet->id == PACKET_ID(PRIVATE_STREAM_1)) {
			packet->id |= _sysbitGet(bits, PRIVATE_ID_BYTES * 8);
			payload -= PRIVATE_ID_BYTES;
		}
		if (payload)
			_sysbitJump(bits, payload);
	} else if (packet->id == PACKET_ID(PROGRAM_STREAM_MAP) || packet->id == PACKET_ID(PRIVATE_STREAM_2)
	    || packet->id == PACKET_ID(ECM_STREAM) || packet->id == PACKET_ID(EMM_STREAM)
	    || packet->id == PACKET_ID(PROGRAM_STREAM_DIRECTORY) || packet->id == PACKET_ID(DSMCC_STREAM)
	    || packet->id == PACKET_ID(H222_1_TYPE_E_STREAM)) {
		len = packet->length;
		if (packet->id == PACKET_ID(PRIVATE_STREAM_2)) {
			packet->id |= _sysbitGet(bits, PRIVATE_ID_BYTES * 8);
			len -= PRIVATE_ID_BYTES;
		}
		if (len)
			_sysbitJump(bits, len);
	} else if (packet->id == PACKET_ID(PADDING_STREAM)) {
		if (packet->length)
			_sysbitJump(bits, packet->length);
	}
	return 1;
}
