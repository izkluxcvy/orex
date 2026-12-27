#pragma once

#include <endian.h>
#include <limits.h>
#include <sys/cdefs.h>
#include_next <sys/param.h>
#include <sys/types.h>

#define MACHINE    "amd64"
#define MAXNAMLEN  NAME_MAX
#define MAXLOGNAME 32
#define MAXBSIZE   65536
#define NODEV      ((dev_t) - 1)
#define nitems(a)  (sizeof(a) / sizeof((a)[0]))
#define ALIGNBYTES (sizeof(long) - 1)
#define ALIGN(p)   (((unsigned long)(p) + ALIGNBYTES) & ~ALIGNBYTES)
