#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define __NEED_time_t
#include <bits/alltypes.h>

struct utimbuf {
    time_t actime, modtime;
};

int utime(const char *path, const struct utimbuf *times);

#ifdef __cplusplus
}
#endif
