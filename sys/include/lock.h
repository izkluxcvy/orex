#pragma once

struct file;
struct flock;
struct proc;
struct vnode;

// Runs fcntl's F_GETLK, F_SETLK or F_SETLKW, or their F_OFD_ kin, on file.
long lock_run_fcntl(struct file *file, long cmd, struct flock *user_flock);

// Runs flock's LOCK_SH, LOCK_EX or LOCK_UN, with LOCK_NB not to wait: the whole
// file, by its description.
long lock_run_flock(struct file *file, int operation);

// Releases every lock proc holds on vnode, as any close of it drops them.
void lock_release_process(struct proc *proc, struct vnode *vnode);

// Releases every lock file's description holds, at its last close.
void lock_release_description(struct file *file);
