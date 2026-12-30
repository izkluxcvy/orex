#pragma once

#include <stdint.h>

struct file;

#define PTY_MAX 16
#define TTY_GID 5 // the group tty of /etc/group

int pty_open_master(int flags, struct file **out);
int pty_open_slave(int index, int flags, struct file **out);
bool pty_exists(int index);

// The slave node's mode, owner and group: the opener's, 0620 and tty, until
// chmod and chown.
void pty_get_attr(int index, uint32_t *mode, uint32_t *uid, uint32_t *gid);
void pty_set_attr(int index, uint32_t mode, uint32_t uid, uint32_t gid);

// something was read: its node's access time
void tty_update_atime(struct file *file);
