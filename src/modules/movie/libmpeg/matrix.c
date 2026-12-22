/*
 * The default quantizer matrices of MPEG, in zigzag scan order, as IPU_SETIQ loads them.
 */
/* clang-format off */
unsigned char _defIQM[64] __attribute__((aligned(64))) = {
	 8, 16, 16, 19, 16, 19, 22, 22,
	22, 22, 22, 22, 26, 24, 26, 27,
	27, 27, 26, 26, 26, 26, 27, 27,
	27, 29, 29, 29, 34, 34, 34, 29,
	29, 29, 27, 27, 29, 29, 32, 32,
	34, 34, 37, 38, 37, 35, 35, 34,
	35, 38, 38, 40, 40, 40, 48, 48,
	46, 46, 56, 56, 58, 69, 69, 83,
};
/* clang-format on */
unsigned char _defNIQM[64] __attribute__((aligned(64))) = { [0 ... 63] = 16 };
