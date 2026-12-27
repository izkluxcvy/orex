#pragma once

#include_next <termios.h>

#define TCSASOFT     0
#define VDSUSP       17
#define VSTATUS      18
#define ALTWERASE    0
#define CCEQ(val, c) ((c) == (val) ? (val) != _POSIX_VDISABLE : 0)
