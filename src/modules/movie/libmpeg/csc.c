/*
 * Converts a decoded picture to RGB32 with the IPU color space conversion.
 */

#include "decoder.h"

#define CSC_MAX_MBS 1023 /* macroblocks converted by one IPU_CSC */

/*
 * Sends the macroblocks of the picture to the IPU and receives them as RGB32 in the image buffer. The input
 * DMA of the bitstream is stopped meanwhile.
 */
void _csc_storeRefImage(MpegDecoder *d, MpegRef *ref)
{
	int remaining = ref->mbWidth * ref->mbHeight;
	sceMpegCbData cb;
	struct ps2_packet packet;

	_waitIpuIdle(d);
	cb.type = sceMpegCbStopDMA;
	_dispatchMpegCallback(d->owner, &cb);
	if (ps2ipu_regs[IPU_CTRL] & IPU_CTRL_ECD)
		ps2ipu_regs[IPU_CTRL] = IPU_CTRL_RST;
	while (IPU_BUSY())
		;
	_sendIpuCommand(d, IPU_BCLR);
	while (IPU_BUSY())
		;
	packet.ptr = ref->data;
	packet.len = remaining * MB_BYTES;
	ioctl(ps2ipu_fd, PS2IOC_SENDA, &packet);
	packet.ptr = d->image;
	packet.len = remaining * MB_RGB32_SIZE;
	ioctl(ps2ipu_fd, PS2IOC_RECVA, &packet);
	while (remaining > 0) {
		int count = remaining <= CSC_MAX_MBS ? remaining : CSC_MAX_MBS;
		remaining -= count;
		ps2ipu_regs[IPU_CMD] = IPU_CSC | count;
		cb.type = sceMpegCbBackground;
		_dispatchMpegCallback(d->owner, &cb);
		while (IPU_BUSY())
			;
	}
	ioctl(ps2ipu_fd, PS2IOC_RECVQCT, 1);
	cb.type = sceMpegCbRestartDMA;
	_dispatchMpegCallback(d->owner, &cb);
}
