#pragma once

#include <stdint.h>

struct fs;

// bytes in a file, as vobj can index them
#define TMPFS_MAX_FILE_SIZE (1ULL << 39)

// An empty filesystem in memory, its root directory having mode.
struct fs *tmpfs_create(uint32_t mode);
