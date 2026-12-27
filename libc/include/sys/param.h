#pragma once

#include <endian.h>
#include <limits.h>
#include <sys/types.h>

#define MAXPATHLEN     PATH_MAX
#define MAXSYMLINKS    40
#define MAXHOSTNAMELEN 256
#define NOFILE         256
#define NCARGS         131072
#define NGROUPS        NGROUPS_MAX
#define DEV_BSIZE      512
#define NBBY           8
#define HZ             100

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#define howmany(x, y) (((x) + ((y) - 1)) / (y))
#define roundup(x, y) ((((x) + ((y) - 1)) / (y)) * (y))
#define powerof2(x)   ((((x) - 1) & (x)) == 0)
#define setbit(a, i)  ((a)[(i) / NBBY] |= 1 << ((i) % NBBY))
#define clrbit(a, i)  ((a)[(i) / NBBY] &= ~(1 << ((i) % NBBY)))
#define isset(a, i)   ((a)[(i) / NBBY] & (1 << ((i) % NBBY)))
#define isclr(a, i)   (((a)[(i) / NBBY] & (1 << ((i) % NBBY))) == 0)
