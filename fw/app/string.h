/* The part of the C library's <string.h> that FatFs (vendor/fatfs/ff.c) calls; the build links no C library. */

#ifndef STRING_H
#define STRING_H

#include <stddef.h>

void *memset(void *dst, int c, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
int memcmp(const void *a, const void *b, size_t n);
char *strchr(const char *s, int c);

#endif
