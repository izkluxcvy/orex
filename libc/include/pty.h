#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <sys/ioctl.h>
#include <sys/types.h>
#include <termios.h>

int openpty(int *amaster, int *aslave, char *name, const struct termios *termp,
            const struct winsize *winp);
pid_t forkpty(int *amaster, char *name, const struct termios *termp,
              const struct winsize *winp);
int login_tty(int fd);

#ifdef __cplusplus
}
#endif
