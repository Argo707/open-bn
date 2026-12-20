/*
 * TextIM: C++ namespace front end of the text input system (software
 * keyboard, USB keyboard, ATOK), thin wrappers over the TextIM_* C functions.
 */

#ifndef TEXTIM_H
#define TEXTIM_H

#include <string>

class Object;

/* Keyboards of TextIM::Open (the skbStart kinds of the scripts). */
#define TEXTIM_KEYBOARD_DEFAULT 0  /* the hiragana one, or no change with TEXTIM_LOCK_KEYBOARD */
#define TEXTIM_KEYBOARD_HIRAGANA 1
#define TEXTIM_KEYBOARD_KATAKANA 2
#define TEXTIM_KEYBOARD_ABC 3     /* without TEXTIM_LOCK_KEYBOARD, ABC or QWERTY as the system settings say */
#define TEXTIM_KEYBOARD_QWERTY 4  /* the same */
#define TEXTIM_KEYBOARD_NUMBERS 5
#define TEXTIM_KEYBOARD_SYMBOLS 6
#define TEXTIM_KEYBOARD_ALPHANUMERIC 7  /* only the ABC (or QWERTY) and the number keyboards */

/* Input modes of TextIM::Open: from TEXTIM_INPUT_HIRAGANA, the FEPBAR_MODE_* modes in order. */
#define TEXTIM_INPUT_DEFAULT 0  /* unchanged */
#define TEXTIM_INPUT_DIRECT 1   /* the conversion off */
#define TEXTIM_INPUT_HIRAGANA 2
#define TEXTIM_INPUT_COUNT 12   /* larger values leave the mode unchanged */

/* Bits of the flags of TextIM::Open. */
#define TEXTIM_LOCK_KEYBOARD 0x01    /* the user cannot change the keyboard */
#define TEXTIM_LOCK_INPUT_MODE 0x02  /* the user cannot change the input mode */
#define TEXTIM_SHOW_KEYBOARD 0x04    /* shown even when the system settings hide the software keyboard */
#define TEXTIM_KANA_LOCK 0x08        /* the kana lock of a USB keyboard on */
#define TEXTIM_KANA_LOCK_FIXED 0x10  /* the kana lock of a USB keyboard cannot be toggled */
#define TEXTIM_FIXED_INPUT 0x20      /* no kanji conversion */
#define TEXTIM_HALF_WIDTH 0x40       /* the width key off and disabled */
#define TEXTIM_FULL_WIDTH 0x80       /* the width key on and disabled */

/* Units of the length limit of TextIM::Open. */
#define TEXTIM_LENGTH_BYTES 0  /* bytes of UTF-8 */
#define TEXTIM_LENGTH_CHARS 1  /* UCS-2 characters */

namespace TextIM {
void Init();
void Shutdown();
int Open(Object *obj, void (*notify)(bool, const string &), int keyboard, int inputMode, int flags, int lengthUnit,
    unsigned int maxLength, int *chars, bool allowOnly, unsigned int *disabledKeys);
void Close();
void Pad(unsigned short pad);
void Stop();
void Restart();
int IsOpened();
Object *GetClientObject();
int LockUsbKB(int lock);
void SoftKbMove(int x, int y, bool immediate);
void SoftKbMoveModebar(int x, int y, bool immediate);
void UpdateKeyboardType();
void UpdateKbdRate(int type, int mode);
void UpdateAtokMode();
void UpdateAtokKeyBind();
void GetSkbRect(int &x, int &y, int &w, int &h);
void Draw();
}

#endif
