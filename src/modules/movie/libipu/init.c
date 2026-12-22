/*
 * Opens /dev/ps2ipu, maps its registers and resets the IPU with the default quantizer matrices and VQ table.
 */

#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
#include "ipu.h"

int ps2ipu_fd = -1;
volatile unsigned int *ps2ipu_regs;
static char libraryId[] = "PsIIlibipu  ....";

/* One qword of the IPU FIFO. */
typedef struct {
	unsigned int w[4];
} __attribute__((aligned(16))) IpuFifoPacket;

/*
 * The packets sceIpuInit writes to the IPU input FIFO, ten writes from seven
 * packets: quantizers holds the default intra quantizer matrix of MPEG (the
 * same in MPEG-1 and MPEG-2) in zigzag order (packets 0-3) and the flat
 * non-intra matrix (packet 4, written four times); vqClut holds the color
 * lookup table of VQ (16 RGB555 colors).
 */
static IpuFifoPacket quantizers[5] = {
	{ { 0x13101008, 0x16161310, 0x16161616, 0x1b1a181a } },
	{ { 0x1a1a1b1b, 0x1b1b1a1a, 0x1d1d1d1b, 0x1d222222 } },
	{ { 0x1b1b1d1d, 0x20201d1d, 0x26252222, 0x22232325 } },
	{ { 0x28262623, 0x30302828, 0x38382e2e, 0x5345453a } },
	{ { 0x10101010, 0x10101010, 0x10101010, 0x10101010 } },
};
static IpuFifoPacket vqClut[2] = {
	{ { 0x04210000, 0x03e00842, 0x14a51084, 0x1ce718c6 } },
	{ { 0x2529001f, 0x7c00294a, 0x35ad318c, 0x39ce7fff } },
};

void sceIpuInit(void)
{
	IpuFifoPacket fifo;
	int cmd;

	if (ps2ipu_fd < 0) {
		ps2ipu_fd = open(PS2_DEV_IPU, O_RDWR);
		if (ps2ipu_fd < 0) {
			perror(PS2_DEV_IPU);
			ps2ipu_fd = -1;
			return;
		}
		ps2ipu_regs =
		    (volatile unsigned int *)mmap(0, IPU_MAP_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, ps2ipu_fd, 0);
		if (ps2ipu_regs == MAP_FAILED) {
			perror(PS2_DEV_IPU);
			close(ps2ipu_fd);
			ps2ipu_fd = -1;
			return;
		}
	}

	/* Each command is followed by a wait until the IPU is idle */
	cmd = IPU_CTRL_RST;
	ioctl(ps2ipu_fd, PS2IOC_SIPUCTRL, &cmd);
	do {
		ioctl(ps2ipu_fd, PS2IOC_GIPUCTRL, &cmd);
	} while (IPU_CTRL_IS_BUSY(cmd));
	cmd = IPU_BCLR;
	ioctl(ps2ipu_fd, PS2IOC_SIPUCMD, &cmd);
	do {
		ioctl(ps2ipu_fd, PS2IOC_GIPUCTRL, &cmd);
	} while (IPU_CTRL_IS_BUSY(cmd));

	fifo = quantizers[0];
	ioctl(ps2ipu_fd, PS2IOC_SIPUFIFO, &fifo);
	fifo = quantizers[1];
	ioctl(ps2ipu_fd, PS2IOC_SIPUFIFO, &fifo);
	fifo = quantizers[2];
	ioctl(ps2ipu_fd, PS2IOC_SIPUFIFO, &fifo);
	fifo = quantizers[3];
	ioctl(ps2ipu_fd, PS2IOC_SIPUFIFO, &fifo);
	fifo = quantizers[4];
	ioctl(ps2ipu_fd, PS2IOC_SIPUFIFO, &fifo);
	ioctl(ps2ipu_fd, PS2IOC_SIPUFIFO, &fifo);
	ioctl(ps2ipu_fd, PS2IOC_SIPUFIFO, &fifo);
	ioctl(ps2ipu_fd, PS2IOC_SIPUFIFO, &fifo);

	cmd = IPU_SETIQ;
	ioctl(ps2ipu_fd, PS2IOC_SIPUCMD, &cmd);
	do {
		ioctl(ps2ipu_fd, PS2IOC_GIPUCTRL, &cmd);
	} while (IPU_CTRL_IS_BUSY(cmd));
	cmd = IPU_SETIQ | IPU_SETIQ_NON_INTRA;
	ioctl(ps2ipu_fd, PS2IOC_SIPUCMD, &cmd);
	do {
		ioctl(ps2ipu_fd, PS2IOC_GIPUCTRL, &cmd);
	} while (IPU_CTRL_IS_BUSY(cmd));

	fifo = vqClut[0];
	ioctl(ps2ipu_fd, PS2IOC_SIPUFIFO, &fifo);
	fifo = vqClut[1];
	ioctl(ps2ipu_fd, PS2IOC_SIPUFIFO, &fifo);

	cmd = IPU_SETVQ;
	ioctl(ps2ipu_fd, PS2IOC_SIPUCMD, &cmd);
	do {
		ioctl(ps2ipu_fd, PS2IOC_GIPUCTRL, &cmd);
	} while (IPU_CTRL_IS_BUSY(cmd));
	cmd = IPU_SETTH;
	ioctl(ps2ipu_fd, PS2IOC_SIPUCMD, &cmd);
	do {
		ioctl(ps2ipu_fd, PS2IOC_GIPUCTRL, &cmd);
	} while (IPU_CTRL_IS_BUSY(cmd));

	cmd = IPU_CTRL_RST;
	ioctl(ps2ipu_fd, PS2IOC_SIPUCTRL, &cmd);
	do {
		ioctl(ps2ipu_fd, PS2IOC_GIPUCTRL, &cmd);
	} while (IPU_CTRL_IS_BUSY(cmd));
	cmd = IPU_BCLR;
	ioctl(ps2ipu_fd, PS2IOC_SIPUCMD, &cmd);
	do {
		ioctl(ps2ipu_fd, PS2IOC_GIPUCTRL, &cmd);
	} while (IPU_CTRL_IS_BUSY(cmd));
}
