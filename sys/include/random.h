#pragma once

#include <stddef.h>

void random_init();
void random_fill(void *out, size_t n);
void random_add(const void *data, size_t n, int bits);
void random_irq(unsigned vector);
bool random_is_seeded();

int random_wait(bool nonblock);

long sys_getrandom(void *ubuf, size_t n, long flags);
