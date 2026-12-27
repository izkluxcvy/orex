#pragma once

#include <stdint.h>

void machdep_init();
void machdep_init_late();

uint64_t machdep_ticks();

// bits: entropy in each word
const char *machdep_hwrng_probe(int *bits);
bool machdep_hwrng(uint64_t *v);
