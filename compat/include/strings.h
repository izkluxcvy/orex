#pragma once

#include_next <strings.h>

#include <stddef.h>

void bzero(void *p, size_t n);
void bcopy(const void *src, void *dst, size_t n);
int bcmp(const void *a, const void *b, size_t n);
