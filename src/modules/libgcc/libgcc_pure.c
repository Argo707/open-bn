/*
 * __pure_virtual: the handler of a call to a pure virtual method, the L_pure section of libgcc2.c.
 * libgcc2.c calls __write and __terminate undeclared; they are declared here as in src/lib/pure_virtual.c.
 */

extern int __write(int fd, const void *buf, unsigned int n);
extern void __terminate(void);

#define L_pure
#include "../../../ref/gcc-2.95.2/libgcc2.c"
