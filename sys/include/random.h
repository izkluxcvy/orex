#pragma once

#include <stddef.h>

// The kernel's CSPRNG: ChaCha20 keyed from a SHA-256 entropy pool.
void random_init();
void random_fill(void *out, size_t size);
// Data into the pool, credited with that many bits of entropy.
void random_add(const void *data, size_t size, int entropy_bits);
void random_add_interrupt(unsigned vector);
bool random_is_seeded();
// 0 once seeded: asleep until then, or -EAGAIN / -EINTR.
int random_wait_for_seed(bool nonblock);

long sys_getrandom(void *user_buf, size_t size, long flags);
