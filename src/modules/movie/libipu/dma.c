/*
 * The DMA that feeds the bitstream to the IPU input FIFO: start, stop and resume, and the wait for the IPU.
 */

#include "ipu.h"

void sceIpuStartDMA(IpuDmaEnv *env, void *data, int size)
{
	env->send.ptr = data;
	env->send.len = size;
	ioctl(ps2ipu_fd, PS2IOC_SENDA, &env->send);
}

/* Stops both transfers once the output FIFO is empty and saves the IPU position to resume from. */
void sceIpuStopDMA(IpuDmaEnv *env)
{
	unsigned int ctrl;

	ioctl(ps2ipu_fd, PS2IOC_SENDSTOP, &env->sendStop);
	do {
		ioctl(ps2ipu_fd, PS2IOC_GIPUCTRL, &ctrl);
	} while (ctrl & IPU_CTRL_OFC);
	ioctl(ps2ipu_fd, PS2IOC_RECVSTOP, &env->receiveStop);
	ioctl(ps2ipu_fd, PS2IOC_GIPUBP, &env->bp);
	ioctl(ps2ipu_fd, PS2IOC_GIPUCTRL, &env->ctrl);
	env->savedReceive.ptr = env->receive.ptr;
	env->savedReceive.len = env->receive.len;
	env->savedSend.ptr = env->send.ptr;
	env->savedSend.len = env->send.len;
}

/*
 * Backs up by the quadwords still in the IPU and restores the bit position
 * before resubmitting the remainder of the input packet.
 */
void sceIpuRestartDMA(IpuDmaEnv *env)
{
	unsigned int bp = env->bp;
	unsigned int bitPos = bp & IPU_BP_BP;
	unsigned char *end = (unsigned char *)env->savedSend.ptr + env->savedSend.len;
	unsigned char *resume;
	int size;

	if (env->sendStop.ptr)
		resume = env->sendStop.ptr;
	else
		resume = end;
	resume -= IPU_BP_FIFO_BYTES(bp);
	size = end - resume;
	while (IPU_BUSY())
		;
	ps2ipu_regs[IPU_CMD] = IPU_BCLR | bitPos;
	while (IPU_BUSY())
		;
	sceIpuStartDMA(env, resume, size);
}

/* IPU_SYNC_WAIT waits until the IPU is idle; IPU_SYNC_POLL returns 1 while it is busy. */
int sceIpuSync(int mode, int timeout)
{
	int busy = 0;

	switch (mode) {
	case IPU_SYNC_WAIT:
		while (IPU_BUSY())
			;
		busy = 0;
		break;
	case IPU_SYNC_POLL:
		busy = IPU_BUSY();
		break;
	}
	return busy;
}
