#pragma once

#include <boot_info.h>

void console_init(const struct framebuffer *fb);
void console_putc(char c);
void console_get_size(int *rows, int *cols);
