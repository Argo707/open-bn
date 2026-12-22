/*
 * sndextension.cpp: SndExtension, the sound natives.
 */

#ifndef SNDEXTENSION_H
#define SNDEXTENSION_H

void SndExtension_Init();
void SndExtension_Exit();
void SndExtension_Wait();   /* waits for the driver setup started by SndExtension_Init */
void bnDspInit(); /* sound driver setup and shutdown, also called by the movie module */
void bnDspExit();

extern int g_dspFd;   /* file descriptor of /dev/dsp2, -1 while closed */

#endif
