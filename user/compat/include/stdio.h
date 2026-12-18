#pragma once

#include_next <stdio.h>

#include <sys/cdefs.h>

char *fgetln(FILE *fp, size_t *len);

#include <sys/types.h>
#include <wchar.h>

wchar_t *fgetwln(FILE *fp, size_t *len);
