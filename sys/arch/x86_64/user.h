#pragma once

#include <stdint.h>

struct thread;

void syscall_init();

[[noreturn]] void usermode_enter(uint64_t rip, uint64_t rsp);

void context_set_kstack(uint64_t top);
void context_set_tls(uint64_t base);

void fpu_init();
void fpu_init_cpu();
// the state a new program starts with
void context_fpu_init(struct thread *thread);
void context_fpu_switch(struct thread *prev, struct thread *next);

void context_setup_fork(struct thread *child);
void context_setup_clone(struct thread *child, uintptr_t sp, uintptr_t tls,
                         bool set_tls);

void context_start_program(uint64_t rip, uint64_t rsp);

struct sigaction;
struct sigaltstack;
struct siginfo;

int signal_frame_push(void *frame, const struct sigaction *act,
                      const struct siginfo *info, uint64_t blocked,
                      const struct sigaltstack *alt);
int signal_frame_pop(void *frame, uint64_t *blocked, struct sigaltstack *alt,
                     long *retval);

bool frame_is_syscall(void *frame);
long frame_get_retval(void *frame);
void frame_set_retval(void *frame, long value);
void frame_restart_syscall(void *frame, long nr);
uintptr_t frame_get_user_sp(void *frame);

long sys_arch_prctl(long code, uintptr_t addr);
