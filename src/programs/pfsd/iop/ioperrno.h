/*
 * IOP error numbers. Driver operations return the negative of these values.
 */

#ifndef IOP_ERRNO_H
#define IOP_ERRNO_H

#define EPERM               1
#define ENOENT              2
#define EIO                 5
#define ENXIO               6
#define EBADF               9
#define ENOMEM              12
#define EACCES              13
#define EBUSY               16
#define EEXIST              17
#define EXDEV               18
#define ENODEV              19
#define ENOTDIR             20
#define EISDIR              21
#define EINVAL              22
#define ENFILE              23
#define EMFILE              24
#define EFBIG               27
#define ENOSPC              28
#define EROFS               30
#define EFORMAT             47      /* a medium without a file system */
#define EUNSUP              48      /* an operation the device does not have */
#define ENOTEMPTY           90
#define ENAMETOOLONG        91
#define ELOOP               92

extern int errno;

#endif /* IOP_ERRNO_H */
