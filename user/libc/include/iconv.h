#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define __NEED_size_t
#include <bits/alltypes.h>

typedef void *iconv_t;

iconv_t iconv_open(const char *tocode, const char *fromcode);
size_t iconv(iconv_t cd, char **__restrict in, size_t *__restrict inleft,
             char **__restrict out, size_t *__restrict outleft);
int iconv_close(iconv_t cd);

#ifdef __cplusplus
}
#endif
