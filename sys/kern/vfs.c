#include <stddef.h>
#include <stdint.h>

#include <blk.h>
#include <cred.h>
#include <errno.h>
#include <fd.h>
#include <kbuf.h>
#include <kmalloc.h>
#include <kstring.h>
#include <ktime.h>
#include <lock.h>
#include <memcpy.h>
#include <memset.h>
#include <mutex.h>
#include <proc.h>
#include <resource.h>
#include <signal.h>
#include <socket.h>
#include <spinlock.h>
#include <uaccess.h>
#include <vfs.h>
#include <vobj.h>

struct mount {
    struct fs *fs;
    struct vnode *root;
    struct vnode *covered; // null for the root mount
    char path[64];         // where, for /proc/mounts
    struct mount *next;
};

static struct mount *mount_list; // in the order they were made

static struct spinlock file_lock = {.name = "file"};
static struct spinlock vnode_lock = {.name = "vnode"}; // cache and refs

static struct vnode *vnodes;
static struct mount *root_mount;
static uint32_t next_dev = 1;
// one change to the names at a time: what was looked up stays so
static struct mutex tree_lock;

struct file *file_create(const struct file_ops *ops, int flags, void *data) {
    struct file *file = kmalloc(sizeof(*file));
    if (file) {
        *file =
            (struct file){.ops = ops, .refs = 1, .flags = flags, .data = data};
    }
    return file;
}

struct file *file_ref(struct file *file) {
    uint64_t flags = spin_lock_irqsave(&file_lock);
    file->refs++;
    spin_unlock_irqrestore(&file_lock, flags);
    return file;
}

void file_unref(struct file *file) {
    // Drop a reference
    uint64_t flags = spin_lock_irqsave(&file_lock);
    bool last = (--file->refs == 0);
    spin_unlock_irqrestore(&file_lock, flags);

    if (!last) {
        return;
    }

    if (file->vnode && file->vnode->locks) {
        lock_release_description(file);
    }

    // Close it, and free it
    if (file->ops->close) {
        file->ops->close(file);
    }
    if (file->vnode) {
        vnode_put(file->vnode); // every kind of file may hold one
    }
    kfree(file);
}

// --- vnodes ------------------------------------------------------------------

static struct vnode *find_cached(struct fs *fs, uint64_t ino) {
    for (struct vnode *vnode = vnodes; vnode; vnode = vnode->next) {
        if (vnode->fs == fs && vnode->ino == ino) {
            vnode->refs++;
            return vnode;
        }
    }
    return nullptr;
}

int vnode_get(struct fs *fs, uint64_t ino, struct vnode **out) {
    // In the cache already?
    uint64_t flags = spin_lock_irqsave(&vnode_lock);
    *out = find_cached(fs, ino);
    spin_unlock_irqrestore(&vnode_lock, flags);
    if (*out) {
        return 0;
    }

    // Else make a new one, from the filesystem
    struct vnode *vnode = kmalloc(sizeof(*vnode));
    if (!vnode) {
        return -ENOMEM;
    }
    memset(vnode, 0, sizeof(*vnode));
    vnode->fs = fs;
    vnode->ino = ino;
    int err = fs->ops->vget(fs, ino, vnode);
    if (err) {
        kfree(vnode);
        return err;
    }

    // Look again: put there meanwhile?
    flags = spin_lock_irqsave(&vnode_lock);
    *out = find_cached(fs, ino);
    if (!*out) {
        vnode->refs = 1;
        vnode->next = vnodes;
        vnodes = vnode;
        *out = vnode;
        vnode = nullptr;
    }
    spin_unlock_irqrestore(&vnode_lock, flags);

    // Someone else's won: drop ours
    if (vnode) {
        if (fs->ops->vput) {
            fs->ops->vput(vnode);
        }
        kfree(vnode);
    }
    return 0;
}

struct vnode *vnode_ref(struct vnode *vnode) {
    uint64_t flags = spin_lock_irqsave(&vnode_lock);
    vnode->refs++;
    spin_unlock_irqrestore(&vnode_lock, flags);
    return vnode;
}

static void remove_from_cache(struct vnode *vnode) {
    struct vnode **link = &vnodes;
    while (*link != vnode) {
        link = &(*link)->next;
    }
    *link = vnode->next;
}

// Counted in fs->releasing by whoever took it out of the cache.
static void free_vnode(struct vnode *vnode) {
    struct fs *fs = vnode->fs;
    if (vnode->vobj) {
        // written back first, if it was a page cache of a file still named
        vobj_put(vnode->vobj);
    }
    if (vnode->fs->ops->vput) {
        vnode->fs->ops->vput(vnode);
    }
    kfree(vnode);
    // the last use of fs
    __atomic_sub_fetch(&fs->releasing, 1, __ATOMIC_RELEASE);
}

void vnode_put(struct vnode *vnode) {
    uint64_t flags = spin_lock_irqsave(&vnode_lock);
    bool last = --vnode->refs == 0;
    if (last) {
        remove_from_cache(vnode);
        __atomic_fetch_add(&vnode->fs->releasing, 1, __ATOMIC_RELAXED);
    }
    spin_unlock_irqrestore(&vnode_lock, flags);
    if (last) {
        free_vnode(vnode);
    }
}

// A filesystem with no memory of its own gets a page cache for the file,
// which read and write then keep in step with.
struct vobj *vfs_get_vobj(struct vnode *vnode) {
    if (vnode->fs->vops->get_vobj) {
        return vnode->fs->vops->get_vobj(vnode);
    }
    uint64_t flags = spin_lock_irqsave(&vnode_lock);
    // made already: the common case, a fault on a file mapped before
    if (vnode->vobj) {
        struct vobj *obj = vobj_ref(vnode->vobj);
        spin_unlock_irqrestore(&vnode_lock, flags);
        return obj;
    }
    spin_unlock_irqrestore(&vnode_lock, flags);
    struct vobj *new_obj = vobj_create(vnode);
    if (!new_obj) {
        return nullptr;
    }
    flags = spin_lock_irqsave(&vnode_lock);
    if (!vnode->vobj) {
        vnode->vobj = new_obj; // the vnode's reference
        new_obj = nullptr;
    }
    struct vobj *obj = vobj_ref(vnode->vobj);
    spin_unlock_irqrestore(&vnode_lock, flags);
    if (new_obj) {
        vobj_put(new_obj);
    }
    return obj;
}

static struct vobj *get_page_cache(struct vnode *vnode) {
    return vnode->vobj && vnode->vobj->backing ? vnode->vobj : nullptr;
}

int vfs_fsync(struct vnode *vnode) {
    struct vobj *cache = get_page_cache(vnode);
    int err = cache ? vobj_sync(cache) : 0;
    // the file's blocks and its inode, and more besides
    int blk_err = blk_sync();
    return err ? err : blk_err;
}

// --- permissions -------------------------------------------------------------

int vfs_check_permission(struct vnode *vnode, int mask, bool real) {
    struct cred *cred = &curproc()->cred;
    uid_t uid = real ? cred->ruid : cred->euid;

    // Let root do all, but run a file nobody may run
    if (uid == 0) {
        if ((mask & X_OK) && !S_ISDIR(vnode->mode) && !(vnode->mode & 0111)) {
            return -EACCES;
        }
        return 0;
    }

    // Pick the owner's bits, the group's or the others'
    uint32_t bits = vnode->mode;
    if (uid == vnode->uid) {
        bits >>= 6;
    } else if (cred_is_in_group(cred, vnode->gid, real)) {
        bits >>= 3;
    }
    return ((bits & (uint32_t)mask) == (uint32_t)mask) ? 0 : -EACCES;
}

// In a sticky directory only the owners of the entry or the directory may
// remove or replace it.
static bool can_remove_entry(struct vnode *dir, struct vnode *vnode) {
    uid_t euid = curproc()->cred.euid;
    return !(dir->mode & S_ISVTX) || euid == 0 || euid == dir->uid ||
           euid == vnode->uid;
}

static bool is_dot_or_dotdot(const char *name, size_t len) {
    return name[0] == '.' && (len == 1 || (len == 2 && name[1] == '.'));
}

// --- paths -------------------------------------------------------------------

struct vnode *vfs_get_root() { return vnode_ref(root_mount->root); }

static struct vnode *get_root() { return vnode_ref(root_mount->root); }

static struct vnode *get_cwd() {
    struct proc *proc = curproc();
    uint64_t flags = spin_lock_irqsave(&proc->files_lock);
    struct vnode *cwd = vnode_ref(proc->cwd ? proc->cwd : root_mount->root);
    spin_unlock_irqrestore(&proc->files_lock, flags);
    return cwd;
}

// What a mount's root stands in for, down to the directory it covers.
static struct vnode *get_covered_dir(struct vnode *vnode) {
    while (vnode->root_of && vnode->root_of->covered) {
        vnode = vnode->root_of->covered;
    }
    return vnode;
}

// Whether vnode is the top, for "..".
static bool is_top(struct vnode *vnode) { return vnode == root_mount->root; }

// "..", across mounts; the root is its own parent.
static int get_parent(struct vnode *vnode, struct vnode **out) {
    vnode = get_covered_dir(vnode);
    if (is_top(vnode)) {
        *out = vnode_ref(vnode);
        return 0;
    }
    uint64_t ino;
    int err = vnode->fs->vops->lookup(vnode, "..", 2, &ino);
    return err ? err : vnode_get(vnode->fs, ino, out);
}

// The root of what is mounted on vnode, if anything. Under the lock: not
// unmounted meanwhile.
static struct vnode *get_mounted_root(struct vnode *vnode) {
    if (!vnode->covered_by) {
        return nullptr;
    }
    uint64_t flags = spin_lock_irqsave(&vnode_lock);
    struct vnode *root = vnode->covered_by ? vnode->covered_by->root : nullptr;
    if (root) {
        root->refs++;
    }
    spin_unlock_irqrestore(&vnode_lock, flags);
    return root;
}

// A name in dir, and whatever is mounted on it.
static int lookup_child(struct vnode *dir, const char *name, size_t len,
                        struct vnode **out) {
    if (is_dot_or_dotdot(name, len)) {
        if (len == 1) {
            *out = vnode_ref(dir);
            return 0;
        }
        return get_parent(dir, out);
    }
    uint64_t ino;
    int err = dir->fs->vops->lookup(dir, name, len, &ino);
    if (err) {
        return err;
    }
    struct vnode *vnode;
    if ((err = vnode_get(dir->fs, ino, &vnode)) != 0) {
        return err;
    }
    for (struct vnode *root; (root = get_mounted_root(vnode));) {
        vnode_put(vnode);
        vnode = root;
    }
    *out = vnode;
    return 0;
}

static long read_link(struct vnode *vnode, char *buf, size_t n) {
    return vnode->fs->vops->readlink ? vnode->fs->vops->readlink(vnode, buf, n)
                                     : -EINVAL;
}

#define WALK_PARENT 0x100 // stop short of the last component

struct walk {
    struct vnode *dir;       // WALK_PARENT: where the last one would be
    struct vnode *vnode;     // otherwise: what the path names
    char name[NAME_MAX + 1]; // WALK_PARENT: the last component
    size_t name_len;         // 0 when the path is only "/"
    bool has_slash;          // the last component had a slash after
};

// The next name in a path. No name, len 0, at the end of the path.
struct path_part {
    const char *name;
    size_t len;
    const char *after; // the rest of the path, with its slash if it has one
    bool is_last;
    bool has_slash; // the last one, but with a slash after it
};

static const char *skip_slashes(const char *pos) {
    while (*pos == '/') {
        pos++;
    }
    return pos;
}

static struct path_part cut_name(const char *pos) {
    struct path_part part = {.name = skip_slashes(pos)};
    part.after = part.name;
    while (*part.after && *part.after != '/') {
        part.after++;
    }
    part.len = part.after - part.name;
    part.is_last = *skip_slashes(part.after) == '\0';
    part.has_slash = part.is_last && *part.after == '/';
    return part;
}

// A path that goes on from a link: its target, then rest, what came after the
// link's name. rest is in path itself, which this rewrites; target is PATH_MAX
// of room to work in.
static int follow_link(struct vnode *link, char *path, const char *rest,
                       char *target) {
    long target_len = read_link(link, target, PATH_MAX);
    if (target_len <= 0) {
        return target_len ? (int)target_len : -ENOENT;
    }
    size_t rest_size = strlen(rest) + 1; // with its NUL
    if ((size_t)target_len + rest_size > PATH_MAX) {
        return -ENAMETOOLONG;
    }
    memmove(path + target_len, rest, rest_size);
    memcpy(path, target, target_len);
    return 0;
}

static int walk_path(struct vnode *base, const char *path, int flags,
                     struct walk *walk) {
    // Copy the path: links rewrite it
    size_t path_len = strlen(path);
    if (!path_len) {
        return -ENOENT;
    }
    if (path_len >= PATH_MAX) {
        return -ENAMETOOLONG;
    }
    char *buf = kmalloc(PATH_MAX), *target = kmalloc(PATH_MAX);
    if (!buf || !target) {
        kfree(buf);
        kfree(target);
        return -ENOMEM;
    }
    memcpy(buf, path, path_len + 1);

    // Start at the root, or at base, or at the cwd
    struct vnode *cur = path[0] == '/' ? get_root()
                        : base         ? vnode_ref(base)
                                       : get_cwd();
    const char *pos = buf;
    int link_count = 0;
    int err = 0;
    *walk = (struct walk){0};

    while (1) {
        // No more names: cur is what the path names
        struct path_part part = cut_name(pos);
        if (!part.len) {
            // all slashes
            walk->dir = (flags & WALK_PARENT) ? vnode_ref(cur) : nullptr;
            walk->vnode = cur;
            cur = nullptr;
            break;
        }

        // Check the name, and that cur can have it
        if (part.len > NAME_MAX) {
            err = -ENAMETOOLONG;
            break;
        }
        if (!S_ISDIR(cur->mode)) {
            err = -ENOTDIR;
            break;
        }
        if ((err = vfs_check_permission(cur, X_OK, flags & VFS_REAL)) != 0) {
            break;
        }

        // Stop at the last name, if its parent is what was asked for
        if (part.is_last && (flags & WALK_PARENT)) {
            memcpy(walk->name, part.name, part.len);
            walk->name[part.len] = '\0';
            walk->name_len = part.len;
            walk->has_slash = part.has_slash;
            walk->dir = cur;
            cur = nullptr;
            break;
        }

        // Look it up
        struct vnode *next;
        if ((err = lookup_child(cur, part.name, part.len, &next)) != 0) {
            break;
        }

        // Follow a link: go on from here, or from the root, with the path it
        // makes
        bool follow = !part.is_last || part.has_slash || (flags & VFS_FOLLOW);
        if (S_ISLNK(next->mode) && follow) {
            link_count++;
            err = link_count > SYMLOOP_MAX
                      ? -ELOOP
                      : follow_link(next, buf, part.after, target);
            vnode_put(next);
            if (err) {
                break;
            }
            pos = buf;
            if (buf[0] == '/') {
                vnode_put(cur);
                cur = get_root();
            }
            continue;
        }

        // Move on to it
        vnode_put(cur);
        cur = next;
        pos = part.after;
        if (part.has_slash && !S_ISDIR(cur->mode)) {
            err = -ENOTDIR;
            break;
        }
    }

    // Give back what is left
    if (cur) {
        vnode_put(cur);
    }
    kfree(buf);
    kfree(target);
    return err;
}

static void walk_put(struct walk *walk) {
    if (walk->dir) {
        vnode_put(walk->dir);
    }
    if (walk->vnode) {
        vnode_put(walk->vnode);
    }
}

int vfs_lookup(struct vnode *base, const char *path, int flags,
               struct vnode **out) {
    struct walk walk;
    int err = walk_path(base, path, flags & (VFS_FOLLOW | VFS_REAL), &walk);
    if (!err) {
        *out = walk.vnode;
    }
    return err;
}

// The parent and the last name, which is left to the caller to look up.
static int walk_parent(struct vnode *base, const char *path,
                       struct walk *walk) {
    int err = walk_path(base, path, WALK_PARENT, walk);
    if (!err && walk->name_len) {
        err = lookup_child(walk->dir, walk->name, walk->name_len, &walk->vnode);
        if (err == -ENOENT) {
            return 0; // the caller sees that there is no vnode
        }
        if (err) {
            walk_put(walk);
        }
    }
    return err;
}

// Something new may go in dir: it is still linked, and ours to write.
static int check_can_create(struct vnode *dir) {
    if (dir->nlink == 0) {
        return -ENOENT; // removed, though still someone's cwd
    }
    return vfs_check_permission(dir, W_OK | X_OK, false);
}

// --- mounts ------------------------------------------------------------------

static struct mount *make_mount(struct fs *fs) {
    struct mount *mount = kmalloc(sizeof(*mount));
    if (!mount) {
        return nullptr;
    }
    fs->dev = next_dev++;
    mount->fs = fs;
    mount->covered = nullptr;
    mount->path[0] = '/', mount->path[1] = 0;
    mount->next = nullptr;
    if (vnode_get(fs, fs->root_ino, &mount->root) != 0) {
        kfree(mount);
        return nullptr;
    }
    mount->root->root_of = mount;
    return mount;
}

int vfs_mount_root(struct fs *fs) {
    struct mount *mount = make_mount(fs);
    if (!mount) {
        return -ENOMEM;
    }
    mutex_init(&tree_lock);
    root_mount = mount;
    return 0;
}

int vfs_mount(const char *path, struct fs *fs) {
    // Find the directory to cover
    struct vnode *vnode;
    int err = vfs_lookup(nullptr, path, VFS_FOLLOW, &vnode);
    if (err) {
        return err;
    }
    if (!S_ISDIR(vnode->mode) || vnode->covered_by) {
        err = S_ISDIR(vnode->mode) ? -EBUSY : -ENOTDIR;
        vnode_put(vnode);
        return err;
    }

    // Make a mount, with its path
    struct mount *mount = make_mount(fs);
    if (!mount) {
        vnode_put(vnode);
        return -ENOMEM;
    }
    size_t i = 0;
    for (; path[i] && i < sizeof mount->path - 1; i++) {
        mount->path[i] = path[i];
    }
    mount->path[i] = 0;

    // Cover it; add it at the end of the list
    uint64_t flags = spin_lock_irqsave(&vnode_lock); // as umount takes it off
    mount->covered = vnode;                          // keeps the reference
    vnode->covered_by = mount;
    struct mount **end = &mount_list;
    while (*end) {
        end = &(*end)->next;
    }
    *end = mount;
    spin_unlock_irqrestore(&vnode_lock, flags);
    return 0;
}

// For going through them all: the root's, then the list.
static struct mount *next_mount(const struct mount *mount) {
    return mount == root_mount ? mount_list : mount->next;
}

bool vfs_is_blk_mounted(struct blkdev *dev) {
    // none unmounted, and freed, under us
    uint64_t flags = spin_lock_irqsave(&vnode_lock);
    bool found = false;
    for (struct mount *mount = root_mount; mount; mount = next_mount(mount)) {
        struct blkdev *mounted_dev = mount->fs->blk;
        found |= mounted_dev &&
                 (mounted_dev == dev || mounted_dev->parent_disk == dev ||
                  dev->parent_disk == mounted_dev);
    }
    spin_unlock_irqrestore(&vnode_lock, flags);
    return found;
}

// The mount whose root path names; the root filesystem's too if root says so.
static struct mount *find_mount(const char *path, bool root, int *err) {
    struct vnode *vnode;
    if ((*err = vfs_lookup(nullptr, path, VFS_FOLLOW, &vnode)) != 0) {
        return nullptr;
    }
    struct mount *mount = vnode->root_of;
    vnode_put(vnode);
    if (!mount || (mount == root_mount && !root)) {
        *err = mount ? -EBUSY : -EINVAL;
        return nullptr;
    }
    return mount;
}

int vfs_remount(const char *path, bool ro) {
    int err;
    struct mount *mount = find_mount(path, true, &err);
    if (!mount) {
        return err;
    }
    if (!mount->fs->ops->remount) {
        return 0;
    }
    blk_sync();
    err = mount->fs->ops->remount(mount->fs, ro);
    blk_sync();
    return err;
}

// Something but the mount itself uses it, or a vnode of it is still being let
// go.
static bool is_mount_busy(struct mount *mount) {
    struct fs *fs = mount->fs;
    if (__atomic_load_n(&fs->releasing, __ATOMIC_ACQUIRE)) {
        return true;
    }
    for (struct vnode *vnode = vnodes; vnode; vnode = vnode->next) {
        if (vnode->fs == fs && vnode->refs > (vnode == mount->root ? 1 : 0)) {
            return true;
        }
    }
    return false;
}

// fs's vnodes in the list at link, moved to the one at taken.
static void take_vnodes(struct vnode **link, struct fs *fs,
                        struct vnode **taken) {
    while (*link) {
        struct vnode *vnode = *link;
        if (vnode->fs != fs) {
            link = &vnode->next;
            continue;
        }
        *link = vnode->next;
        vnode->next = *taken;
        *taken = vnode;
        __atomic_fetch_add(&fs->releasing, 1, __ATOMIC_RELAXED);
    }
}

// Only when nothing holds anything of it but the mount itself; the idle ones go
// first.
int vfs_umount(const char *path) {
    // Find the mount
    int err;
    struct mount *mount = find_mount(path, false, &err);
    if (!mount) {
        return err;
    }

    // Busy? Else take its vnodes out of the cache
    struct fs *fs = mount->fs;
    uint64_t flags = spin_lock_irqsave(&vnode_lock);
    if (is_mount_busy(mount)) {
        spin_unlock_irqrestore(&vnode_lock, flags);
        return -EBUSY;
    }
    struct vnode *to_free = nullptr;
    take_vnodes(&vnodes, fs, &to_free);

    // Take it off the list of mounts
    for (struct mount **link = &mount_list; *link; link = &(*link)->next) {
        if (*link == mount) {
            *link = mount->next;
            break;
        }
    }
    mount->covered->covered_by = nullptr;
    spin_unlock_irqrestore(&vnode_lock, flags);

    // Release them, write back, shut it down
    while (to_free) {
        struct vnode *vnode = to_free;
        to_free = vnode->next;
        free_vnode(vnode);
    }
    vnode_put(mount->covered);
    blk_sync();
    if (fs->ops->shutdown) {
        fs->ops->shutdown(fs);
    }
    blk_sync();
    if (fs->blk) {
        blk_invalidate(fs->blk); // what it cached is no one's now
    }
    if (fs->ops->destroy) {
        fs->ops->destroy(fs);
    }
    kfree(mount);
    return 0;
}

void vfs_shutdown() {
    blk_sync();
    for (struct mount *mount = root_mount; mount; mount = next_mount(mount)) {
        if (mount->fs->ops->shutdown) {
            mount->fs->ops->shutdown(mount->fs);
        }
    }
    blk_sync();
}

void vfs_report_mounts(struct kbuf *buf) {
    // none unmounted, and freed, under us
    uint64_t flags = spin_lock_irqsave(&vnode_lock);
    for (struct mount *mount = root_mount; mount; mount = next_mount(mount)) {
        const struct fs *fs = mount->fs;
        kbuf_printf(buf, "%s ", fs->name ? fs->name : "none");
        kbuf_put_word(buf, mount->path);
        kbuf_printf(buf, fs->vops->write ? " rw" : " ro");
        if (fs->blk) { // and what it is on
            kbuf_printf(buf, " /dev/%s", fs->blk->name);
        }
        kbuf_printf(buf, "\n");
    }
    spin_unlock_irqrestore(&vnode_lock, flags);
}

// --- files backed by vnodes --------------------------------------------------

// RLIMIT_FSIZE: what may be written at offset, with SIGXFSZ when that is
// nothing at all.
static long limit_write_size(uint64_t offset, size_t size) {
    uint64_t limit = rlimit_get(RLIMIT_FSIZE);
    if (limit == RLIM_INFINITY || offset + size <= limit) {
        return size;
    }
    if (offset >= limit) {
        signal_send(curproc(), SIGXFSZ);
        return -EFBIG;
    }
    return limit - offset;
}

long vnode_write(struct vnode *vnode, const void *buf, size_t size,
                 uint64_t offset) {
    if (!vnode->fs->vops->write) {
        return -EROFS; // remounted read-only since it was opened
    }
    long room = size ? limit_write_size(offset, size) : 0;
    if (room < 0) {
        return room;
    }
    if (size) {
        vfs_touch(vnode, VFS_MTIME | VFS_CTIME, false); // the write stores them
    }
    return vnode->fs->vops->write(vnode, buf, room, offset);
}

#define BOUNCE_SIZE 4096

// Filesystems see only kernel buffers: a fault on the user's could need the
// very locks they hold. So file data goes through a bounce buffer.
// The same, to a user's buffer, by way of one of the kernel's.
long vnode_read_user(struct vnode *vnode, void *user_buf, size_t size,
                     uint64_t offset) {
    // Get a bounce buffer
    char *bounce = kmalloc(BOUNCE_SIZE);
    if (!bounce) {
        return -ENOMEM;
    }
    size_t done = 0;
    long err = 0;
    while (done < size) {
        // Read a chunk, copy it out
        size_t chunk = size - done < BOUNCE_SIZE ? size - done : BOUNCE_SIZE;
        long got = vnode->fs->vops->read(vnode, bounce, chunk, offset + done);
        if (got > 0 && get_page_cache(vnode)) {
            // mmap's writes
            vobj_read_present(vnode->vobj, offset + done, bounce, got);
        }
        if (got > 0 &&
            copy_to_user((char *)user_buf + done, bounce, got) != 0) {
            got = -EFAULT;
        }
        if (got <= 0) {
            err = got;
            break;
        }
        done += got;
        if ((size_t)got < chunk) {
            break;
        }
    }
    kfree(bounce);
    return done ? (long)done : err;
}

long vnode_write_user(struct vnode *vnode, const void *user_buf, size_t size,
                      uint64_t offset) {
    // Check once for all the parts: a write that stops at the limit sends no
    // signal
    long room = size ? limit_write_size(offset, size) : 0;
    if (room < 0) {
        return room;
    }
    size = room;
    char *bounce = kmalloc(BOUNCE_SIZE);
    if (!bounce) {
        return -ENOMEM;
    }
    size_t done = 0;
    long err = 0;
    while (done < size) {
        size_t chunk = size - done < BOUNCE_SIZE ? size - done : BOUNCE_SIZE;
        if (copy_from_user(bounce, (const char *)user_buf + done, chunk) != 0) {
            err = -EFAULT;
            break;
        }
        long written = vnode_write(vnode, bounce, chunk, offset + done);
        if (written > 0 && get_page_cache(vnode)) {
            vobj_write_present(vnode->vobj, offset + done, bounce, written);
        }
        if (written <= 0) {
            err = written;
            break;
        }
        done += written;
        if ((size_t)written < chunk) {
            break;
        }
    }
    kfree(bounce);
    return done ? (long)done : err;
}

static long vnode_file_read(struct file *file, void *buf, size_t size) {
    struct vnode *vnode = file->vnode;
    if (S_ISDIR(vnode->mode)) {
        return -EISDIR;
    }
    long got = vnode_read_user(vnode, buf, size, file->offset);
    if (got > 0) {
        file->offset += got;
        vfs_touch_atime(vnode);
    }
    return got;
}

static long vnode_file_write(struct file *file, const void *buf, size_t size) {
    struct vnode *vnode = file->vnode;
    bool append = file->flags & O_APPEND;
    if (append) {
        // no other append between taking the end and writing there
        mutex_lock(&vnode->append);
        file->offset = vnode->size;
    }
    long done = vnode_write_user(vnode, buf, size, file->offset);
    if (done > 0) {
        file->offset += done;
    }
    if (append) {
        mutex_unlock(&vnode->append);
    }
    return done;
}

static long vnode_file_size(struct file *file) { return file->vnode->size; }

static int vnode_file_poll(struct file *file) {
    (void)file;
    return POLLIN | POLLOUT; // regular files never block
}

static const struct file_ops vnode_file_ops = {
    .read = vnode_file_read,
    .write = vnode_file_write,
    .size = vnode_file_size,
    .poll = vnode_file_poll,
};

// Owner and group for something new in dir; a setgid directory hands its
// group down, as on Linux and the BSDs.
static void choose_owner(struct vnode *dir, uint32_t *uid, uint32_t *gid) {
    struct cred *cred = &curproc()->cred;
    *uid = cred->euid;
    *gid = (dir->mode & S_ISGID) ? dir->gid : cred->egid;
}

// The filesystem has changed the names in dir, or failed to, as err says.
static void finish_dir_change(struct vnode *dir, int err) {
    if (!err) {
        vfs_touch(dir, VFS_MTIME | VFS_CTIME, true);
    }
}

static int make_node(struct vnode *dir, const char *name, size_t len,
                     uint32_t mode, uint64_t rdev, struct vnode **out) {
    uint32_t uid, gid;
    uint64_t ino;
    choose_owner(dir, &uid, &gid);
    struct cred *cred = &curproc()->cred;
    if (cred->euid != 0 && !cred_is_in_group(cred, gid, false)) {
        mode &= ~(uint32_t)S_ISGID; // as chmod: not for a group we are not in
    }
    int err = check_can_create(dir);
    if (!err) {
        err = dir->fs->vops->create
                  ? dir->fs->vops->create(dir, name, len, mode, rdev, uid, gid,
                                          &ino)
                  : -EROFS;
        finish_dir_change(dir, err);
    }
    if (!err && out) {
        err = vnode_get(dir->fs, ino, out);
    }
    return err;
}

int vfs_open_vnode(struct vnode *vnode, int flags, struct file **out) {
    int access = flags & O_ACCMODE;
    int err = 0;

    // Files and directories
    if (S_ISREG(vnode->mode) || S_ISDIR(vnode->mode)) {
        if (access != O_RDONLY && S_ISDIR(vnode->mode)) {
            return -EISDIR;
        }
        if (access != O_RDONLY && !vnode->fs->vops->write) {
            return -EROFS;
        }
        if ((flags & O_TRUNC) && access != O_RDONLY && S_ISREG(vnode->mode) &&
            (err = vfs_truncate(vnode, 0)) != 0) {
            return err;
        }
        if (!(*out = file_create(&vnode_file_ops, flags, nullptr))) {
            return -ENOMEM;
        }
        (*out)->vnode = vnode_ref(vnode);
        return 0;
    }

    // FIFOs
    if (S_ISFIFO(vnode->mode)) {
        return fifo_open(vnode, flags, out);
    }

    // Not links, nor sockets
    if (S_ISLNK(vnode->mode)) {
        return -ELOOP;
    }

    // Devices: call their own open
    return vnode->fs->ops->open ? vnode->fs->ops->open(vnode, flags, out)
                                : -ENXIO;
}

// Only a handle for *at, fchdir and fstat; nothing is checked but search.
static int open_path_only(struct vnode *base, const char *path, int flags,
                          struct file **out) {
    struct vnode *vnode;
    int err =
        vfs_lookup(base, path, (flags & O_NOFOLLOW) ? 0 : VFS_FOLLOW, &vnode);
    if (err) {
        return err;
    }
    if ((flags & O_DIRECTORY) && !S_ISDIR(vnode->mode)) {
        err = -ENOTDIR;
    } else if (!(*out = file_create(&vnode_file_ops, O_PATH, nullptr))) {
        err = -ENOMEM;
    } else {
        (*out)->vnode = vnode;
        return 0;
    }
    vnode_put(vnode);
    return err;
}

static int open_or_create(struct vnode *base, const char *path, int flags,
                          uint32_t mode, struct vnode **out, bool *created,
                          int depth);

// The last name is a link: what it names is opened, or created.
static int create_through_link(struct walk *walk, int flags, uint32_t mode,
                               struct vnode **out, bool *created, int depth) {
    if (depth >= SYMLOOP_MAX) {
        return -ELOOP;
    }
    char *target = kmalloc(PATH_MAX);
    if (!target) {
        return -ENOMEM;
    }
    long target_len = read_link(walk->vnode, target, PATH_MAX - 1);
    int err = target_len ? (int)target_len : -ENOENT;
    if (target_len > 0) {
        target[target_len] = '\0';
        err = open_or_create(walk->dir, target, flags, mode, out, created,
                             depth + 1);
    }
    kfree(target);
    return err;
}

// O_CREAT: the last component may be missing, or a symlink to something
// missing, which is then created. With tree_lock held.
static int open_or_create(struct vnode *base, const char *path, int flags,
                          uint32_t mode, struct vnode **out, bool *created,
                          int depth) {
    struct walk walk;
    int err = walk_parent(base, path, &walk);
    if (err) {
        return err;
    }

    // Make it, follow the link, or take what is there
    if (!walk.name_len || is_dot_or_dotdot(walk.name, walk.name_len) ||
        walk.has_slash) {
        err = -EISDIR;
    } else if (!walk.vnode) {
        err =
            make_node(walk.dir, walk.name, walk.name_len,
                      S_IFREG | (mode & MODE_BITS & ~curproc()->umask), 0, out);
        *created = !err;
    } else if (flags & O_EXCL) {
        err = -EEXIST;
    } else if (S_ISLNK(walk.vnode->mode) && (flags & O_NOFOLLOW)) {
        err = -ELOOP;
    } else if (S_ISLNK(walk.vnode->mode)) {
        err = create_through_link(&walk, flags, mode, out, created, depth);
    } else {
        *out = vnode_ref(walk.vnode);
    }
    walk_put(&walk);
    return err;
}

// The permissions that opening a file this way takes.
static int get_open_mask(int flags) {
    int access = flags & O_ACCMODE;
    int mask = access == O_RDONLY   ? R_OK
               : access == O_WRONLY ? W_OK
                                    : R_OK | W_OK;
    return (flags & O_TRUNC) ? mask | W_OK : mask;
}

int vfs_open(struct vnode *base, const char *path, int flags, uint32_t mode,
             struct file **out) {
    if (flags & O_PATH) {
        return open_path_only(base, path, flags, out);
    }
    if ((flags & O_CREAT) && (flags & O_DIRECTORY)) {
        return -EINVAL; // as Linux: never creates a directory
    }

    // Find the file, or make it
    struct vnode *vnode;
    bool created = false;
    int err;
    if (flags & O_CREAT) {
        mutex_lock(&tree_lock);
        err = open_or_create(base, path, flags, mode, &vnode, &created, 0);
        mutex_unlock(&tree_lock);
    } else {
        err = vfs_lookup(base, path, (flags & O_NOFOLLOW) ? 0 : VFS_FOLLOW,
                         &vnode);
    }
    if (err) {
        return err;
    }

    // Check it may be opened this way
    int mask = get_open_mask(flags);
    if ((flags & O_NOFOLLOW) && S_ISLNK(vnode->mode)) {
        err = -ELOOP;
    } else if ((flags & O_DIRECTORY) && !S_ISDIR(vnode->mode)) {
        err = -ENOTDIR;
    } else if (!created) { // the creator gets the access it asked for
        err = vfs_check_permission(vnode, mask, false);
    }

    // Open it
    if (!err) {
        err = vfs_open_vnode(vnode, flags & ~(created ? O_TRUNC : 0), out);
    }
    vnode_put(vnode);
    return err;
}

// A change to the names starts: what is looked up here stays so until
// change_end.
static int change_begin(struct vnode *base, const char *path,
                        struct walk *walk) {
    mutex_lock(&tree_lock);
    int err = walk_parent(base, path, walk);
    if (err) {
        mutex_unlock(&tree_lock);
    }
    return err;
}

static void change_end(struct walk *walk) {
    walk_put(walk);
    mutex_unlock(&tree_lock);
}

// For anything but a directory, whose name may have a slash after it.
static int check_new_name(const struct walk *walk) {
    if (!walk->name_len || walk->vnode) {
        return -EEXIST;
    }
    return walk->has_slash ? -ENOENT : 0;
}

int vfs_mkdir(struct vnode *base, const char *path, uint32_t mode) {
    struct walk walk;
    int err = change_begin(base, path, &walk);
    if (err) {
        return err;
    }

    // Make it, if it is not there and we may
    struct vnode *dir = walk.dir;
    if (!walk.name_len || walk.vnode) {
        err = -EEXIST;
    } else if ((err = check_can_create(dir)) == 0) {
        uint32_t uid, gid;
        choose_owner(dir, &uid, &gid);
        mode = S_IFDIR | (mode & MODE_BITS & ~curproc()->umask) |
               (dir->mode & S_ISGID);
        err = dir->fs->vops->mkdir
                  ? dir->fs->vops->mkdir(dir, walk.name, walk.name_len, mode,
                                         uid, gid)
                  : -EROFS;
        finish_dir_change(dir, err);
    }
    change_end(&walk);
    return err;
}

int vfs_mknod(struct vnode *base, const char *path, uint32_t mode,
              uint64_t rdev) {
    // Check the type, and that we may make one
    uint32_t type = (mode & S_IFMT) ? mode & S_IFMT : S_IFREG;
    if (type != S_IFREG && type != S_IFIFO && type != S_IFCHR &&
        type != S_IFBLK && type != S_IFSOCK) {
        return -EINVAL;
    }
    bool is_device = type == S_IFCHR || type == S_IFBLK;
    if (is_device && curproc()->cred.euid != 0) {
        return -EPERM;
    }
    if (is_device && rdev >> 20) {
        return -EINVAL; // only a major of 12 bits and a minor of 8 have room
    }

    // Make it, if it is not there
    struct walk walk;
    int err = change_begin(base, path, &walk);
    if (err) {
        return err;
    }
    err = check_new_name(&walk);
    if (!err) {
        err = make_node(walk.dir, walk.name, walk.name_len,
                        type | (mode & MODE_BITS & ~curproc()->umask),
                        is_device ? rdev : 0, nullptr);
    }
    change_end(&walk);
    return err;
}

int vfs_symlink(const char *target, struct vnode *base, const char *path) {
    // Check the target is sane
    size_t target_len = strlen(target);
    if (!target_len) {
        return -ENOENT;
    }
    if (target_len >= PATH_MAX) {
        return -ENAMETOOLONG;
    }

    // Make it, if it is not there and we may
    struct walk walk;
    int err = change_begin(base, path, &walk);
    if (err) {
        return err;
    }
    struct vnode *dir = walk.dir;
    if ((err = check_new_name(&walk)) != 0) {
    } else if ((err = check_can_create(dir)) == 0) {
        uint32_t uid, gid;
        choose_owner(dir, &uid, &gid);
        err = dir->fs->vops->symlink
                  ? dir->fs->vops->symlink(dir, walk.name, walk.name_len,
                                           target, target_len, uid, gid)
                  : -EROFS;
        finish_dir_change(dir, err);
    }
    change_end(&walk);
    return err;
}

long vfs_readlink(struct vnode *base, const char *path, char *buf, size_t n) {
    struct vnode *vnode;
    long err = vfs_lookup(base, path, 0, &vnode);
    if (err) {
        return err;
    }
    err = S_ISLNK(vnode->mode) ? read_link(vnode, buf, n) : -EINVAL;
    if (err >= 0) {
        vfs_touch_atime(vnode);
    }
    vnode_put(vnode);
    return err;
}

#define LINK_MAX 65000 // ext2's

int vfs_link(struct vnode *old_base, const char *old_path,
             struct vnode *new_base, const char *new_path, int flags) {
    // Find the file, and the new name's parent
    mutex_lock(&tree_lock);
    struct vnode *vnode;
    int err = vfs_lookup(old_base, old_path, flags & VFS_FOLLOW, &vnode);
    if (err) {
        mutex_unlock(&tree_lock);
        return err;
    }
    struct walk walk;
    if ((err = walk_parent(new_base, new_path, &walk)) != 0) {
        vnode_put(vnode);
        mutex_unlock(&tree_lock);
        return err;
    }

    // Name it, unless there is a reason not to
    if (S_ISDIR(vnode->mode)) {
        err = -EPERM;
    } else if ((err = check_new_name(&walk)) != 0) {
    } else if (walk.dir->fs != vnode->fs) {
        err = -EXDEV;
    } else if (vnode->nlink >= LINK_MAX) {
        err = -EMLINK;
    } else if (vnode->nlink == 0) {
        err = -ENOENT; // unlinked while open
    } else if ((err = check_can_create(walk.dir)) == 0) {
        vfs_touch(vnode, VFS_CTIME, false); // stored with the link count
        err = walk.dir->fs->vops->link
                  ? walk.dir->fs->vops->link(walk.dir, walk.name, walk.name_len,
                                             vnode)
                  : -EROFS;
        finish_dir_change(walk.dir, err);
    }
    vnode_put(vnode);
    change_end(&walk);
    return err;
}

static bool is_mount_point(const struct vnode *vnode) {
    return vnode->covered_by || vnode->root_of;
}

// Every reason not to remove the name; want_dir is rmdir's.
static int check_remove(const struct walk *walk, bool want_dir) {
    if (!walk->name_len) {
        return -EBUSY;
    }
    if (is_dot_or_dotdot(walk->name, walk->name_len)) {
        return !want_dir ? -EISDIR : walk->name_len == 1 ? -EINVAL : -ENOTEMPTY;
    }
    struct vnode *victim = walk->vnode;
    if (!victim) {
        return -ENOENT;
    }
    int err = vfs_check_permission(walk->dir, W_OK | X_OK, false);
    if (err) {
        return err;
    }
    if (is_mount_point(victim)) {
        return -EBUSY;
    }
    if (!can_remove_entry(walk->dir, victim)) {
        return -EPERM;
    }
    if (want_dir) {
        return S_ISDIR(victim->mode) ? 0 : -ENOTDIR;
    }
    if (S_ISDIR(victim->mode)) {
        return -EISDIR;
    }
    return walk->has_slash ? -ENOTDIR : 0;
}

static int remove_name(struct vnode *base, const char *path, bool want_dir) {
    struct walk walk;
    int err = change_begin(base, path, &walk);
    if (err) {
        return err;
    }

    // Unlink it, or remove the directory
    struct vnode *dir = walk.dir, *victim = walk.vnode;
    err = check_remove(&walk, want_dir);
    if (!err) {
        int (*op)(struct vnode *, const char *, size_t, struct vnode *) =
            want_dir ? dir->fs->vops->rmdir : dir->fs->vops->unlink;
        vfs_touch(victim, VFS_CTIME, false); // stored with its link count
        err = op ? op(dir, walk.name, walk.name_len, victim) : -EROFS;
        finish_dir_change(dir, err);
    }
    change_end(&walk);
    return err;
}

int vfs_unlink(struct vnode *base, const char *path) {
    return remove_name(base, path, false);
}
int vfs_rmdir(struct vnode *base, const char *path) {
    return remove_name(base, path, true);
}

// Whether dir is vnode or lies somewhere below it.
static bool is_below(struct vnode *dir, struct vnode *vnode) {
    // Climb, as far as the top of this filesystem: rename stays inside it
    struct vnode *cur = vnode_ref(dir);
    while (cur != vnode && !cur->root_of && cur != root_mount->root) {
        struct vnode *parent;
        if (get_parent(cur, &parent) != 0) {
            break;
        }
        vnode_put(cur);
        cur = parent;
    }
    bool found = cur == vnode;
    vnode_put(cur);
    return found;
}

static int check_rename(struct walk *from, struct walk *to, int flags) {
    struct vnode *moved = from->vnode, *victim = to->vnode;
    int err;

    // Reject names that cannot move
    if (!from->name_len || !to->name_len) {
        return -EBUSY;
    }
    if (is_dot_or_dotdot(from->name, from->name_len) ||
        is_dot_or_dotdot(to->name, to->name_len)) {
        return -EINVAL;
    }
    if (!moved) {
        return -ENOENT;
    }

    // Check it is the same filesystem; check permission
    if (from->dir->fs != to->dir->fs) {
        return -EXDEV;
    }
    if ((err = vfs_check_permission(from->dir, W_OK | X_OK, false)) != 0 ||
        (err = check_can_create(to->dir)) != 0) {
        return err;
    }
    if (!can_remove_entry(from->dir, moved) ||
        (victim && !can_remove_entry(to->dir, victim))) {
        return -EPERM;
    }

    // Not a mount point
    if (is_mount_point(moved) || (victim && is_mount_point(victim))) {
        return -EBUSY;
    }

    // A directory only for a directory
    bool is_dir = S_ISDIR(moved->mode);
    if ((from->has_slash || to->has_slash) && !is_dir) {
        return -ENOTDIR;
    }
    if (victim && (flags & RENAME_NOREPLACE)) {
        return -EEXIST;
    }
    if (victim && victim != moved) {
        if (is_dir && !S_ISDIR(victim->mode)) {
            return -ENOTDIR;
        }
        if (!is_dir && S_ISDIR(victim->mode)) {
            return -EISDIR;
        }
    }

    // A directory elsewhere: not into itself
    if (is_dir && from->dir != to->dir) {
        if (is_below(to->dir, moved)) {
            return -EINVAL; // into itself
        }
        if ((err = vfs_check_permission(moved, W_OK, false)) != 0) {
            return err; // its ".." changes
        }
    }
    return 0;
}

int vfs_rename(struct vnode *old_base, const char *old_path,
               struct vnode *new_base, const char *new_path, int flags) {
    if (flags & ~RENAME_NOREPLACE) {
        return -EINVAL;
    }

    // Find both names
    struct walk from, to;
    int err = change_begin(old_base, old_path, &from);
    if (err) {
        return err;
    }
    if ((err = walk_parent(new_base, new_path, &to)) != 0) {
        change_end(&from);
        return err;
    }

    // Check, then move it
    struct vnode *moved = from.vnode, *victim = to.vnode;
    err = check_rename(&from, &to, flags);
    if (!err && moved != victim) { // the same file twice: nothing to do
        const struct vnode_ops *vops = to.dir->fs->vops;
        vfs_touch(moved, VFS_CTIME, false);
        if (victim) {
            vfs_touch(victim, VFS_CTIME, false);
        }
        err = vops->rename
                  ? vops->rename(from.dir, from.name, from.name_len, to.dir,
                                 to.name, to.name_len, moved, victim)
                  : -EROFS;
        finish_dir_change(from.dir, err);
        finish_dir_change(to.dir, err);
    }
    walk_put(&to);
    change_end(&from);
    return err;
}

int vfs_truncate(struct vnode *vnode, int64_t size) {
    // Allow regular files only, on a writable filesystem
    if (S_ISDIR(vnode->mode)) {
        return -EISDIR;
    }
    if (!S_ISREG(vnode->mode) || size < 0) {
        return -EINVAL;
    }
    if (!vnode->fs->vops->truncate) {
        return -EROFS;
    }

    // Check it is not past RLIMIT_FSIZE
    uint64_t limit = rlimit_get(RLIMIT_FSIZE);
    if (limit != RLIM_INFINITY && (uint64_t)size > limit) {
        signal_send(curproc(), SIGXFSZ);
        return -EFBIG;
    }

    // Truncate it; the cached pages too
    vfs_touch(vnode, VFS_MTIME | VFS_CTIME, false);
    int err = vnode->fs->vops->truncate(vnode, size);
    if (!err && get_page_cache(vnode)) {
        vobj_truncate(vnode->vobj, size);
    }
    return err;
}

long vnode_read(struct vnode *vnode, void *buf, size_t size, uint64_t offset) {
    // Read until size, or the end
    size_t got = 0;
    while (got < size) {
        long result = vnode->fs->vops->read(vnode, (uint8_t *)buf + got,
                                            size - got, offset + got);
        if (result <= 0) {
            if (result < 0) {
                return result;
            }
            break;
        }
        got += result;
    }

    // Lay shared mappings' writes on top
    if (got && get_page_cache(vnode)) {
        // what shared mappings wrote
        vobj_read_present(vnode->vobj, offset, buf, got);
    }
    return got;
}

int vfs_check_program(struct vnode *vnode) {
    return S_ISREG(vnode->mode) ? vfs_check_permission(vnode, X_OK, false)
                                : -EACCES;
}

int vfs_open_program(const char *path, struct vnode **out) {
    struct vnode *vnode;
    int err = vfs_lookup(nullptr, path, VFS_FOLLOW, &vnode);
    if (err) {
        return err;
    }
    err = vfs_check_program(vnode);
    if (err) {
        vnode_put(vnode);
        return err;
    }
    *out = vnode;
    return 0;
}

int vfs_check_access(struct vnode *base, const char *path, int mask,
                     int flags) {
    struct vnode *vnode;
    int err = vfs_lookup(base, path, flags, &vnode);
    if (err) {
        return err;
    }

    // Check the permissions, and that it can be written at all
    bool real = (flags & VFS_REAL) != 0;
    err = mask ? vfs_check_permission(vnode, mask, real) : 0; // F_OK: existence
    if (!err && (mask & W_OK) &&
        (S_ISREG(vnode->mode) || S_ISDIR(vnode->mode) ||
         S_ISLNK(vnode->mode)) &&
        !vnode->fs->vops->write) {
        err = -EROFS; // devices stay writable on a read-only filesystem
    }
    vnode_put(vnode);
    return err;
}

int vfs_chdir(struct vnode *dir) {
    // Check it is a directory we may search
    if (!S_ISDIR(dir->mode)) {
        return -ENOTDIR;
    }
    int err = vfs_check_permission(dir, X_OK, false);
    if (err) {
        return err;
    }

    // Swap it in
    struct proc *proc = curproc();
    struct vnode *new_dir = vnode_ref(dir);
    uint64_t flags = spin_lock_irqsave(&proc->files_lock);
    struct vnode *old = proc->cwd;
    proc->cwd = new_dir;
    spin_unlock_irqrestore(&proc->files_lock, flags);
    if (old) {
        vnode_put(old);
    }
    return 0;
}

// The name vnode has in parent, found by its inode number.
static int find_name(struct vnode *parent, struct vnode *vnode,
                     struct vfs_dirent *entry) {
    uint64_t pos = 0;
    int got;
    while ((got = parent->fs->vops->readdir(parent, &pos, entry)) > 0) {
        size_t len = strlen(entry->name);
        if (entry->ino == vnode->ino && !is_dot_or_dotdot(entry->name, len)) {
            return 0;
        }
    }
    return got < 0 ? got : -ENOENT;
}

// Climbs from the cwd, as there is no name cache to ask.
long vfs_getcwd(char *buf, size_t size) {
    // Get buffers; is the directory still there?
    char *path = kmalloc(PATH_MAX);
    struct vfs_dirent *entry = kmalloc(sizeof(*entry));
    struct vnode *vnode = get_cwd();
    size_t start = PATH_MAX - 1;
    long err = !path || !entry ? -ENOMEM : 0;
    if (!err && vnode->nlink == 0) {
        err = -ENOENT; // removed
    }
    if (!err) {
        path[start] = '\0';
    }

    // Walk up to the top, a name at a time, from the end
    while (!err) {
        struct vnode *here = get_covered_dir(vnode), *parent;
        if (is_top(here)) {
            break;
        }
        if ((err = get_parent(here, &parent)) != 0) {
            break;
        }
        if ((err = find_name(parent, here, entry)) == 0) {
            size_t name_len = strlen(entry->name);
            if (name_len + 1 > start) {
                err = -ENAMETOOLONG;
            } else {
                start -= name_len;
                memcpy(path + start, entry->name, name_len);
                path[--start] = '/';
            }
        }
        vnode_put(vnode);
        vnode = parent;
    }

    // The root alone is /
    vnode_put(vnode);
    if (!err && start == PATH_MAX - 1) {
        path[--start] = '/';
    }

    // Copy it out, if it fits
    size_t len = PATH_MAX - start; // with the NUL
    if (!err && size < len) {
        err = -ERANGE;
    }
    if (!err) {
        memcpy(buf, path + start, len);
        err = len;
    }
    kfree(path);
    kfree(entry);
    return err;
}

// Rounded down, so a time before 1970 has its nanoseconds counted upward too.
void vfs_get_time(int64_t *sec, uint32_t *ns) {
    int64_t now = time_get_real();
    *sec = now / NSEC - (now % NSEC < 0);
    *ns = now - *sec * NSEC;
}

void vfs_touch(struct vnode *vnode, int what, bool sync) {
    int64_t now;
    uint32_t ns;
    vfs_get_time(&now, &ns);
    if (what & VFS_ATIME) {
        vnode->atime = now;
        vnode->atime_ns = ns;
    }
    if (what & VFS_MTIME) {
        vnode->mtime = now;
        vnode->mtime_ns = ns;
    }
    if (what & VFS_CTIME) {
        vnode->ctime = now;
        vnode->ctime_ns = ns;
    }
    if (sync && vnode->fs->vops->setattr) {
        vnode->fs->vops->setattr(vnode);
    }
}

// Like Linux's relatime: only when stale, so reading rarely writes.
void vfs_touch_atime(struct vnode *vnode) {
    int64_t now = time_get_real() / NSEC;
    if (vnode->fs->vops->setattr &&
        (vnode->atime <= vnode->mtime || vnode->atime <= vnode->ctime ||
         now - vnode->atime >= 24 * 3600)) {
        vfs_touch(vnode, VFS_ATIME, true);
    }
}

#define UTIME_NOW  ((1L << 30) - 1)
#define UTIME_OMIT ((1L << 30) - 2)

int vfs_utimes(struct vnode *vnode, const struct timespec *times) {
    // Check the times
    for (int i = 0; times && i < 2; i++) {
        if (times[i].nsec != UTIME_NOW && times[i].nsec != UTIME_OMIT &&
            (times[i].nsec < 0 || times[i].nsec >= NSEC)) {
            return -EINVAL;
        }
    }
    bool only_now =
        !times || (times[0].nsec == UTIME_NOW && times[1].nsec == UTIME_NOW);
    if (times && times[0].nsec == UTIME_OMIT && times[1].nsec == UTIME_OMIT) {
        return 0;
    }

    // May we?
    struct cred *cred = &curproc()->cred;
    if (cred->euid != 0 && cred->euid != vnode->uid) {
        // Anyone who may write may set now; only the owner sets a time.
        if (!only_now) {
            return -EPERM;
        }
        int err = vfs_check_permission(vnode, W_OK, false);
        if (err) {
            return err;
        }
    }
    if (!vnode->fs->vops->setattr) {
        return -EROFS;
    }

    // Set them; ctime is now
    int64_t now;
    uint32_t now_ns;
    int64_t *seconds[2] = {&vnode->atime, &vnode->mtime};
    uint32_t *nanoseconds[2] = {&vnode->atime_ns, &vnode->mtime_ns};
    vfs_get_time(&now, &now_ns);
    for (int i = 0; i < 2; i++) {
        if (!times || times[i].nsec == UTIME_NOW) {
            *seconds[i] = now;
            *nanoseconds[i] = now_ns;
        } else if (times[i].nsec != UTIME_OMIT) {
            *seconds[i] = times[i].sec;
            *nanoseconds[i] = times[i].nsec;
        }
    }
    vnode->ctime = now;
    vnode->ctime_ns = now_ns;
    return vnode->fs->vops->setattr(vnode);
}

int vfs_chmod(struct vnode *vnode, uint32_t mode) {
    struct cred *cred = &curproc()->cred;
    if (cred->euid != 0 && cred->euid != vnode->uid) {
        return -EPERM;
    }
    if (!vnode->fs->vops->setattr) {
        return -EROFS;
    }
    mode &= MODE_BITS;
    vfs_touch(vnode, VFS_CTIME, false);
    if (cred->euid != 0 && !cred_is_in_group(cred, vnode->gid, false)) {
        mode &= ~(uint32_t)S_ISGID; // cannot grant a group we are not in
    }
    vnode->mode = (vnode->mode & S_IFMT) | mode;
    return vnode->fs->vops->setattr(vnode);
}

int vfs_chown(struct vnode *vnode, uint32_t uid, uint32_t gid) {
    // Keep it for -1
    struct cred *cred = &curproc()->cred;
    if (uid == (uint32_t)-1) {
        uid = vnode->uid;
    }
    if (gid == (uint32_t)-1) {
        gid = vnode->gid;
    }

    // May we?
    if (cred->euid != 0 &&
        (uid != vnode->uid || cred->euid != vnode->uid ||
         (gid != vnode->gid && !cred_is_in_group(cred, gid, false)))) {
        return -EPERM;
    }
    if (!vnode->fs->vops->setattr) {
        return -EROFS;
    }

    // Clear the set-ID bits; set them
    if ((uid != vnode->uid || gid != vnode->gid) && !S_ISDIR(vnode->mode)) {
        vnode->mode &= ~(uint32_t)(S_ISUID | S_ISGID);
    }
    vnode->uid = uid;
    vnode->gid = gid;
    vfs_touch(vnode, VFS_CTIME, false);
    return vnode->fs->vops->setattr(vnode);
}

long vfs_lseek(struct file *file, long offset, int whence) {
    if (!file->ops->size) {
        return -ESPIPE;
    }

    // What to count from
    long base;
    switch (whence) {
    case SEEK_SET:
        base = 0;
        break;
    case SEEK_CUR:
        base = file->offset;
        break;
    case SEEK_END:
        base = file->ops->size(file);
        break;
    default:
        return -EINVAL;
    }

    // Move there
    long new_offset;
    if (__builtin_add_overflow(base, offset, &new_offset)) {
        return -EOVERFLOW;
    }
    if (new_offset < 0) {
        return -EINVAL;
    }
    file->offset = new_offset;
    return new_offset;
}

void vfs_fill_stat(struct vnode *vnode, struct stat *stat) {
    memset(stat, 0, sizeof(*stat));
    stat->st_dev = vnode->fs->dev;
    stat->st_ino = vnode->ino;
    stat->st_rdev = vnode->rdev;
    stat->st_nlink = vnode->nlink;
    stat->st_mode = vnode->mode;
    stat->st_uid = vnode->uid;
    stat->st_gid = vnode->gid;
    stat->st_size = vnode->size;
    stat->st_blksize = 4096;
    stat->st_blocks = (vnode->size + 511) / 512;
    stat->st_atime = vnode->atime;
    stat->st_mtime = vnode->mtime;
    stat->st_ctime = vnode->ctime;

    stat->st_atime_nsec = vnode->atime_ns;
    stat->st_mtime_nsec = vnode->mtime_ns;
    stat->st_ctime_nsec = vnode->ctime_ns;
}

// --- system calls ------------------------------------------------------------

#define AT_SYMLINK_FOLLOW 0x400

// Copies the path in; a relative one starts from dirfd, or the cwd. On failure,
// path is null.
long upath_get(long dirfd, const char *upath, struct upath *path) {
    // Copy the path in
    path->base = nullptr;
    if (!(path->path = kmalloc(PATH_MAX))) {
        return -ENOMEM;
    }
    long len = copy_string_from_user(path->path, upath, PATH_MAX);
    if (len < 0) {
        kfree(path->path);
        path->path = nullptr; // nothing for the caller to put
        return len;
    }

    // Relative to dirfd: use its directory
    if (path->path[0] != '/' && dirfd != AT_FDCWD) {
        struct file *file = fd_get(dirfd);
        long err = !file                                         ? -EBADF
                   : !file->vnode || !S_ISDIR(file->vnode->mode) ? -ENOTDIR
                                                                 : 0;
        if (err) {
            kfree(path->path);
            path->path = nullptr;
            return err;
        }
        path->base = file->vnode;
    }
    return 0;
}

void upath_put(struct upath *path) { kfree(path->path); }

// AT_EMPTY_PATH with "" means dirfd itself.
static bool is_empty_path(const char *upath, long flags) {
    char first;
    return (flags & AT_EMPTY_PATH) && copy_from_user(&first, upath, 1) == 0 &&
           first == '\0';
}

// The vnode a *at call is about: through dirfd and upath, or dirfd itself.
long upath_lookup(long dirfd, const char *upath, long flags,
                  struct vnode **out) {
    // An empty path: use dirfd itself
    if (!upath || is_empty_path(upath, flags)) {
        struct file *file = fd_get(dirfd);
        if (dirfd == AT_FDCWD) {
            return vfs_lookup(nullptr, ".", 0, out);
        }
        if (!file || !file->vnode) {
            return file ? -EINVAL : -EBADF; // a pipe has no vnode to act on
        }
        *out = vnode_ref(file->vnode);
        return 0;
    }

    // Otherwise look it up
    struct upath path;
    long err = upath_get(dirfd, upath, &path);
    if (err) {
        return err;
    }
    err = vfs_lookup(path.base, path.path,
                     (flags & AT_SYMLINK_NOFOLLOW) ? 0 : VFS_FOLLOW, out);
    upath_put(&path);
    return err;
}

long sys_openat(long dirfd, const char *upath, long flags, long mode) {
    // Copy in the path
    struct upath path;
    long err = upath_get(dirfd, upath, &path);
    if (err) {
        return err;
    }

    // Open it
    struct file *file;
    err = vfs_open(path.base, path.path, flags, mode, &file);
    upath_put(&path);
    if (err) {
        return err;
    }

    // Install a descriptor
    file->flags &= O_STATUS;
    int fd = fd_install(file, 0, open_to_fd_flags(flags));
    if (fd < 0) {
        file_unref(file);
    }
    return fd;
}

static void fill_file_stat(struct file *file, struct stat *stat) {
    if (file->vnode) {
        vfs_fill_stat(file->vnode, stat);
    } else {
        memset(stat, 0, sizeof(*stat));
        stat->st_mode = file->ops->ioctl ? S_IFCHR | 0620 : S_IFIFO | 0600;
        if (file_is_socket(file)) {
            stat->st_mode = S_IFSOCK | 0777;
        }
    }
}

long sys_fstat(long fd, struct stat *user_stat) {
    struct file *file = fd_get(fd);
    if (!file) {
        return -EBADF;
    }
    struct stat stat;
    fill_file_stat(file, &stat);
    return copy_to_user(user_stat, &stat, sizeof(stat));
}

long sys_fstatat(long dirfd, const char *upath, struct stat *user_stat,
                 long flags) {
    // Check the flags; an empty path is fstat
    if (flags & ~(long)(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)) {
        return -EINVAL;
    }
    if (is_empty_path(upath, flags) && dirfd != AT_FDCWD) {
        return sys_fstat(dirfd, user_stat);
    }

    // Look it up; stat it
    struct vnode *vnode;
    long err = upath_lookup(dirfd, upath, flags, &vnode);
    if (err) {
        return err;
    }
    struct stat stat;
    vfs_fill_stat(vnode, &stat);
    vnode_put(vnode);
    return copy_to_user(user_stat, &stat, sizeof(stat));
}

struct dirent64 {
    uint64_t d_ino;
    int64_t d_off;
    uint16_t d_reclen;
    uint8_t d_type;
    char d_name[];
} __attribute__((packed));

#define DENTS_MAX 65536

long sys_getdents64(long fd, void *user_buf, long count) {
    // Check it is a directory, and the user's buffer
    struct file *file = fd_get_io(fd);
    if (!file) {
        return -EBADF;
    }
    if (!file->vnode || !S_ISDIR(file->vnode->mode)) {
        return -ENOTDIR;
    }
    if (count < 0 || uaccess_fault_in(user_buf, count, true) != 0) {
        return -EFAULT;
    }
    if (count > DENTS_MAX) {
        count = DENTS_MAX; // fewer this time; the rest come next call
    }

    // Built in the kernel, then copied out in one go.
    struct vfs_dirent *entry = kmalloc(sizeof(*entry));
    uint8_t *records = kmalloc(count ? count : 1);
    if (!entry || !records) {
        kfree(entry);
        kfree(records);
        return -ENOMEM;
    }
    long used = 0;

    while (1) {
        // Read the next entry
        uint64_t pos = file->offset;
        int err = file->vnode->fs->vops->readdir(file->vnode, &pos, entry);
        if (err <= 0) {
            if (err < 0 && used == 0) {
                used = err;
            }
            break;
        }

        // Work out its record's length; room for it?
        size_t name_size = 0;
        while (entry->name[name_size]) {
            name_size++;
        }
        size_t record_size =
            (sizeof(struct dirent64) + name_size + 1 + 7) & ~(size_t)7;
        if ((size_t)(count - used) < record_size) {
            if (used == 0) {
                used = -EINVAL; // too small for even one entry
            }
            break; // offset untouched, so the entry comes back next call
        }

        // Write the record
        struct dirent64 *record = (struct dirent64 *)(records + used);
        record->d_ino = entry->ino;
        record->d_off = pos;
        record->d_reclen = record_size;
        record->d_type = entry->type;
        memcpy(record->d_name, entry->name, name_size + 1);
        used += record_size;
        file->offset = pos;
    }

    // Copy them out
    kfree(entry);
    if (used > 0 && copy_to_user(user_buf, records, used) != 0) {
        used = -EFAULT;
    }
    kfree(records);
    if (used > 0) {
        vfs_touch_atime(file->vnode);
    }
    return used;
}

long sys_mkdirat(long dirfd, const char *upath, long mode) {
    struct upath path;
    long err = upath_get(dirfd, upath, &path);
    if (err) {
        return err;
    }
    err = vfs_mkdir(path.base, path.path, mode);
    upath_put(&path);
    return err;
}

long sys_mknodat(long dirfd, const char *upath, long mode, long dev) {
    struct upath path;
    long err = upath_get(dirfd, upath, &path);
    if (err) {
        return err;
    }
    err = vfs_mknod(path.base, path.path, mode, dev);
    upath_put(&path);
    return err;
}

long sys_unlinkat(long dirfd, const char *upath, long flags) {
    if (flags & ~(long)AT_REMOVEDIR) {
        return -EINVAL;
    }
    struct upath path;
    long err = upath_get(dirfd, upath, &path);
    if (err) {
        return err;
    }
    err = (flags & AT_REMOVEDIR) ? vfs_rmdir(path.base, path.path)
                                 : vfs_unlink(path.base, path.path);
    upath_put(&path);
    return err;
}

long sys_symlinkat(const char *user_target, long dirfd, const char *upath) {
    struct upath target, path;
    long err = upath_get(AT_FDCWD, user_target, &target);
    if (err) {
        return err;
    }
    if ((err = upath_get(dirfd, upath, &path)) == 0) {
        err = vfs_symlink(target.path, path.base, path.path);
        upath_put(&path);
    }
    upath_put(&target);
    return err;
}

long sys_readlinkat(long dirfd, const char *upath, char *user_buf, long size) {
    if (size <= 0) {
        return -EINVAL;
    }

    // Copy in the path
    struct upath path;
    long err = upath_get(dirfd, upath, &path);
    if (err) {
        return err;
    }

    // Read the link, cut to size
    char *buf = kmalloc(PATH_MAX);
    err = buf ? vfs_readlink(path.base, path.path, buf, PATH_MAX) : -ENOMEM;
    upath_put(&path);
    if (err > size) {
        err = size; // cut short, as POSIX allows
    }
    if (err > 0 && copy_to_user(user_buf, buf, err) != 0) {
        err = -EFAULT;
    }
    kfree(buf);
    return err;
}

long sys_linkat(long old_dirfd, const char *user_old, long new_dirfd,
                const char *user_new, long flags) {
    if (flags & ~(long)AT_SYMLINK_FOLLOW) {
        return -EINVAL;
    }
    struct upath from, to;
    long err = upath_get(old_dirfd, user_old, &from);
    if (err) {
        return err;
    }
    if ((err = upath_get(new_dirfd, user_new, &to)) == 0) {
        err = vfs_link(from.base, from.path, to.base, to.path,
                       (flags & AT_SYMLINK_FOLLOW) ? VFS_FOLLOW : 0);
        upath_put(&to);
    }
    upath_put(&from);
    return err;
}

long sys_renameat2(long old_dirfd, const char *user_old, long new_dirfd,
                   const char *user_new, long flags) {
    struct upath from, to;
    long err = upath_get(old_dirfd, user_old, &from);
    if (err) {
        return err;
    }
    if ((err = upath_get(new_dirfd, user_new, &to)) == 0) {
        err = vfs_rename(from.base, from.path, to.base, to.path, flags);
        upath_put(&to);
    }
    upath_put(&from);
    return err;
}

long sys_truncate(const char *upath, long size) {
    struct vnode *vnode;
    long err = upath_lookup(AT_FDCWD, upath, 0, &vnode);
    if (err) {
        return err;
    }
    if (S_ISDIR(vnode->mode)) {
        err = -EISDIR;
    } else if ((err = vfs_check_permission(vnode, W_OK, false)) == 0) {
        err = vfs_truncate(vnode, size);
    }
    vnode_put(vnode);
    return err;
}

long sys_ftruncate(long fd, long size) {
    struct file *file = fd_get_io(fd);
    if (!file) {
        return -EBADF;
    }
    if (!file->vnode || !S_ISREG(file->vnode->mode) ||
        (file->flags & O_ACCMODE) == O_RDONLY) {
        return (file->flags & O_ACCMODE) == O_RDONLY ? -EBADF : -EINVAL;
    }
    return vfs_truncate(file->vnode, size);
}

long sys_faccessat(long dirfd, const char *upath, long mode, long flags) {
    if ((mode & ~(long)(R_OK | W_OK | X_OK)) ||
        (flags & ~(long)(AT_EACCESS | AT_SYMLINK_NOFOLLOW))) {
        return -EINVAL;
    }
    struct upath path;
    long err = upath_get(dirfd, upath, &path);
    if (err) {
        return err;
    }
    int lookup_flags = ((flags & AT_SYMLINK_NOFOLLOW) ? 0 : VFS_FOLLOW) |
                       ((flags & AT_EACCESS) ? 0 : VFS_REAL);
    err = vfs_check_access(path.base, path.path, mode, lookup_flags);
    upath_put(&path);
    return err;
}

// chmod or chown: through dirfd and upath, or dirfd itself.
static long change_attr(long dirfd, const char *upath, long flags,
                        bool is_chmod, long mode_or_uid, long gid) {
    if (flags & ~(long)(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)) {
        return -EINVAL;
    }
    struct vnode *vnode;
    long err;
    if (!upath) { // fchmod and fchown, which O_PATH handles may not use
        struct file *file = fd_get_io(dirfd);
        if (!file) {
            return -EBADF;
        }
        if (!file->vnode) {
            return -EINVAL;
        }
        vnode = vnode_ref(file->vnode);
    } else if ((err = upath_lookup(dirfd, upath, flags, &vnode)) != 0) {
        return err;
    }
    if (is_chmod && S_ISLNK(vnode->mode)) {
        err = -EOPNOTSUPP; // as Linux: a symlink's mode means nothing
    } else {
        err = is_chmod ? vfs_chmod(vnode, mode_or_uid)
                       : vfs_chown(vnode, mode_or_uid, gid);
    }
    vnode_put(vnode);
    return err;
}

long sys_fchmodat(long dirfd, const char *upath, long mode, long flags) {
    return change_attr(dirfd, upath, flags, true, mode, 0);
}

long sys_fchownat(long dirfd, const char *upath, long uid, long gid,
                  long flags) {
    return change_attr(dirfd, upath, flags, false, uid, gid);
}

// A null path means dirfd itself, as futimens needs.
long sys_utimensat(long dirfd, const char *upath,
                   const struct timespec *user_times, long flags) {
    // Copy in the times
    struct timespec times[2];
    if (flags & ~(long)AT_SYMLINK_NOFOLLOW) {
        return -EINVAL;
    }
    if (user_times && copy_from_user(times, user_times, sizeof(times)) != 0) {
        return -EFAULT;
    }

    // Find the file: dirfd's, or the path's
    struct vnode *vnode;
    long err;
    if (!upath) {
        struct file *file = fd_get_io(dirfd);
        if (!file || !file->vnode) {
            return -EBADF;
        }
        vnode = vnode_ref(file->vnode);
    } else if ((err = upath_lookup(dirfd, upath, flags, &vnode)) != 0) {
        return err;
    }

    // Set them
    err = vfs_utimes(vnode, user_times ? times : nullptr);
    vnode_put(vnode);
    return err;
}

long sys_umask(long mask) {
    struct proc *proc = curproc();
    long old = proc->umask;
    proc->umask = (uint32_t)mask & 0777;
    return old;
}

long sys_chdir(const char *upath) {
    struct vnode *vnode;
    long err = upath_lookup(AT_FDCWD, upath, 0, &vnode);
    if (err) {
        return err;
    }
    err = vfs_chdir(vnode);
    vnode_put(vnode);
    return err;
}

long sys_fchdir(long fd) {
    struct file *file = fd_get(fd);
    if (!file) {
        return -EBADF;
    }
    return file->vnode ? vfs_chdir(file->vnode) : -ENOTDIR;
}

long sys_getcwd(char *user_buf, long size) {
    if (size <= 0) {
        return size ? -EINVAL : -ERANGE;
    }
    char *buf = kmalloc(PATH_MAX);
    if (!buf) {
        return -ENOMEM;
    }
    long len = vfs_getcwd(buf, size);
    if (len > 0 && copy_to_user(user_buf, buf, len) != 0) {
        len = -EFAULT;
    }
    kfree(buf);
    return len;
}

// Linux's struct statfs.
struct statfs {
    int64_t type, bsize, blocks, bfree, bavail, files, ffree;
    int32_t fsid[2];
    int64_t namelen, frsize, flags, spare[4];
};

#define ST_RDONLY 1

static long write_statfs(struct vnode *vnode, struct statfs *user_stat) {
    struct fs_usage usage = {.bsize = 4096};
    if (vnode->fs->ops->get_usage) {
        vnode->fs->ops->get_usage(vnode->fs, &usage);
    }
    struct statfs stat = {.type = usage.magic,
                          .bsize = usage.bsize,
                          .blocks = usage.blocks,
                          .bfree = usage.bfree,
                          .bavail = usage.bavail,
                          .files = usage.files,
                          .ffree = usage.ffree,
                          .fsid = {vnode->fs->dev, 0},
                          .namelen = NAME_MAX,
                          .frsize = usage.bsize,
                          .flags = vnode->fs->vops->write ? 0 : ST_RDONLY};
    return copy_to_user(user_stat, &stat, sizeof(stat));
}

long sys_statfs(const char *upath, struct statfs *user_stat) {
    struct vnode *vnode;
    long err = upath_lookup(AT_FDCWD, upath, 0, &vnode);
    if (err) {
        return err;
    }
    err = write_statfs(vnode, user_stat);
    vnode_put(vnode);
    return err;
}

long sys_fstatfs(long fd, struct statfs *user_stat) {
    struct file *file = fd_get(fd);
    if (!file) {
        return -EBADF;
    }
    if (!file->vnode) {
        return -ENOSYS; // pipes: no filesystem to speak of
    }
    return write_statfs(file->vnode, user_stat);
}

long sys_sync() {
    blk_sync();
    return 0;
}
