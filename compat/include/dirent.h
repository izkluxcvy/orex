#pragma once

#include_next <dirent.h>

#define d_fileno d_ino
#ifndef MAXNAMLEN
#define MAXNAMLEN NAME_MAX
#include <limits.h>
#endif
