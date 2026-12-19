/*
 * fwEv*: event handling and the sync thread of the fw framework (fw_ev.c).
 */

#ifndef FW_EV_H
#define FW_EV_H

/* The handles are the event numbers PS2EV_N_* of the kit. */
#include <linux/ps2/dev.h>

#ifdef __cplusplus
extern "C" {
#endif

/* `callback` is a void (*)(void) passed as an int; 0 is none. */
int fwEvRegistCbfunc(int handle, int callback);
int fwEvReleaseCbfunc(int handle, int callback);
int fwEvRegistHandle(int handle, int mode, int unused);
int fwEvReleaseHandle(int handle);
int fwEvClearCounter(int handle);
int fwEvClearCounterAll(int handle);
int fwEvSetSyncCount(int handle, int count);
int fwEvSyncWait(int handle, int keepExcess);
int fwEvStartThread(void);
int fwEvFinishThread(void);

#ifdef __cplusplus
}
#endif

#endif
