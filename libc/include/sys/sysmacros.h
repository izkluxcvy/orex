#pragma once

#define major(dev) ((unsigned)(((dev) >> 8) & 0xfff))
#define minor(dev) ((unsigned)((dev) & 0xff))
#define makedev(ma, mi)                                                        \
    ((dev_t)((((unsigned long long)(ma) & 0xfff) << 8) | ((mi) & 0xff)))
