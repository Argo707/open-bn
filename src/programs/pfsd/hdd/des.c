/*
 * DES block encryption for APA partition passwords. The permutation tables number
 * bits from one, starting with the most significant bit.
 */

#include "hdd.h"

#define BIT(n)      (0x8000000000000000ULL >> ((n) - 1))   /* bit n, from 1, of a block */
#define HALF_MASK   0x0fffffff                              /* the 28 bits of a half of the key */

#define DES_ROUNDS      16
#define DES_BLOCK_BITS  64
#define DES_HALF_BITS   32          /* a half of a block, L or R */
#define DES_KEY_BITS    56          /* the key without its parity bits */
#define DES_SUBKEY_BITS 48          /* a round key, and the expansion of a half */
#define DES_NSBOX       8
#define DES_SBOX_IN     6           /* the bits into an S-box */
#define DES_SBOX_OUT    4           /* the bits out of an S-box */
#define DES_HALF_KEY    28          /* a half of the key, C or D */

/* clang-format off */
/* PC-1, permuted choice 1, of the key */
static u_char pc1[DES_KEY_BITS] = {
    57, 49, 41, 33, 25, 17,  9,  1, 58, 50, 42, 34, 26, 18,
    10,  2, 59, 51, 43, 35, 27, 19, 11,  3, 60, 52, 44, 36,
    63, 55, 47, 39, 31, 23, 15,  7, 62, 54, 46, 38, 30, 22,
    14,  6, 61, 53, 45, 37, 29, 21, 13,  5, 28, 20, 12,  4,
};

/* the left shifts of the halves of the key in each round */
static u_char shifts[DES_ROUNDS] = {
    1, 1, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 1,
};

/* PC-2, permuted choice 2, of the round keys */
static u_char pc2[DES_SUBKEY_BITS] = {
    14, 17, 11, 24,  1,  5,  3, 28, 15,  6, 21, 10,
    23, 19, 12,  4, 26,  8, 16,  7, 27, 20, 13,  2,
    41, 52, 31, 37, 47, 55, 30, 40, 51, 45, 33, 48,
    44, 49, 39, 56, 34, 53, 46, 42, 50, 36, 29, 32,
};

/* IP, the initial permutation */
static u_char ip[DES_BLOCK_BITS] = {
    58, 50, 42, 34, 26, 18, 10,  2, 60, 52, 44, 36, 28, 20, 12,  4,
    62, 54, 46, 38, 30, 22, 14,  6, 64, 56, 48, 40, 32, 24, 16,  8,
    57, 49, 41, 33, 25, 17,  9,  1, 59, 51, 43, 35, 27, 19, 11,  3,
    61, 53, 45, 37, 29, 21, 13,  5, 63, 55, 47, 39, 31, 23, 15,  7,
};

/* E, the expansion of a half */
static u_char e[DES_SUBKEY_BITS] = {
    32,  1,  2,  3,  4,  5,  4,  5,  6,  7,  8,  9,
     8,  9, 10, 11, 12, 13, 12, 13, 14, 15, 16, 17,
    16, 17, 18, 19, 20, 21, 20, 21, 22, 23, 24, 25,
    24, 25, 26, 27, 28, 29, 28, 29, 30, 31, 32,  1,
};

/* P, the permutation of the output of the S-boxes */
static u_char p[DES_HALF_BITS] = {
    16,  7, 20, 21, 29, 12, 28, 17,  1, 15, 23, 26,  5, 18, 31, 10,
     2,  8, 24, 14, 32, 27,  3,  9, 19, 13, 30,  6, 22, 11,  4, 25,
};

/* IP^-1, the final permutation */
static u_char fp[DES_BLOCK_BITS] = {
    40,  8, 48, 16, 56, 24, 64, 32, 39,  7, 47, 15, 55, 23, 63, 31,
    38,  6, 46, 14, 54, 22, 62, 30, 37,  5, 45, 13, 53, 21, 61, 29,
    36,  4, 44, 12, 52, 20, 60, 28, 35,  3, 43, 11, 51, 19, 59, 27,
    34,  2, 42, 10, 50, 18, 58, 26, 33,  1, 41,  9, 49, 17, 57, 25,
};

/* S1 to S8, each of 4 rows of 16 */
static u_char sbox[DES_NSBOX][64] = {
    {
        14,  4, 13,  1,  2, 15, 11,  8,  3, 10,  6, 12,  5,  9,  0,  7,
         0, 15,  7,  4, 14,  2, 13,  1, 10,  6, 12, 11,  9,  5,  3,  8,
         4,  1, 14,  8, 13,  6,  2, 11, 15, 12,  9,  7,  3, 10,  5,  0,
        15, 12,  8,  2,  4,  9,  1,  7,  5, 11,  3, 14, 10,  0,  6, 13,
    },
    {
        15,  1,  8, 14,  6, 11,  3,  4,  9,  7,  2, 13, 12,  0,  5, 10,
         3, 13,  4,  7, 15,  2,  8, 14, 12,  0,  1, 10,  6,  9, 11,  5,
         0, 14,  7, 11, 10,  4, 13,  1,  5,  8, 12,  6,  9,  3,  2, 15,
        13,  8, 10,  1,  3, 15,  4,  2, 11,  6,  7, 12,  0,  5, 14,  9,
    },
    {
        10,  0,  9, 14,  6,  3, 15,  5,  1, 13, 12,  7, 11,  4,  2,  8,
        13,  7,  0,  9,  3,  4,  6, 10,  2,  8,  5, 14, 12, 11, 15,  1,
        13,  6,  4,  9,  8, 15,  3,  0, 11,  1,  2, 12,  5, 10, 14,  7,
         1, 10, 13,  0,  6,  9,  8,  7,  4, 15, 14,  3, 11,  5,  2, 12,
    },
    {
         7, 13, 14,  3,  0,  6,  9, 10,  1,  2,  8,  5, 11, 12,  4, 15,
        13,  8, 11,  5,  6, 15,  0,  3,  4,  7,  2, 12,  1, 10, 14,  9,
        10,  6,  9,  0, 12, 11,  7, 13, 15,  1,  3, 14,  5,  2,  8,  4,
         3, 15,  0,  6, 10,  1, 13,  8,  9,  4,  5, 11, 12,  7,  2, 14,
    },
    {
         2, 12,  4,  1,  7, 10, 11,  6,  8,  5,  3, 15, 13,  0, 14,  9,
        14, 11,  2, 12,  4,  7, 13,  1,  5,  0, 15, 10,  3,  9,  8,  6,
         4,  2,  1, 11, 10, 13,  7,  8, 15,  9, 12,  5,  6,  3,  0, 14,
        11,  8, 12,  7,  1, 14,  2, 13,  6, 15,  0,  9, 10,  4,  5,  3,
    },
    {
        12,  1, 10, 15,  9,  2,  6,  8,  0, 13,  3,  4, 14,  7,  5, 11,
        10, 15,  4,  2,  7, 12,  9,  5,  6,  1, 13, 14,  0, 11,  3,  8,
         9, 14, 15,  5,  2,  8, 12,  3,  7,  0,  4, 10,  1, 13, 11,  6,
         4,  3,  2, 12,  9,  5, 15, 10, 11, 14,  1,  7,  6,  0,  8, 13,
    },
    {
         4, 11,  2, 14, 15,  0,  8, 13,  3, 12,  9,  7,  5, 10,  6,  1,
        13,  0, 11,  7,  4,  9,  1, 10, 14,  3,  5, 12,  2, 15,  8,  6,
         1,  4, 11, 13, 12,  3,  7, 14, 10, 15,  6,  8,  0,  5,  9,  2,
         6, 11, 13,  8,  1,  4, 10,  7,  9,  5,  0, 15, 14,  2,  3, 12,
    },
    {
        13,  2,  8,  4,  6, 15, 11,  1, 10,  9,  3, 14,  5,  0, 12,  7,
         1, 15, 13,  8, 10,  3,  7,  4, 12,  5,  6, 11,  0, 14,  9,  2,
         7, 11,  4,  1,  9, 12, 14,  2,  0,  6, 10, 13, 15,  3,  5,  8,
         2,  1, 14,  7,  4, 10,  8, 13, 15, 12,  9,  0,  3,  5,  6, 11,
    },
};

/* clang-format on */

/* Rotates a 28-bit key half left by one or two places. */
static inline u_long64 rotate(u_long64 x, int n)
{
	return (n == 1 ? ((x >> 27) & 1) | (x << 1) : ((x >> 26) & 3) | (x << 2)) & HALF_MASK;
}

void des_encrypt64(u_long64 data, void *out, u_long64 key)
{
	/* C, D, K, L and R of each round, as the standard names them */
	u_long64 c[DES_ROUNDS + 1], d[DES_ROUNDS + 1], k[DES_ROUNDS + 1], l[DES_ROUNDS + 1], r[DES_ROUNDS + 1];
	u_long64 bit, x, y, permutedKey;
	int i, j, b;

	/* Permuted choice 1 splits the key into two halves for the rotation schedule. */
	permutedKey = 0;
	bit = BIT(1);
	for (i = 0; i < DES_KEY_BITS; i++, bit >>= 1) {
		if (key & BIT(pc1[i])) {
			permutedKey |= bit;
		}
	}
	c[0] = permutedKey >> (DES_BLOCK_BITS - DES_HALF_KEY);
	d[0] = (permutedKey >> (DES_BLOCK_BITS - DES_KEY_BITS)) & HALF_MASK;
	for (i = 0; i < DES_ROUNDS; i++) {
		c[i + 1] = rotate(c[i], shifts[i]);
		d[i + 1] = rotate(d[i], shifts[i]);
	}
	for (i = 1; i <= DES_ROUNDS; i++) {
		y = c[i] << (DES_BLOCK_BITS - DES_HALF_KEY) | d[i] << (DES_BLOCK_BITS - DES_KEY_BITS);
		x = 0;
		bit = BIT(1);
		for (j = 0; j < DES_SUBKEY_BITS; j++, bit >>= 1) {
			if (y & BIT(pc2[j])) {
				x |= bit;
			}
		}
		k[i] = x;
	}

	/* Each round keeps its left and right halves in the high 32 bits. */
	y = 0;
	bit = BIT(1);
	for (i = 0; i < DES_BLOCK_BITS; i++, bit >>= 1) {
		if (data & BIT(ip[i])) {
			y |= bit;
		}
	}
	r[0] = y << DES_HALF_BITS;
	l[0] = y & 0xffffffff00000000ULL;
	for (i = 1; i <= DES_ROUNDS; i++) {
		l[i] = y = r[i - 1];
		x = 0;
		bit = BIT(1);
		for (j = 0; j < DES_SUBKEY_BITS; j++, bit >>= 1) {
			if (y & BIT(e[j])) {
				x |= bit;
			}
		}
		/* Take six bits at a time from the low end, starting with the last S-box. */
		x ^= k[i];
		x >>= DES_BLOCK_BITS - DES_SUBKEY_BITS;
		y = 0;
		for (j = 0; j < DES_NSBOX; j++) {
			b = x & ((1 << DES_SBOX_IN) - 1);
			/* The outer two bits select the row and the middle four select the column. */
			y |= (u_long64)sbox[DES_NSBOX - 1 - j][(b & 0x20) | ((b >> 1) & 0x0f) | ((b << 4) & 0x10)]
			    << (DES_HALF_BITS + j * DES_SBOX_OUT);
			x >>= DES_SBOX_IN;
		}
		x = 0;
		bit = BIT(1);
		for (j = 0; j < DES_HALF_BITS; j++, bit >>= 1) {
			if (y & BIT(p[j])) {
				x |= bit;
			}
		}
		r[i] = l[i - 1] ^ x;
	}
	y = r[DES_ROUNDS] | l[DES_ROUNDS] >> DES_HALF_BITS;
	x = 0;
	bit = BIT(1);
	for (i = 0; i < DES_BLOCK_BITS; i++, bit >>= 1) {
		if (y & BIT(fp[i])) {
			x |= bit;
		}
	}
	*(u_long64 *)out = x;
}
