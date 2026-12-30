#pragma once

struct file;
struct fs;
struct vnode;
struct blkdev;

struct fs *devfs_create();

int devfs_open(struct vnode *vnode, int flags, struct file **out);

// a disk's node's disk, or null
struct blkdev *devfs_get_blkdev(struct vnode *vnode);
