#pragma once

#include <sys/ioctl.h>

struct mtop {
    short mt_op;
    int mt_count;
};

struct mtget {
    short mt_type, mt_dsreg, mt_erreg;
    int mt_resid, mt_fileno, mt_blkno;
};

#define MTWEOF 0
#define MTFSF  1
#define MTBSF  2
#define MTFSR  3
#define MTBSR  4
#define MTREW  5
#define MTOFFL 6
#define MTNOP  7

#define MTIOCTOP 0x6d01
#define MTIOCGET 0x6d02
