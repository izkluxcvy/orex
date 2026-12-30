#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <kmalloc.h>
#include <kstring.h>
#include <ktime.h>
#include <memcmp.h>
#include <memcpy.h>
#include <memset.h>
#include <mutex.h>
#include <tmpfs.h>
#include <vfs.h>
#include <vobj.h>

#include "../mm/pmm.h"

// Files in memory: data in a vobj, so mapping one MAP_SHARED maps the file
// itself. A node lives while linked or while a vnode stands for it.

struct tmpfs_entry;

struct tmpfs_node {
    uint64_t ino;
    uint32_t mode, uid, gid, nlink;
    uint64_t size, rdev;
    int64_t atime, mtime, ctime;
    uint32_t atime_ns, mtime_ns, ctime_ns;
    struct vobj *data;           // regular files, made at the first write
    char *target;                // symlinks
    struct tmpfs_entry *entries; // directories
    struct tmpfs_node *parent;   // directories, for ".."
    bool has_vnode;              // a vnode stands for it
    struct tmpfs_node *next;     // every node, for vget
};

struct tmpfs_entry {
    char *name;
    size_t len;
    struct tmpfs_node *node;
    struct tmpfs_entry *next;
};

struct tmpfs {
    struct fs fs;
    struct mutex lock; // the whole tree
    struct tmpfs_node *nodes;
    uint64_t next_ino;
};

static struct tmpfs *get_tmpfs(struct vnode *vnode) {
    return (struct tmpfs *)vnode->fs;
}
static struct tmpfs_node *get_node(struct vnode *vnode) { return vnode->priv; }

static struct tmpfs_node *make_node(struct tmpfs *tmpfs, uint32_t mode,
                                    uint32_t uid, uint32_t gid) {
    struct tmpfs_node *node = kmalloc(sizeof(*node));
    if (!node) {
        return nullptr;
    }
    int64_t now;
    uint32_t now_ns;
    vfs_get_time(&now, &now_ns);
    *node = (struct tmpfs_node){.ino = tmpfs->next_ino++,
                                .mode = mode,
                                .uid = uid,
                                .gid = gid,
                                .nlink = S_ISDIR(mode) ? 2 : 1,
                                .atime = now,
                                .mtime = now,
                                .ctime = now,
                                .atime_ns = now_ns,
                                .mtime_ns = now_ns,
                                .ctime_ns = now_ns,
                                .next = tmpfs->nodes};
    tmpfs->nodes = node;
    return node;
}

// Gone once neither linked nor looked at.
static void free_node_if_unused(struct tmpfs *tmpfs, struct tmpfs_node *node) {
    if (node->nlink || node->has_vnode) {
        return;
    }
    for (struct tmpfs_node **link = &tmpfs->nodes; *link;
         link = &(*link)->next) {
        if (*link == node) {
            *link = node->next;
            break;
        }
    }
    if (node->data) {
        vobj_put(node->data);
    }
    kfree(node->target);
    kfree(node);
}

static bool is_named(const struct tmpfs_entry *entry, const char *name,
                     size_t len) {
    return entry->len == len && memcmp(entry->name, name, len) == 0;
}

static struct tmpfs_entry *find_entry(struct tmpfs_node *dir, const char *name,
                                      size_t len) {
    for (struct tmpfs_entry *entry = dir->entries; entry; entry = entry->next) {
        if (is_named(entry, name, len)) {
            return entry;
        }
    }
    return nullptr;
}

static int add_entry(struct tmpfs_node *dir, const char *name, size_t len,
                     struct tmpfs_node *node) {
    struct tmpfs_entry *entry = kmalloc(sizeof(*entry));
    char *name_copy = kmalloc(len + 1);
    if (!entry || !name_copy) {
        kfree(entry);
        kfree(name_copy);
        return -ENOMEM;
    }
    memcpy(name_copy, name, len);
    name_copy[len] = '\0';
    *entry = (struct tmpfs_entry){name_copy, len, node, dir->entries};
    dir->entries = entry;
    return 0;
}

// The entry alone: the node it named stays. False if there is none of that
// name.
static bool remove_entry(struct tmpfs_node *dir, const char *name, size_t len) {
    for (struct tmpfs_entry **link = &dir->entries; *link;
         link = &(*link)->next) {
        struct tmpfs_entry *entry = *link;
        if (is_named(entry, name, len)) {
            *link = entry->next;
            kfree(entry->name);
            kfree(entry);
            return true;
        }
    }
    return false;
}

// The vnode's fields are the live ones while it exists; they go back into
// the node when it is let go, and wherever the node is read directly.
static void save_to_node(struct vnode *vnode) {
    struct tmpfs_node *node = get_node(vnode);
    node->mode = vnode->mode;
    node->uid = vnode->uid;
    node->gid = vnode->gid;
    node->nlink = vnode->nlink;
    node->size = vnode->size;
    node->atime = vnode->atime;
    node->mtime = vnode->mtime;
    node->ctime = vnode->ctime;
    node->atime_ns = vnode->atime_ns;
    node->mtime_ns = vnode->mtime_ns;
    node->ctime_ns = vnode->ctime_ns;
}

// The object with the file's data, made if there is none yet. Under
// tmpfs->lock: two that come at once still make one.
static struct vobj *get_data(struct tmpfs_node *node) {
    if (!node->data) {
        node->data = vobj_create(nullptr);
    }
    return node->data;
}

// --- vnode operations --------------------------------------------------------

static int tmpfs_lookup(struct vnode *dir, const char *name, size_t len,
                        uint64_t *ino) {
    struct tmpfs *tmpfs = get_tmpfs(dir);
    mutex_lock(&tmpfs->lock);
    struct tmpfs_node *found = nullptr;
    bool is_dotdot = len == 2 && name[0] == '.' && name[1] == '.';
    if (is_dotdot) {
        found = get_node(dir)->parent;
    } else {
        struct tmpfs_entry *entry = find_entry(get_node(dir), name, len);
        found = entry ? entry->node : nullptr;
    }
    if (found) {
        *ino = found->ino;
    }
    mutex_unlock(&tmpfs->lock);
    return found ? 0 : -ENOENT;
}

static long tmpfs_read(struct vnode *vnode, void *buf, size_t len,
                       uint64_t offset) {
    struct tmpfs_node *node = get_node(vnode);
    if (offset >= vnode->size) {
        return 0;
    }
    if (len > vnode->size - offset) {
        len = vnode->size - offset;
    }
    if (node->data) {
        vobj_read(node->data, offset, buf, len);
    } else {
        memset(buf, 0, len);
    }
    return len;
}

static long tmpfs_write(struct vnode *vnode, const void *buf, size_t len,
                        uint64_t offset) {
    struct tmpfs_node *node = get_node(vnode);
    struct tmpfs *tmpfs = get_tmpfs(vnode);

    // Check it is not too big
    if (offset > TMPFS_MAX_FILE_SIZE || len > TMPFS_MAX_FILE_SIZE - offset) {
        return -EFBIG;
    }

    // Make its object on the first write
    mutex_lock(&tmpfs->lock);
    struct vobj *data = get_data(node);
    mutex_unlock(&tmpfs->lock);
    if (!data) {
        return -ENOSPC;
    }

    // Write into it; the size only grows
    int err = vobj_write(data, offset, buf, len);
    if (err) {
        return err;
    }
    mutex_lock(&tmpfs->lock);
    if (offset + len > vnode->size) {
        vnode->size = offset + len;
    }
    mutex_unlock(&tmpfs->lock);
    return len;
}

static int tmpfs_truncate(struct vnode *vnode, uint64_t size) {
    struct tmpfs_node *node = get_node(vnode);
    struct tmpfs *tmpfs = get_tmpfs(vnode);
    if (size > TMPFS_MAX_FILE_SIZE) {
        return -EFBIG;
    }
    mutex_lock(&tmpfs->lock);
    vnode->size = size; // first, so a fault past it finds no page to make
    if (node->data) {
        vobj_truncate(node->data, size);
    }
    mutex_unlock(&tmpfs->lock);
    return 0;
}

static long tmpfs_readlink(struct vnode *vnode, char *buf, size_t len) {
    struct tmpfs_node *node = get_node(vnode);
    size_t target_len = strlen(node->target);
    if (len > target_len) {
        len = target_len;
    }
    memcpy(buf, node->target, len);
    return len;
}

static int tmpfs_readdir(struct vnode *dir, uint64_t *pos,
                         struct vfs_dirent *out) {
    struct tmpfs *tmpfs = get_tmpfs(dir);
    struct tmpfs_node *node = get_node(dir);

    // Give . and .. first
    if (*pos < 2) {
        bool is_dot = *pos == 0;
        out->ino = is_dot ? node->ino : node->parent->ino;
        out->type = DT_DIR;
        memcpy(out->name, is_dot ? "." : "..", is_dot ? 2 : 3);
        (*pos)++;
        return 1;
    }

    // Then find the entry at pos
    mutex_lock(&tmpfs->lock);
    struct tmpfs_entry *entry = node->entries;
    for (uint64_t i = 2; entry && i < *pos; i++) {
        entry = entry->next;
    }
    if (entry) {
        out->ino = entry->node->ino;
        out->type = DT_OF(entry->node->mode);
        memcpy(out->name, entry->name, entry->len + 1);
        (*pos)++;
    }
    mutex_unlock(&tmpfs->lock);
    return entry ? 1 : 0;
}

// A new node with a name in dir. Under tmpfs->lock.
static int make_named_node(struct vnode *dir, const char *name, size_t len,
                           uint32_t mode, uint32_t uid, uint32_t gid,
                           struct tmpfs_node **out) {
    struct tmpfs *tmpfs = get_tmpfs(dir);
    struct tmpfs_node *dir_node = get_node(dir);
    if (find_entry(dir_node, name, len)) {
        return -EEXIST;
    }
    struct tmpfs_node *node = make_node(tmpfs, mode, uid, gid);
    if (!node) {
        return -ENOSPC;
    }
    if (add_entry(dir_node, name, len, node) != 0) {
        node->nlink = 0;
        free_node_if_unused(tmpfs, node);
        return -ENOSPC;
    }
    node->parent = dir_node;
    *out = node;
    return 0;
}

static int tmpfs_create_file(struct vnode *dir, const char *name, size_t len,
                             uint32_t mode, uint64_t rdev, uint32_t uid,
                             uint32_t gid, uint64_t *ino) {
    struct tmpfs *tmpfs = get_tmpfs(dir);
    struct tmpfs_node *node;
    mutex_lock(&tmpfs->lock);
    int err = make_named_node(dir, name, len, mode, uid, gid, &node);
    if (!err) {
        node->rdev = rdev;
        *ino = node->ino;
    }
    mutex_unlock(&tmpfs->lock);
    return err;
}

static int tmpfs_mkdir(struct vnode *dir, const char *name, size_t len,
                       uint32_t mode, uint32_t uid, uint32_t gid) {
    struct tmpfs *tmpfs = get_tmpfs(dir);
    struct tmpfs_node *node;
    mutex_lock(&tmpfs->lock);
    int err = make_named_node(dir, name, len, mode, uid, gid, &node);
    if (!err) {
        dir->nlink++; // the new ".."
    }
    mutex_unlock(&tmpfs->lock);
    return err;
}

static int tmpfs_symlink(struct vnode *dir, const char *name, size_t len,
                         const char *target, size_t target_len, uint32_t uid,
                         uint32_t gid) {
    // Copy the target
    struct tmpfs *tmpfs = get_tmpfs(dir);
    char *target_copy = kmalloc(target_len + 1);
    if (!target_copy) {
        return -ENOSPC;
    }
    memcpy(target_copy, target, target_len);
    target_copy[target_len] = '\0';

    // Make the node; it takes the copy
    struct tmpfs_node *node;
    mutex_lock(&tmpfs->lock);
    int err = make_named_node(dir, name, len, S_IFLNK | 0777, uid, gid, &node);
    if (!err) {
        node->target = target_copy;
        node->size = target_len;
    } else {
        kfree(target_copy);
    }
    mutex_unlock(&tmpfs->lock);
    return err;
}

static int tmpfs_link(struct vnode *dir, const char *name, size_t len,
                      struct vnode *vnode) {
    struct tmpfs *tmpfs = get_tmpfs(dir);
    mutex_lock(&tmpfs->lock);
    struct tmpfs_node *dir_node = get_node(dir);
    int err = -EEXIST;
    if (!find_entry(dir_node, name, len)) {
        err = add_entry(dir_node, name, len, get_node(vnode));
    }
    if (!err) {
        vnode->nlink++;
    }
    mutex_unlock(&tmpfs->lock);
    return err;
}

static int tmpfs_unlink(struct vnode *dir, const char *name, size_t len,
                        struct vnode *victim) {
    struct tmpfs *tmpfs = get_tmpfs(dir);
    mutex_lock(&tmpfs->lock);
    int err = remove_entry(get_node(dir), name, len) ? 0 : -ENOENT;
    if (!err) {
        victim->nlink--; // freed with the vnode, which holds it now
    }
    mutex_unlock(&tmpfs->lock);
    return err;
}

static int tmpfs_rmdir(struct vnode *dir, const char *name, size_t len,
                       struct vnode *victim) {
    struct tmpfs *tmpfs = get_tmpfs(dir);
    mutex_lock(&tmpfs->lock);
    int err = get_node(victim)->entries ? -ENOTEMPTY : 0;
    if (!err && remove_entry(get_node(dir), name, len)) {
        victim->nlink = 0;
        dir->nlink--;
    }
    mutex_unlock(&tmpfs->lock);
    return err;
}

// One more name for a node, or the name of a victim, whose entry it takes:
// nothing to allocate then, so nothing to fail.
static int give_name(struct vnode *dir, const char *name, size_t len,
                     struct vnode *moved, struct vnode *victim) {
    if (!victim) {
        return add_entry(get_node(dir), name, len, get_node(moved));
    }
    struct tmpfs_entry *entry = find_entry(get_node(dir), name, len);
    if (!entry) {
        // never: the VFS has looked, and still holds its tree_lock
        return -ENOENT;
    }
    entry->node = get_node(moved);
    if (S_ISDIR(victim->mode)) {
        victim->nlink = 0;
        dir->nlink--; // its ".." is gone
    } else {
        victim->nlink--;
    }
    return 0;
}

static int tmpfs_rename(struct vnode *old_dir, const char *old_name,
                        size_t old_len, struct vnode *new_dir,
                        const char *new_name, size_t new_len,
                        struct vnode *moved, struct vnode *victim) {
    // Give it the new name, unless that would replace a full directory
    struct tmpfs *tmpfs = get_tmpfs(old_dir);
    mutex_lock(&tmpfs->lock);
    bool is_victim_full = victim && get_node(victim)->entries;
    int err = is_victim_full
                  ? -ENOTEMPTY
                  : give_name(new_dir, new_name, new_len, moved, victim);

    // Take the old name away; a directory has a new parent
    if (!err) {
        remove_entry(get_node(old_dir), old_name, old_len);
        if (S_ISDIR(moved->mode) && old_dir != new_dir) {
            get_node(moved)->parent = get_node(new_dir);
            old_dir->nlink--;
            new_dir->nlink++;
        }
    }
    mutex_unlock(&tmpfs->lock);
    return err;
}

static int tmpfs_setattr(struct vnode *vnode) {
    save_to_node(vnode);
    return 0;
}

static struct vobj *tmpfs_get_vobj(struct vnode *vnode) {
    struct tmpfs_node *node = get_node(vnode);
    struct tmpfs *tmpfs = get_tmpfs(vnode);
    mutex_lock(&tmpfs->lock);
    struct vobj *data = get_data(node);
    if (data) {
        vobj_ref(data);
    }
    mutex_unlock(&tmpfs->lock);
    return data;
}

static int tmpfs_vget(struct fs *fs, uint64_t ino, struct vnode *vnode) {
    struct tmpfs *tmpfs = (struct tmpfs *)fs;

    // Find the node
    mutex_lock(&tmpfs->lock);
    struct tmpfs_node *node = tmpfs->nodes;
    while (node && node->ino != ino) {
        node = node->next;
    }

    // Fill in the vnode
    if (node) {
        node->has_vnode = true;
        vnode->mode = node->mode;
        vnode->uid = node->uid;
        vnode->gid = node->gid;
        vnode->nlink = node->nlink;
        vnode->size = node->size;
        vnode->rdev = node->rdev;
        vnode->atime = node->atime;
        vnode->mtime = node->mtime;
        vnode->ctime = node->ctime;
        vnode->priv = node;
        vnode->atime_ns = node->atime_ns;
        vnode->mtime_ns = node->mtime_ns;
        vnode->ctime_ns = node->ctime_ns;
    }
    mutex_unlock(&tmpfs->lock);
    return node ? 0 : -ENOENT;
}

static void tmpfs_vput(struct vnode *vnode) {
    struct tmpfs *tmpfs = get_tmpfs(vnode);
    mutex_lock(&tmpfs->lock);
    struct tmpfs_node *node = get_node(vnode);
    save_to_node(vnode);
    node->has_vnode = false;
    free_node_if_unused(tmpfs, node);
    mutex_unlock(&tmpfs->lock);
}

static const struct vnode_ops tmpfs_vops = {
    .lookup = tmpfs_lookup,
    .read = tmpfs_read,
    .readdir = tmpfs_readdir,
    .readlink = tmpfs_readlink,
    .write = tmpfs_write,
    .truncate = tmpfs_truncate,
    .create = tmpfs_create_file,
    .mkdir = tmpfs_mkdir,
    .symlink = tmpfs_symlink,
    .link = tmpfs_link,
    .unlink = tmpfs_unlink,
    .rmdir = tmpfs_rmdir,
    .rename = tmpfs_rename,
    .setattr = tmpfs_setattr,
    .get_vobj = tmpfs_get_vobj,
};

#define TMPFS_MAGIC 0x01021994 // Linux's

// No limit of its own: memory is what there is.
static void tmpfs_get_usage(struct fs *fs, struct fs_usage *usage) {
    struct tmpfs *tmpfs = (struct tmpfs *)fs;
    uint64_t file_count = 0, used_blocks = 0;
    for (struct tmpfs_node *node = tmpfs->nodes; node; node = node->next) {
        file_count++;
        used_blocks += (node->size + PAGE_SIZE - 1) / PAGE_SIZE;
    }
    uint64_t free_blocks = pmm_count_free_pages();
    *usage = (struct fs_usage){.magic = TMPFS_MAGIC,
                               .bsize = PAGE_SIZE,
                               .blocks = used_blocks + free_blocks,
                               .bfree = free_blocks,
                               .bavail = free_blocks,
                               .files = file_count + free_blocks,
                               .ffree = free_blocks};
}

// Unmounted: every node goes, named or not, and what is in it.
static void tmpfs_destroy(struct fs *fs) {
    struct tmpfs *tmpfs = (struct tmpfs *)fs;
    while (tmpfs->nodes) {
        // Its entries, if it is a directory; then itself, off the list too
        struct tmpfs_node *node = tmpfs->nodes;
        while (node->entries) {
            struct tmpfs_entry *entry = node->entries;
            node->entries = entry->next;
            kfree(entry->name);
            kfree(entry);
        }
        node->nlink = 0;
        free_node_if_unused(tmpfs, node);
    }
    kfree(tmpfs);
}

static const struct fs_ops tmpfs_ops = {.vget = tmpfs_vget,
                                        .vput = tmpfs_vput,
                                        .get_usage = tmpfs_get_usage,
                                        .destroy = tmpfs_destroy};

struct fs *tmpfs_create(uint32_t mode) {
    struct tmpfs *tmpfs = kmalloc(sizeof(*tmpfs));
    if (!tmpfs) {
        return nullptr;
    }
    *tmpfs = (struct tmpfs){
        .fs = {.ops = &tmpfs_ops,
               .vops = &tmpfs_vops,
               .name = "tmpfs",
               .root_ino = 1},
        .next_ino = 1,
    };
    mutex_init(&tmpfs->lock);
    struct tmpfs_node *root = make_node(tmpfs, S_IFDIR | (mode & 07777), 0, 0);
    if (!root) {
        kfree(tmpfs);
        return nullptr;
    }
    root->parent = root;
    return &tmpfs->fs;
}
