/*
 * PsIIlibipu: the IPU, the image processing unit of the EE that decodes MPEG macroblocks, through /dev/ps2ipu.
 * Its registers, its commands and the DMA towards its input FIFO.
 */

#ifndef IPU_H
#define IPU_H

#include <sys/ioctl.h>
#include <linux/ps2/dev.h>

/*
 * /dev/ps2ipu maps the IPU registers in its first page and the two FIFOs in the second; the macros below
 * are word indices into ps2ipu_regs.
 */
#define IPU_MAP_SIZE 8192
#define IPU_CMD 0 /* command; reading the 64-bit register gives BUSY in bit 63 and the result in bits 31..0 */
#define IPU_CTRL 4
#define IPU_BP 8 /* bitstream position of the input FIFO */
#define IPU_OUT_FIFO (0x1000 / 4)
#define IPU_IN_FIFO (0x1010 / 4)

#define QWORD_SIZE 16 /* bytes in a quadword: an entry of the IPU FIFOs, a DMA tag, a GIF word */
#define QWORD_WORDS (QWORD_SIZE / 4)
#define QWORD_SHIFT 4

/* IPU_CTRL */
#define IPU_CTRL_IFC 0x0000000f /* quadwords in the input FIFO */
#define IPU_CTRL_OFC 0x000000f0 /* quadwords in the output FIFO */
#define IPU_CTRL_ECD 0x00004000 /* error code detected in the bitstream */
#define IPU_CTRL_IDP_SHIFT 16   /* intra DC precision, 2 bits */
#define IPU_CTRL_IDP (3 << IPU_CTRL_IDP_SHIFT)
#define IPU_CTRL_AS_SHIFT 20 /* alternate scan */
#define IPU_CTRL_AS (1 << IPU_CTRL_AS_SHIFT)
#define IPU_CTRL_IVF_SHIFT 21 /* intra VLC format */
#define IPU_CTRL_IVF (1 << IPU_CTRL_IVF_SHIFT)
#define IPU_CTRL_QST_SHIFT 22 /* quantizer scale type */
#define IPU_CTRL_QST (1 << IPU_CTRL_QST_SHIFT)
#define IPU_CTRL_MP1_SHIFT 23 /* MPEG-1 bitstream */
#define IPU_CTRL_MP1 (1 << IPU_CTRL_MP1_SHIFT)
#define IPU_CTRL_PCT_SHIFT 24 /* picture coding type, 3 bits */
#define IPU_CTRL_PCT (7 << IPU_CTRL_PCT_SHIFT)
#define IPU_CTRL_RST 0x40000000 /* written: reset the IPU */
#define IPU_CTRL_BUSY_SHIFT 31
#define IPU_CTRL_BUSY 0x80000000
/* 1 while the IPU executes a command, from a value of IPU_CTRL or from the register */
#define IPU_CTRL_IS_BUSY(ctrl) ((unsigned int)(ctrl) >> IPU_CTRL_BUSY_SHIFT)
#define IPU_BUSY() IPU_CTRL_IS_BUSY(ps2ipu_regs[IPU_CTRL])

/* IPU_BP: the bit position in the first quadword and the quadwords held in the FIFO and in its 2-qword buffer */
#define IPU_BP_BP 0x7f
#define IPU_BP_IFC_SHIFT 8
#define IPU_BP_IFC 0xf
#define IPU_BP_FP_SHIFT 16
#define IPU_BP_FP 0x3
/* The bytes the IPU holds in its input FIFO and its buffer, from a value of IPU_BP */
#define IPU_BP_FIFO_BYTES(bp) \
	(((((bp) >> IPU_BP_FP_SHIFT) & IPU_BP_FP) + (((bp) >> IPU_BP_IFC_SHIFT) & IPU_BP_IFC)) * QWORD_SIZE)

/* IPU commands: the code in bits 31..28, the parameters below it */
#define IPU_BCLR 0x00000000 /* clear the input FIFO; bits 6..0: the bit position of the first quadword */
#define IPU_IDEC 0x10000000
#define IPU_BDEC 0x20000000 /* decode one macroblock into the output FIFO */
#define IPU_BDEC_MBI_SHIFT 27 /* intra macroblock */
#define IPU_BDEC_DCR_SHIFT 26 /* reset the DC predictors */
#define IPU_BDEC_DT_SHIFT 25  /* field DCT */
#define IPU_BDEC_QSC_SHIFT 16 /* quantizer_scale_code, 5 bits */
#define IPU_VDEC 0x30000000   /* decode one variable-length code */
#define IPU_VDEC_TBL_SHIFT 26
#define IPU_FDEC 0x40000000 /* bits 5..0: skip that many bits, then read the next 32 */
#define IPU_SETIQ 0x50000000 /* load a quantizer matrix from the input FIFO */
#define IPU_SETIQ_NON_INTRA 0x08000000
#define IPU_SETVQ 0x60000000 /* load the color lookup table of VQ */
#define IPU_CSC 0x70000000   /* bits 10..0: the number of macroblocks to convert to RGB32 */
#define IPU_PACK 0x80000000
#define IPU_SETTH 0x90000000 /* set the transparency thresholds of CSC */

/* The tables of IPU_VDEC */
#define IPU_VDEC_MBAI 0 /* macroblock_address_increment */
#define IPU_VDEC_MBTYPE 1
#define IPU_VDEC_MV 2 /* motion_code */
#define IPU_VDEC_DMV 3

/* The state of the DMA towards the IPU input FIFO, kept to stop the transfer and resume it later. */
typedef struct {
	struct ps2_packet send;
	struct ps2_packet receive;
	struct ps2_packet savedReceive;
	struct ps2_packet savedSend;
	struct ps2_pstop receiveStop;
	struct ps2_pstop sendStop;
	unsigned int bp;
	unsigned int ctrl;
} IpuDmaEnv;

/* The modes of sceIpuSync */
#define IPU_SYNC_WAIT 0
#define IPU_SYNC_POLL 1

extern int ps2ipu_fd;
extern volatile unsigned int *ps2ipu_regs;

/* init.c */
void sceIpuInit(void);

/* dma.c */
void sceIpuStartDMA(IpuDmaEnv *env, void *data, int size);
void sceIpuStopDMA(IpuDmaEnv *env);
void sceIpuRestartDMA(IpuDmaEnv *env);
int sceIpuSync(int mode, int timeout);

#endif
