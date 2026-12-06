#pragma once

struct file;
struct flock;
struct proc;
struct vnode;

long lock_fcntl(struct file *f, long cmd, struct flock *ufl);
long lock_flock(struct file *f, int op);
void lock_release(struct proc *p, struct vnode *vn);
void lock_release_ofd(struct file *f);
