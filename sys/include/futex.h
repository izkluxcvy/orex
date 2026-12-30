#pragma once

#include <stddef.h>
#include <stdint.h>

struct vmspace;

#define FUTEX_WAIT             0
#define FUTEX_WAKE             1
#define FUTEX_REQUEUE          3
#define FUTEX_CMP_REQUEUE      4
#define FUTEX_WAIT_BITSET      9
#define FUTEX_WAKE_BITSET      10
#define FUTEX_PRIVATE_FLAG     128
#define FUTEX_CLOCK_REALTIME   256
#define FUTEX_BITSET_MATCH_ANY 0xffffffffu

// Wakes up to max_count waiting on addr in vm; how many were.
int futex_wake(struct vmspace *vm, uintptr_t addr, int max_count);
struct thread;
void futex_exit_robust(struct thread *thread); // its robust list, at its exit
long sys_futex(uint32_t *user_word, long op, uint32_t value,
               const void *user_timeout, uint32_t *user_word2, uint32_t value3);
long sys_set_robust_list(uintptr_t head, size_t len);
long sys_get_robust_list(long tid, uintptr_t *user_head, size_t *user_len);
