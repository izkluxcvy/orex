#pragma once

#include_next <string.h>

#include <sys/cdefs.h>

#include <strings.h>
#include <sys/types.h>

void strmode(mode_t mode, char *p);
char *strsep(char **sp, const char *delim);
char *strcasestr(const char *s, const char *find);
void explicit_bzero(void *p, size_t n);
int timingsafe_bcmp(const void *a, const void *b, size_t n);
