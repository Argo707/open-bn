/*
 * The control panel drawn over the movie: seven buttons, a progress bar and an hh:mm:ss clock,
 * faded in and out, sent as a DMA chain that the caller adds to its frame.
 */

#ifndef MOVIE_GUI_H
#define MOVIE_GUI_H

#ifdef __cplusplus
extern "C" {
#endif

/* The buttons of the panel, left to right. */
enum {
	GUI_BUTTON_SLOW_REVERSE,
	GUI_BUTTON_SLOW_FORWARD,
	GUI_BUTTON_FAST_REVERSE,
	GUI_BUTTON_FAST_FORWARD,
	GUI_BUTTON_PLAY,
	GUI_BUTTON_PAUSE,
	GUI_BUTTON_STOP,
	GUI_BUTTON_COUNT
};
#define GUI_BUTTON_NONE (-1)

/* The actions of movieguiUpdate. */
enum {
	GUI_ACTION_NONE,
	GUI_ACTION_CURSOR_RIGHT,
	GUI_ACTION_CURSOR_LEFT,
	GUI_ACTION_FLASH, /* flash the button */
	GUI_ACTION_NOP,   /* accepted, does nothing */
	GUI_ACTION_PRESS, /* draw the button pressed in this frame */
	GUI_ACTION_HIDE,  /* fade the panel out */
	GUI_ACTION_SHOW   /* fade the panel in */
};

/* The bits of movieguiIsAnim. */
#define GUI_ANIM_FLASH 1
#define GUI_ANIM_FADE 2

int movieguiDmaMemAllocate(void);
int movieguiDmaMemFree(void);
unsigned movieguiGetPhysDmaTagOfGui(void);
int movieguiUpdate(int action, int button);
int movieguiGetCursorOfGui(void);
int movieguiIsShow(void);
int movieguiSetBtnState(int i, int state);
int movieguiIsEnable(int i);
int movieguiIsAnim(void);
int movieguiSetAnim(int button);
void movieguiSetTime(long long elapsed, long long duration); /* in MOVIE_CLOCK_HZ ticks */

#ifdef __cplusplus
}
#endif
#endif
