#ifndef CHECKPOINT_INTERNAL_H
#define CHECKPOINT_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

/**
 * Internal implementations of the file functions that have wrappers for
 * applications to use.
 */
int ckpt_internal_open(const char *pathname, int flags, mode_t mode);
int ckpt_internal_close(int fd);
off_t ckpt_internal_lseek(int fd, off_t offset, int whence);

#endif
