/*
 * DMA chain of GS packets of the fw framework (fwPk*, fwHig*), built in DMem
 * memory and double-buffered.
 */

#include <stdio.h>
#include <sys/ioctl.h>
#include <linux/ps2/gs.h>
#include <linux/ps2/dev.h>
#include <linux/ps2/ee.h>
#include "lib/ps2dev_ext.h"

#include "ps2gs.h"
#include "ps2vpu.h"
#include "fw.h"
#include "fw_ev.h"
#include "fw_gsdev.h"
#include "fw_pk.h"
#include "dmem.h"

/* The ADDR field of a DMA tag, without the scratchpad bit. */
#define DMA_TAG_ADDR_MASK 0x7fffffff

/* The write pointer is on the last qword of a page. */
#define AT_PAGE_END() (((int)g_fwPkChainWp & g_fwPkChainMask) == g_fwPkChainMask)

/* Links the chain to the next page with a NEXT tag; phys receives the page address. */
#define PUT_NEXT_TAG(phys) \
	{ \
		g_fwPkChainWp[0] = DMA_TAG_ID(PS2_DMATAG_NEXT); \
		phys = DMemGetPhysAddr(g_fwPkDMemInfo, (unsigned int)(g_fwPkChainWp + 4)); \
		g_fwPkChainWp[1] = (int)(phys & DMA_TAG_ADDR_MASK); \
		g_fwPkChainWp[2] = 0; \
		g_fwPkChainWp[3] = 0; \
		g_fwPkChainWp = g_fwPkChainWp + 4; \
	}

/* One qword of packet data. */
struct fwQword {
	unsigned int w0;
	unsigned int w1;
	unsigned int w2;
	unsigned int w3;
};

/* DMA packer mode, also read by fwHigIsAfterKick. */
int DMA_postkick;

static pthread_mutex_t g_fwPkMutex;
static struct DMemInfo *g_fwPkDMemInfo;

/* One half of the chain buffer: g_fwPkWriteHalf is being written, the other one is kicked. */
struct fwPkChainBuf {
	/* 0x00 */ int cur; /* unused, but part of the layout */
	/* 0x04 */ void *base;
};
static struct DMemContRange g_fwPkCont; /* unused, but part of the layout */
static int g_fwPkPageShift;
static void *g_fwPkChainStart;
static int *g_fwPkChainWp;
static int g_fwPkHalfSize;
static int g_fwPkChainMask; /* page size - 16, for AT_PAGE_END() */
static void *g_fwPkChainEnd;
static int g_fwPkHalfDwords; /* unused, but part of the layout */
static struct fwPkChainBuf *g_fwPkCurBuf;
static struct fwPkChainBuf g_fwPkChainBuf[2];
static void *g_fwPkDrawStart; /* unused, but part of the layout */
static void *g_fwPkDrawWp; /* unused, but part of the layout */
static int g_fwPkChainCount; /* unused, but part of the layout */

static int g_fwPkReadyFlag = 0;
static int g_fwPkWriteHalf = 0;

/* Header qword queued by fwPkAddDmaChain_withCont/withRef: two zero words and two VIF
 * codes, the last (DIRECT) takes the length in qwords. */
typedef struct {
	unsigned int pad[2];
	unsigned int vif0;
	unsigned int direct;
} fwPkTagHeader;
static fwPkTagHeader g_fwPkContHeader = { { 0 }, PS2_VIF_SET_CODE(0, 0, PS2_VIF_FLUSH, 0),
	PS2_VIF_SET_CODE(0, 0, PS2_VIF_DIRECT, 0) };
static fwPkTagHeader g_fwPkRefHeader = { { 0 }, 0, 0 };

/* Qwords added to a reference in the room check: 6 more tags with 4 KB pages. */
#define CHECK_MARGIN_QWC 1536

static int fwPk_checkLen(unsigned int nqw);
static int fwPk_kickImpl(int fd, void *handleUnused);
static int fwPk_addChain(int mode, unsigned int phys, unsigned int count, unsigned int *vif);
static int fwPk_setupChainEnd(void *end);

/* Builds in place the GIF packet that writes 0 to the GS FINISH register: an A+D
 * GIFtag (NLOOP 1, EOP 1, NREG 1, REGS0 AD) and the data/address pair
 * (0, PS2_GS_FINISH). */
void _ps2_gs_set_finish(ps2_gs_finish *p)
{
	PS2_GIFTAG_CLEAR_TAG(&p->giftag);
	p->giftag.NLOOP = 1;
	p->giftag.EOP = 1;
	p->giftag.NREG = 1;
	p->giftag.REGS0 = PS2_GIFTAG_REGS_AD;
	p->finish.pad00 = 0;
	p->finishaddr = PS2_GS_FINISH;
}

/* Sets the mode of the DMA packer (DMA_postkick) and returns it. */
int fwPkSetBufMode(int mode)
{
	DMA_postkick = mode;
	return mode;
}

int fwPkCheckBufMode(void)
{
	return DMA_postkick;
}

int fwHigIsAfterKick(void)
{
	return DMA_postkick;
}

/* Ready flag, read under the packer mutex. */
int fwPkCheckReady(void)
{
	int result;

	pthread_mutex_lock(&g_fwPkMutex);
	result = g_fwPkReadyFlag;
	pthread_mutex_unlock(&g_fwPkMutex);
	return result;
}

/* Waits for the GS FINISH event between the PreGsSync and PostGsSync callbacks,
 * then runs a pending framebuffer dump. */
int fwPkWaitDma(void)
{
	int result;

	fwExecCallBack_PreGsSync();
	result = fwEvSyncWait(PS2EV_N_FINISH, 1);
	fwExecCallBack_PostGsSync();
	_fwGsStoreImage_cb();
	return result;
}

/* Makes drawBuf the draw kick base, applies its half-pixel offset and kicks the closed
 * half of the chain buffer on the VPU1; -1 if drawBuf < 0. */
int fwPkKickChainBuf(void *handle, int drawBuf)
{
	int kickBase;
	int fd;

	if (drawBuf >= 0) {
		fwGsSetKickBaseDrawBuf(drawBuf);
		kickBase = fwGsGetKickBaseDrawBuf();
		fwGsSetHalfOffset(kickBase, 0, 0, 0);

		fd = ps2_vpu_fd(g_vpu1);
		return fwPk_kickImpl(fd, handle);
	}
	return -1;
}

/* These two do nothing. */
int fwHigAddDmaPacketUsingCall(void *pkt, void *addr, int qwc, void (*call)(void))
{}

int fwHigAddDmaPacketUsingRef(void *pkt, void *addr, int qwc)
{}

/* Queues the header qword (VIF FLUSH, then a DIRECT of nqw qwords) and the nqw qwords
 * of data as CNT blocks; -1 if they do not fit. */
int fwPkAddDmaChain_withCont(void *data, int nqw)
{
	int used = (int)g_fwPkChainWp - (int)g_fwPkChainStart;
	int avail = g_fwPkHalfSize - used;
	int need = (nqw + 6) * 16;

	if (need >= avail) {
		printf("warning fwpkt: buffer full!!\n");
		return -1;
	}
	g_fwPkContHeader.direct = PS2_VIF_SET_CODE((unsigned int)nqw, 0, PS2_VIF_DIRECT, 0);
	fwPkAddDmaChain_withCont_setVif(&g_fwPkContHeader, 1, 0, 0);
	fwPkAddDmaChain_withCont_setVif(data, nqw, 0, 0);
	return 0;
}

/* Copies nqw qwords of data into CNT blocks, split with a NEXT tag at each page end;
 * the last tag carries the two VIF codes of the caller. */
int fwPkAddDmaChain_withCont_setVif(void *data, int nqw, unsigned int vif1, unsigned int vif2)
{
	int *hdr;
	unsigned int phys;
	int n;
	struct fwQword *src = (struct fwQword *)data;

	if (g_fwPkHalfSize - ((int)g_fwPkChainWp - (int)g_fwPkChainStart) <= (nqw + 3) * 16) {
		printf("warning fwpkt: buffer full!!\n");
		return -1;
	}
	if (AT_PAGE_END())
		PUT_NEXT_TAG(phys);
	hdr = g_fwPkChainWp;
	g_fwPkChainWp = hdr + 4;
	while (nqw != 0) {
		int *dst;

		if (AT_PAGE_END()) {
			hdr[0] = ((((int)g_fwPkChainWp - (int)hdr) >> 4) - 1) | DMA_TAG_ID(PS2_DMATAG_CNT);
			hdr[1] = 0;
			hdr[2] = 0;
			hdr[3] = 0;
			n = ((int)g_fwPkChainWp - (int)hdr) >> 4;
			if (n != 1)
				hdr[3] = PS2_VIF_SET_CODE(n - 1, 0, PS2_VIF_DIRECT, 0);
			PUT_NEXT_TAG(phys);
			hdr = g_fwPkChainWp;
			g_fwPkChainWp = g_fwPkChainWp + 4;
		} else {
			dst = g_fwPkChainWp;
			dst[3] = src->w3;
			dst[2] = src->w2;
			dst[1] = src->w1;
			dst[0] = src->w0;
			nqw--;
			src++;
			g_fwPkChainWp = g_fwPkChainWp + 4;
		}
	}
	hdr[0] = ((((int)g_fwPkChainWp - (int)hdr) >> 4) - 1) | DMA_TAG_ID(PS2_DMATAG_CNT);
	hdr[1] = 0;
	hdr[2] = (int)vif1;
	hdr[3] = (int)vif2;
	return 0;
}

/* Queues a DMA CALL tag to the physical address of addr in its DMem region. */
int fwPkAddDmaChain_withCall(void *addr)
{
	struct DMemInfo *info = DMemFindHitArea((int)addr);
	unsigned int phys;

	if (!info)
		return -1;
	if (fwPk_checkLen(1) < 0)
		return -1;
	phys = DMemGetPhysAddr(info, (unsigned int)addr);
	fwPk_addChain(PS2_DMATAG_CALL, phys, 0, 0);
	return 0;
}

/* As withCall, but phys is already a physical address. */
int fwPkAddDmaChain_withCall_physAddr(unsigned int phys)
{
	if (fwPk_checkLen(CHECK_MARGIN_QWC + 1) < 0)
		return -1;
	fwPk_addChain(PS2_DMATAG_CALL, phys, 0, 0);
	return 0;
}

/* Queues the header qword as a CNT block, then the data by reference (REF). */
int fwPkAddDmaChain_withRef(void *data, int nqw)
{
	g_fwPkRefHeader.direct = PS2_VIF_SET_CODE((unsigned int)nqw, 0, PS2_VIF_DIRECT, 0);
	if (fwPk_checkLen(nqw + CHECK_MARGIN_QWC) < 0)
		return -1;
	fwPkAddDmaChain_withCont_setVif(&g_fwPkRefHeader, 1, 0, 0);
	fwPkAddDmaChain_withRef_setVif(data, nqw, 0, 0);
	return 0;
}

/* Queues nqw qwords at data by reference, one REF tag per physically contiguous run.
 * vif1, if non-zero, is the first VIF code of the first tag; vif2 sets the second
 * one of each tag (see fwPk_addChain). */
int fwPkAddDmaChain_withRef_setVif(void *data, unsigned int nqw, int vif1, unsigned int vif2)
{
	struct DMemInfo *info;
	struct DMemContRange cont;
	unsigned int vif = vif2;
	unsigned int addr = (unsigned int)data;
	unsigned int phys;
	int r;

	info = DMemFindHitArea((int)addr);
	if (info == 0 || fwPk_checkLen(nqw) < 0)
		return -1;
	phys = DMemGetPhysAddr(info, addr);
	cont.qwc = 0;
	cont.qwc_left = nqw;
	for (;;) {
		DMemCheckContinuous(info, &cont, addr, cont.qwc_left);
		r = fwPk_addChain(PS2_DMATAG_REF, phys, cont.qwc, &vif);
		if (vif1 != 0) {
			g_fwPkChainWp[-2] = vif1; /* word 2 of the tag just written */
			vif1 = 0;
		}
		if (r < 0)
			break;
		addr = cont.next_addr;
		if (cont.qwc_left == 0)
			break;
		phys = cont.phys_addr;
	}
	return 0;
}

/* Room for the tags of a reference to nqw qwords: one tag qword per page they span,
 * plus 3. Returns 0 if they fit, else warns and returns -1. */
static int fwPk_checkLen(unsigned int nqw)
{
	if (((((int)(nqw << 4) >> g_fwPkPageShift) + 3) << 4)
	    >= g_fwPkHalfSize - ((char *)g_fwPkChainWp - (char *)g_fwPkChainStart)) {
		printf("warning fwpkt: buffer full!!\n");
		return -1;
	}
	return 0;
}

/* Under the packer mutex takes the ready state, clears the FINISH event counters and
 * starts the half just closed; returns the ready state, or -1 if the ioctl fails. */
static int fwPk_kickImpl(int fd, void *handleUnused)
{
	int oldFlag, writeHalf, idx, result;
	struct ps2_packet pkt;

	pthread_mutex_lock(&g_fwPkMutex);
	oldFlag = g_fwPkReadyFlag;
	writeHalf = g_fwPkWriteHalf;
	g_fwPkReadyFlag = 0;
	idx = 1 - writeHalf;

	fwEvClearCounterAll(PS2EV_N_FINISH);

	pkt.len = 0;
	pkt.ptr = g_fwPkChainBuf[idx].base;
	result = ioctl(fd, PS2IOC_SENDCHAIN, &pkt);

	if (!(result > -1))
		oldFlag = -1;

	pthread_mutex_unlock(&g_fwPkMutex);
	return oldFlag;
}

/* Writes a CALL or REF tag of count qwords at phys, after a NEXT tag at a page end.
 * With vif, its second VIF code comes from *vif: a DIRECT of count qwords for DIRECT and
 * DIRECTHL, UNPACK with NUM = count (and *vif advanced by count), any other code as is. */
static int fwPk_addChain(int mode, unsigned int phys, unsigned int count, unsigned int *vif)
{
	unsigned int nextPhys;

	if (AT_PAGE_END())
		PUT_NEXT_TAG(nextPhys);

	switch (mode) {
	case PS2_DMATAG_CALL:
		g_fwPkChainWp[0] = (int)(count | DMA_TAG_ID(PS2_DMATAG_CALL));
		g_fwPkChainWp[1] = (int)phys;
		g_fwPkChainWp[2] = 0;
		g_fwPkChainWp[3] = 0;
		break;

	case PS2_DMATAG_REF:
	default:
		g_fwPkChainWp[0] = (int)(count | DMA_TAG_ID(PS2_DMATAG_REF));
		g_fwPkChainWp[1] = (int)(phys & DMA_TAG_ADDR_MASK);
		g_fwPkChainWp[2] = 0;
		g_fwPkChainWp[3] = 0;
		break;
	}

	if (vif != 0) {
		int cmd = (int)*vif >> 24;

		switch (cmd) {
		case PS2_VIF_DIRECT:
		case PS2_VIF_DIRECTHL:
			g_fwPkChainWp[3] = (int)PS2_VIF_SET_CODE(count, 0, PS2_VIF_DIRECT, 0);
			break;

		case PS2_VIF_UNPACK:
			g_fwPkChainWp[3] = (int)((*vif & 0xff00ffff) | (count << 16));
			*vif = *vif + count;
			break;

		default:
			g_fwPkChainWp[3] = (int)*vif;
			break;
		}
	}

	g_fwPkChainWp = g_fwPkChainWp + 4;
	return 0;
}

/* Builds the chain end: a qword with a VIF DIRECT of 2 qwords, then the FINISH packet. */
static int fwPk_setupChainEnd(void *end)
{
	int *p = (int *)end;

	_ps2_gs_set_finish((ps2_gs_finish *)(p + 4));
	p[2] = 0;
	p[1] = 0;
	p[0] = 0;
	p[3] = PS2_VIF_SET_CODE(2, 0, PS2_VIF_DIRECT, 0);
	return 0;
}

/* Splits the DMem area at base into the two 16-byte aligned halves of the chain buffer
 * (size / 2 - 48 bytes each), puts the chain end after them and starts the first half. */
int fwPkInitChainBuf(void *base, int size, int mode)
{
	struct DMemInfo *info;
	struct fwPkChainBuf *e;
	int half;
	char *buf1;
	char *end;
	int unit;

	half = size / 2 - 48;
	info = DMemFindHitArea((int)base);
	fwPkSetBufMode(mode);
	buf1 = (char *)((((int)base + half) + 15) & -16);
	end = (char *)((((int)buf1 + half) + 15) & -16);
	g_fwPkHalfDwords = (int)((unsigned int)half >> 3);
	g_fwPkHalfSize = (int)(((unsigned int)half >> 4) << 4);
	g_fwPkChainMask = info->page_size - 16;
	g_fwPkDMemInfo = info;
	g_fwPkPageShift = info->page_shift;
	g_fwPkWriteHalf = 0;
	g_fwPkChainBuf[0].base = base;
	g_fwPkChainBuf[1].base = buf1;
	g_fwPkChainEnd = end;
	fwPk_setupChainEnd(end);
	unit = 16;
	g_fwPkChainCount = 0;
	e = &g_fwPkChainBuf[g_fwPkWriteHalf];
	g_fwPkCurBuf = e;
	g_fwPkDrawStart = e->base;
	e->cur = 0;
	g_fwPkDrawWp = e->base;
	DMemCheckContinuous(g_fwPkDMemInfo, &g_fwPkCont, g_fwPkDMemInfo->virt_base, size / unit);
	g_fwPkChainStart = g_fwPkChainBuf[g_fwPkWriteHalf].base;
	g_fwPkChainWp = (int *)g_fwPkChainStart;
	return 0;
}

/* Clears the chain buffer state. */
void fwPkReleaseChainBuf(void)
{
	g_fwPkWriteHalf = 0;
	g_fwPkDMemInfo = 0;
	g_fwPkChainWp = 0;
	g_fwPkChainBuf[0].base = 0;
	g_fwPkChainBuf[1].base = 0;
	g_fwPkCurBuf = 0;
	/* NOTE: bug: writes through g_fwPkCurBuf right after clearing it. */
	g_fwPkCurBuf->base = 0;
	g_fwPkDrawStart = 0;
	g_fwPkDrawWp = 0;
	g_fwPkCurBuf->cur = 0;
	g_fwPkChainCount = 0;
}

/* Closes the half being written (a REF to the chain end, then an END tag) and, under
 * the mutex, marks it ready and starts writing the other half. */
int fwPkFlipChainBuf(void)
{
	unsigned int phys;
	struct DMemInfo *info;
	struct fwPkChainBuf *e;
	int idx;

	fwPkAddDmaChain_withRef_setVif(g_fwPkChainEnd, 3, 0, 0);
	if (AT_PAGE_END())
		PUT_NEXT_TAG(phys);
	g_fwPkChainWp[0] = DMA_TAG_ID(PS2_DMATAG_END);
	g_fwPkChainWp[1] = 0;
	g_fwPkChainWp[2] = 0;
	g_fwPkChainWp[3] = 0;
	g_fwPkChainWp = g_fwPkChainWp + 4;
	pthread_mutex_lock(&g_fwPkMutex);
	g_fwPkReadyFlag = 1;
	g_fwPkChainCount = 0;
	info = g_fwPkDMemInfo;
	idx = 1 - g_fwPkWriteHalf;
	g_fwPkWriteHalf = idx;
	e = &g_fwPkChainBuf[idx];
	g_fwPkCurBuf = e;
	g_fwPkDrawStart = e->base;
	e->cur = 0;
	g_fwPkDrawWp = e->base;
	DMemCheckContinuous(info, &g_fwPkCont, info->virt_base, info->size >> 4);
	g_fwPkChainStart = g_fwPkChainBuf[g_fwPkWriteHalf].base;
	g_fwPkChainWp = (int *)g_fwPkChainStart;
	pthread_mutex_unlock(&g_fwPkMutex);
	return 0;
}
