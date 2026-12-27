#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define __NEED_size_t
#include <bits/alltypes.h>

int posix_devctl(int fildes, int dcmd, void *__restrict dev_data_ptr,
                 size_t nbyte, int *__restrict dev_info_ptr);

#ifdef __cplusplus
}
#endif
