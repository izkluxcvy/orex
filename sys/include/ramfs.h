#pragma once

#include <stddef.h>

struct fs;

// Read-only filesystem over a cpio "newc" archive, indexed in place.
struct fs *ramfs_create(const void *archive, size_t size);
