#pragma once

#include <stddef.h>
#include <stdio.h>

int __db_fields(char *line, char *field[], int max);
int __db_line(FILE *f, char **line, size_t *cap);
char *__db_copy(const char *s, char **buf, size_t *size);
