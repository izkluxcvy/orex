#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define __NEED_size_t
#include <bits/alltypes.h>

int getentropy(void *buf, size_t n);

#ifdef __cplusplus
}
#endif
