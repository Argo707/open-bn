/*
 * Character classes for parsing IOP device names.
 */

#ifndef IOP_CTYPE_H
#define IOP_CTYPE_H

/* the bits of look_ctype_table() */
#define _U                  0x01    /* upper case */
#define _L                  0x02    /* lower case */
#define _N                  0x04    /* digit */
#define _S                  0x08    /* white space */
#define _P                  0x10    /* punctuation */
#define _C                  0x20    /* control */
#define _X                  0x40    /* hexadecimal digit */
#define _B                  0x80    /* blank */

int look_ctype_table(unsigned int c);

#define isdigit(c) (look_ctype_table(c) & _N)

#endif
