#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define __NEED_size_t
#define __NEED_ssize_t
#define __NEED_locale_t
#include <bits/alltypes.h>

ssize_t strfmon(char *__restrict s, size_t n, const char *__restrict fmt, ...);
ssize_t strfmon_l(char *__restrict s, size_t n, locale_t loc,
                  const char *__restrict fmt, ...);

#ifdef __cplusplus
}
#endif
