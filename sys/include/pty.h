#pragma once

#include <stdint.h>

struct file;

#define PTY_MAX 16

int pty_open_master(int flags, struct file **out);
int pty_open_slave(int index, int flags, struct file **out);
bool pty_exists(int index);
void pty_attr(int index, uint32_t *mode, uint32_t *uid, uint32_t *gid);
void pty_set_attr(int index, uint32_t mode, uint32_t uid, uint32_t gid);
struct tty *pty_tty(int index);
void tty_used(struct file *f);
