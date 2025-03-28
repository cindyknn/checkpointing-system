#ifndef MM_H
#define MM_H

#include <stdint.h>

/*
 * The public interface to the students' memory allocator.
 */

int       mm_init(void);
void     *mm_malloc(size_t size);
void      mm_free(void *ptr);
void     *mm_realloc(void *ptr, size_t size);
uintptr_t mm_start();
uintptr_t mm_end();

#endif