#pragma once

#include_next <glob.h>

#define GLOB_BRACE 0x10000
#define GLOB_TILDE 0x20000

int compat_glob(const char *pattern, int flags,
                int (*errfunc)(const char *, int), glob_t *g);
#define glob(p, f, e, g) compat_glob(p, f, e, g)
