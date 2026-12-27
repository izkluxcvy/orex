#pragma once

#ifdef __cplusplus
extern "C" {
#endif

int klogctl(int type, char *buf, int len);

#ifdef __cplusplus
}
#endif
