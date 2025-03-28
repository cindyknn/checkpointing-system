#include <fcntl.h>
#include <stdarg.h>

#include "checkpoint_internal.h"

int
open(const char *pathname, int flags, ...)
{
	mode_t mode = 0;

	// Only process the mode argument if flags indicate file creation
	if (flags & O_CREAT) {
		va_list ap;
		va_start(ap, flags);
		mode = va_arg(ap, mode_t);
		va_end(ap);
	}

	return (ckpt_internal_open(pathname, flags, mode));
}

int
close(int fd)
{
	return (ckpt_internal_close(fd));
}

off_t
lseek(int fd, off_t offset, int whence)
{
	return (ckpt_internal_lseek(fd, offset, whence));
}