/*
 * Requests of the PS2 Linux device drivers (/dev/ps2*) that the kit's
 * <linux/ps2/dev.h> does not define.
 */

#ifndef PS2DEV_EXT_H
#define PS2DEV_EXT_H

#include <sys/ioctl.h>
#include <linux/ps2/dev.h>

/* Physical addresses of the pages mapped from the device, one word per page. */
#define PS2IOC_PHYSADDR _IO(PS2IOC_MAGIC, 0x80)
/* Starts the DMA chain at ptr on the VPU1 (len is 0). */
#define PS2IOC_SENDCHAIN _IOW(PS2IOC_MAGIC, 0x81, struct ps2_packet)

/* GS privileged registers written by the driver at the next vertical blank. */
struct ps2_gssreg_vb {
	int num;
	struct ps2_gssreg *data;
};
#define PS2IOC_SGSSREG_VB _IOW(PS2IOC_MAGIC, 53, struct ps2_gssreg_vb)

/* The ps2cdvd driver: /dev/ps2cdvd, and /dev/ps2cdvdstat for the disc type. */
#define PS2CDVDIO_GETDISCTYPE _IOR('V', 2, int)
#define PS2CDVDIO_READ _IOW('V', 3, int[3]) /* the first sector, the sector count and the buffer */
#define PS2CDVDIO_RCBYPASSCTL _IOWR('V', 4, int[2]) /* the remote control bypass: on/off in, status out */

#endif
