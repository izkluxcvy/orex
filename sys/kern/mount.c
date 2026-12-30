#include <blk.h>
#include <devfs.h>
#include <errno.h>
#include <ext2.h>
#include <memcmp.h>
#include <mutex.h>
#include <proc.h>
#include <procfs.h>
#include <tmpfs.h>
#include <uaccess.h>
#include <vfs.h>

// mount(2) and umount2(2), as Linux has them, for what orex has: ext2 on a
// disk's node, tmpfs, proc and devfs; MS_REMOUNT with or without MS_RDONLY.
// Root's to do.

#define MS_RDONLY  1
#define MS_REMOUNT 32

static bool is_same_string(const char *a, const char *b) {
    while (*a && *a == *b) {
        a++, b++;
    }
    return *a == *b;
}

// One mount or unmount at a time: what is mounted is looked at, then changed.
static struct mutex mount_lock; // all-zero is an unlocked mutex

// The ext2 on the disk that src, a node of /dev, stands for.
static int make_ext2(const char *src, bool read_only, struct fs **out) {
    // Find the disk
    struct vnode *vnode;
    int err = vfs_lookup(nullptr, src, VFS_FOLLOW, &vnode);
    if (err) {
        return err;
    }
    struct blkdev *dev = devfs_get_blkdev(vnode);
    vnode_put(vnode);
    if (!dev) {
        return -ENOTBLK;
    }
    if (vfs_is_blk_mounted(dev)) {
        return -EBUSY;
    }

    // Read its superblock, as the disk has it now
    blk_invalidate(dev); // what someone wrote to the node since
    *out = ext2_mount(dev, read_only);
    return *out ? 0 : -EINVAL;
}

// A file system of the type asked for, not mounted yet.
static int make_fs(const char *type, const char *src, bool read_only,
                   struct fs **out) {
    if (is_same_string(type, "ext2")) {
        return make_ext2(src, read_only, out);
    }
    if (is_same_string(type, "tmpfs")) {
        *out = tmpfs_create(01777);
    } else if (is_same_string(type, "proc")) {
        *out = procfs_create();
    } else if (is_same_string(type, "devfs")) {
        *out = devfs_create();
    } else {
        return -ENODEV;
    }
    return *out ? 0 : -ENOMEM;
}

// What mount does, once the strings are in the kernel. Under mount_lock.
static long mount_fs(const char *src, const char *target, const char *type,
                     unsigned long flags) {
    // Only the flags of one mounted already are to change
    bool read_only = (flags & MS_RDONLY) != 0;
    if (flags & MS_REMOUNT) {
        return vfs_remount(target, read_only);
    }

    // Make the file system; mount it, or throw it away
    struct fs *fs;
    int err = make_fs(type, src, read_only, &fs);
    if (err) {
        return err;
    }
    err = vfs_mount(target, fs);
    if (err && fs->ops->destroy) {
        fs->ops->destroy(fs);
    }
    return err;
}

long sys_mount(const char *user_src, const char *user_target,
               const char *user_type, unsigned long flags, const void *data) {
    (void)data;
    if (curproc()->cred.euid != 0) {
        return -EPERM;
    }

    // Copy the strings in: a remount needs the target alone
    struct upath target, src = {};
    char type[32] = "";
    long err = upath_get(AT_FDCWD, user_target, &target);
    if (err) {
        return err;
    }
    if (!(flags & MS_REMOUNT)) {
        err = copy_string_from_user(type, user_type, sizeof type);
        if (err >= 0 && user_src) {
            err = upath_get(AT_FDCWD, user_src, &src);
        }
    }

    // Mount it, one at a time
    if (err >= 0) {
        mutex_lock(&mount_lock);
        err = mount_fs(src.path ? src.path : "", target.path, type, flags);
        mutex_unlock(&mount_lock);
    }
    if (src.path) {
        upath_put(&src);
    }
    upath_put(&target);
    return err;
}

long sys_umount2(const char *user_target, int flags) {
    // MNT_FORCE and MNT_DETACH: as plain unmounts, which fail while in use
    (void)flags;
    if (curproc()->cred.euid != 0) {
        return -EPERM;
    }
    struct upath target;
    long err = upath_get(AT_FDCWD, user_target, &target);
    if (err == 0) {
        mutex_lock(&mount_lock);
        err = vfs_umount(target.path);
        mutex_unlock(&mount_lock);
        upath_put(&target);
    }
    return err;
}
