#pragma once

#include <stdint.h>

// What the machine-dependent code does for the rest of the kernel.
void machdep_init();
void machdep_init_late(); // what needs memory management: interrupts, the timer

uint64_t machdep_get_ticks(); // timer interrupts so far, TICK_HZ a second

// The CPU's own random numbers, if it has them: what the source is called, and
// how many bits of entropy a word of it is worth; and a word, false if none
// came.
const char *machdep_find_random_source(int *bits_per_word);
bool machdep_read_random(uint64_t *word);
