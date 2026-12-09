#pragma once

#include <stdint.h>

#define CAT_MAGIC "orexcat"

struct cat_header {
    char magic[8];
    uint32_t count;
};

struct cat_entry {
    uint32_t set, msg, off, len;
};
