#pragma once

#include_next <fcntl.h>

#undef O_SEARCH
#undef O_EXEC
#undef O_PATH
#define O_SEARCH 010000000
#define O_EXEC   010000000

#include <sys/file.h>

#define O_SHLOCK 0
#define O_EXLOCK 0
