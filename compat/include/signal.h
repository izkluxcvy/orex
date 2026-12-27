#pragma once

#include_next <signal.h>

#ifndef SIGINFO
#define SIGINFO SIGUSR1
#endif

typedef void (*sig_t)(int);
#define _NSIG 65
extern const char *const sys_signame[65];
extern const char *const sys_siglist[65];
