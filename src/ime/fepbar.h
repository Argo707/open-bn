/*
 * Conversion mode bar of the front-end processor (fepbar.c): the input mode icon and the
 * button that opens the software keyboard.
 */
#ifndef FEPBAR_H
#define FEPBAR_H

struct TextIMMouse;

/* Input modes (fepbar_select_mode, fepbar_disp_mode): a row of five conversion modes, the same
 * five with fixed input, and two more in a third row. */
#define FEPBAR_MODE_DIRECT (-1)  /* conversion off */
enum {
	FEPBAR_MODE_HIRAGANA,
	FEPBAR_MODE_KATAKANA,
	FEPBAR_MODE_HALF_KATAKANA,
	FEPBAR_MODE_ALNUM,
	FEPBAR_MODE_HALF_ALNUM
};
#define FEPBAR_ROW 5                  /* modes per row */
#define FEPBAR_MODE_FIXED FEPBAR_ROW  /* added to a mode: its fixed input variant */
#define FEPBAR_MODE_COUNT (2 * FEPBAR_ROW + 2)

#ifdef __cplusplus
extern "C" {
#endif

int fepbar_select_next(void);
int fepbar_updatemouse(struct TextIMMouse *m, int used);
int fepbar_init(void);
int fepbar_shutdown(void);
/* No prototype: one path of fepmain_setskbmode calls it without the mode argument. */
void fepbar_select_mode();
void fepbar_disp_mode(int mode);
int fepbar_get_select_mode(void);
int fepbar_get_external_select_mode(void);
void fepbar_external_select_mode(int mode);
void fepbar_exec(void);
void fepbar_move(int x, int y, int flag);

#ifdef __cplusplus
}
#endif

#endif
