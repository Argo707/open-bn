/*
 * Real-time clock and IOP memory.
 */

#include <stdio.h>
#include <string.h>
#include "iopctype.h"
#include "pfs.h"

#define BCD2DEC(x)          (((x) >> 4) * 10 + ((x) & 0xf))

/* the last date read from the clock; until then, 2000-03-04 05:06:07 */
static pfs_datetime_t lastDate = { 0, 7, 6, 5, 4, 3, 2000 };

int SetDate(pfs_datetime_t *date)
{
	sceCdCLOCK clock;

	if (sceCdReadClock(&clock) && !clock.stat) {
		lastDate.sec = BCD2DEC(clock.second);
		lastDate.min = BCD2DEC(clock.minute);
		lastDate.hour = BCD2DEC(clock.hour);
		lastDate.day = BCD2DEC(clock.day);
		lastDate.month = BCD2DEC(clock.month);
		lastDate.year = BCD2DEC(clock.year) + 2000; /* the clock keeps two digits */
	}
	*date = lastDate;
	return 0;
}

void *Malloc(int size)
{
	int state;
	void *ptr;

	CpuSuspendIntr(&state);
	ptr = AllocSysMemory(ALLOC_FIRST, size, NULL);
	CpuResumeIntr(state);
	return ptr;
}

void Free(void *ptr)
{
	int state;

	CpuSuspendIntr(&state);
	FreeSysMemory(ptr);
	CpuResumeIntr(state);
}

#define ROW_BYTES 16
#define HEX_WIDTH 3 /* "%02x " */

void ShowSector(const void *buf)
{
	const u_char *data = buf;
	char hex[ROW_BYTES * HEX_WIDTH + 1], text[ROW_BYTES + 1];
	int row, col;

	text[ROW_BYTES] = 0;
	for (row = 0; row < SECTOR_SIZE / ROW_BYTES; row++) {
		char *dest;

		memset(hex, 0, sizeof(hex));
		dest = hex;
		for (col = 0; col < ROW_BYTES; col++) {
			const u_char *byte = data + (col + row * ROW_BYTES);

			sprintf(dest, "%02x ", *byte);
			dest += HEX_WIDTH;
			text[col] = *byte < 128 && (look_ctype_table(*byte) & (_P | _N | _U | _L)) ? *byte : '.';
		}
		printf("%s%s\n", hex, text);
	}
}

u_int Log2(u_int size, u_int unit)
{
	u_int shift = 0;

	while (size != (unit << shift))
		shift++;
	return shift;
}
