#pragma once

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#define PRINTF_MAX_SINKS 4

// Where the kernel's messages go: each character to every sink.
void printf_add_sink(void (*putc)(char c));

void printf(const char *fmt, ...);
void vprintf(const char *fmt, va_list args);
void printf_write(const char *text, size_t len); // each \n as \r\n
// as it is, for the tty, which did OPOST
void printf_write_raw(const char *text, size_t len);
// but not to skip
void printf_write_raw_except(void (*skip)(char c), const char *text,
                             size_t len);
