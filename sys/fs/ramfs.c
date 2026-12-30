#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <kmalloc.h>
#include <memcmp.h>
#include <memcpy.h>
#include <memset.h>
#include <printf.h>
#include <ramfs.h>
#include <vfs.h>

// cpio's "newc" header: a magic, and thirteen numbers of 8 hex digits, not
// ending in NUL.
struct newc_header {
    char magic[6]; // "070701"
    char ino[8], mode[8], uid[8], gid[8], nlink[8], mtime[8], file_size[8];
    char dev_major[8], dev_minor[8], rdev_major[8], rdev_minor[8];
    char name_size[8]; // with its NUL
    char checksum[8];
};

static_assert(sizeof(struct newc_header) == 110);

struct rnode {
    const char *path; // full archive path, without "./"
    const char *name; // last component
    size_t name_len;
    uint32_t mode;
    uint32_t uid, gid;
    uint32_t mtime;
    const uint8_t *data;
    size_t size;
    size_t parent, child, sibling; // indices; 0 = none (0 is root)
    // the archive's inode and links, for hard links
    uint32_t archive_ino, nlink;
    size_t canonical; // the entry every link of it stands for
};

struct ramfs {
    struct fs fs;
    struct rnode *nodes;
    size_t count;
};

static uint32_t parse_hex8(const char *digits) {
    uint32_t value = 0;
    for (int i = 0; i < 8; i++) {
        char digit = digits[i];
        value =
            value * 16 +
            (uint32_t)(digit <= '9' ? digit - '0' : (digit | 0x20) - 'a' + 10);
    }
    return value;
}

static bool is_same_string(const char *a, const char *b) {
    while (*a && *a == *b) {
        a++, b++;
    }
    return *a == *b;
}

static size_t round_up_to_4(size_t value) { return (value + 3) & ~(size_t)3; }

static const char *skip_dot_slash(const char *path) {
    while (path[0] == '.' && path[1] == '/') {
        path += 2;
    }
    return path;
}

// How many entries the archive has; nodes, if not null, gets one for each.
static size_t read_archive(const uint8_t *base, size_t size,
                           struct rnode *nodes) {
    size_t count = 0, offset = 0;

    while (offset + sizeof(struct newc_header) <= size) {
        // Check the magic
        const struct newc_header *header =
            (const struct newc_header *)(base + offset);
        if (memcmp(header->magic, "070701", sizeof(header->magic)) != 0) {
            printf("ramfs: bad cpio magic at %lu\n", offset);
            break;
        }

        // Find where the name and the data are
        uint32_t file_size = parse_hex8(header->file_size);
        uint32_t name_size = parse_hex8(header->name_size);
        size_t name_offset = offset + sizeof(*header);
        size_t data_offset = round_up_to_4(name_offset + name_size);
        if (name_size == 0 || data_offset > size ||
            file_size > size - data_offset) {
            break;
        }

        // Stop at the last one, or keep a node
        const char *name = (const char *)base + name_offset;
        if (is_same_string(name, "TRAILER!!!")) {
            break;
        }
        if (nodes) {
            nodes[count] =
                (struct rnode){.path = skip_dot_slash(name),
                               .mode = parse_hex8(header->mode),
                               .uid = parse_hex8(header->uid),
                               .gid = parse_hex8(header->gid),
                               .mtime = parse_hex8(header->mtime),
                               .data = base + data_offset,
                               .size = file_size,
                               .archive_ino = parse_hex8(header->ino),
                               .nlink = parse_hex8(header->nlink),
                               .canonical = count};
        }
        count++;
        offset = round_up_to_4(data_offset + file_size);
    }
    return count;
}

// Two names of one file: directories, which have an inode each, aside.
static bool is_hard_link(const struct rnode *a, const struct rnode *b) {
    return a->archive_ino == b->archive_ino && a->nlink == b->nlink &&
           !S_ISDIR(a->mode) && !S_ISDIR(b->mode);
}

// Hard links: newc gives the data to one of them, the last; all become that
// one.
static void join_links(struct rnode *nodes, size_t count) {
    for (size_t i = 0; i < count; i++) {
        // Take linked files only, once each
        struct rnode *node = &nodes[i];
        if (node->nlink < 2 || node->canonical != i) {
            continue;
        }

        // Find the one that has the data
        size_t with_data = i;
        for (size_t j = i + 1; j < count; j++) {
            if (is_hard_link(&nodes[j], node) && nodes[j].size) {
                with_data = j;
            }
        }

        // Point them all at it
        for (size_t j = i; j < count; j++) {
            if (is_hard_link(&nodes[j], node)) {
                nodes[j].canonical = with_data;
            }
        }
    }
}

// The name is what comes after the path's last slash.
static void set_node_name(struct rnode *node) {
    node->name = node->path;
    for (const char *pos = node->path; *pos; pos++) {
        if (*pos == '/') {
            node->name = pos + 1;
        }
    }
    node->name_len = 0;
    while (node->name[node->name_len]) {
        node->name_len++;
    }
}

// The node whose path is node's without "/name": 0, the root, if there is no
// slash.
static size_t find_parent(const struct rnode *nodes, size_t count,
                          const struct rnode *node) {
    if (node->name == node->path) {
        return 0;
    }
    size_t parent_len = node->name - node->path - 1; // without the slash
    for (size_t i = 1; i < count; i++) {
        size_t len = 0;
        while (len < parent_len && nodes[i].path[len] == node->path[len]) {
            len++;
        }
        if (len == parent_len && nodes[i].path[len] == '\0') {
            return i;
        }
    }
    return 0;
}

static void link_tree(struct rnode *nodes, size_t count) {
    for (size_t i = 1; i < count; i++) {
        struct rnode *node = &nodes[i];
        set_node_name(node);
        node->parent = find_parent(nodes, count, node);

        // Put it on the parent's list of children
        node->sibling = nodes[node->parent].child;
        nodes[node->parent].child = i;
    }
}

static struct rnode *get_node(struct vnode *vnode) { return vnode->priv; }

static int ramfs_lookup(struct vnode *dir, const char *name, size_t len,
                        uint64_t *ino) {
    struct ramfs *ramfs = (struct ramfs *)dir->fs;
    if (len == 2 && name[0] == '.' && name[1] == '.') {
        *ino = get_node(dir)->parent + 1;
        return 0;
    }
    for (size_t i = get_node(dir)->child; i; i = ramfs->nodes[i].sibling) {
        struct rnode *node = &ramfs->nodes[i];
        if (node->name_len == len && memcmp(node->name, name, len) == 0) {
            *ino = node->canonical + 1; // a hard link is its file
            return 0;
        }
    }
    return -ENOENT;
}

static long ramfs_read(struct vnode *vnode, void *buf, size_t n,
                       uint64_t offset) {
    struct rnode *node = get_node(vnode);
    if (offset >= node->size) {
        return 0;
    }
    if (n > node->size - offset) {
        n = node->size - offset;
    }
    memcpy(buf, node->data + offset, n);
    return n;
}

// A symlink's data is its target.
static long ramfs_readlink(struct vnode *vnode, char *buf, size_t n) {
    return ramfs_read(vnode, buf, n, 0);
}

static int ramfs_readdir(struct vnode *dir, uint64_t *pos,
                         struct vfs_dirent *out) {
    struct ramfs *ramfs = (struct ramfs *)dir->fs;
    struct rnode *self = get_node(dir);

    if (*pos < 2) {
        size_t index = *pos == 0 ? self - ramfs->nodes : self->parent;
        out->ino = index + 1;
        out->type = DT_DIR;
        out->name[0] = '.';
        out->name[1] = *pos == 0 ? '\0' : '.';
        out->name[2] = '\0';
        (*pos)++;
        return 1;
    }

    size_t child = self->child;
    for (uint64_t position = 2; child && position < *pos; position++) {
        child = ramfs->nodes[child].sibling;
    }
    if (!child) {
        return 0;
    }
    struct rnode *node = &ramfs->nodes[child];
    out->ino = node->canonical + 1;
    out->type = DT_OF(node->mode);
    memcpy(out->name, node->name, node->name_len);
    out->name[node->name_len] = '\0';
    (*pos)++;
    return 1;
}

static int ramfs_vget(struct fs *fs, uint64_t ino, struct vnode *vnode) {
    struct ramfs *ramfs = (struct ramfs *)fs;
    if (ino == 0 || ino > ramfs->count) {
        return -ENOENT;
    }
    struct rnode *node = &ramfs->nodes[ino - 1];
    vnode->mode = node->mode;
    vnode->uid = node->uid;
    vnode->gid = node->gid;
    vnode->nlink = S_ISDIR(node->mode) ? 2 : node->nlink ? node->nlink : 1;
    vnode->size = node->size;
    vnode->mtime = node->mtime;
    vnode->atime = node->mtime;
    vnode->ctime = node->mtime;
    vnode->priv = node;
    return 0;
}

static const struct vnode_ops ramfs_vops = {
    .lookup = ramfs_lookup,
    .read = ramfs_read,
    .readdir = ramfs_readdir,
    .readlink = ramfs_readlink,
};

static const struct fs_ops ramfs_ops = {.vget = ramfs_vget};

struct fs *ramfs_create(const void *archive, size_t size) {
    // Count the entries; make room for that many
    size_t count = read_archive(archive, size, nullptr);
    if (count == 0) {
        return nullptr;
    }

    struct ramfs *ramfs = kmalloc(sizeof(*ramfs));
    struct rnode *nodes = kmalloc(count * sizeof(*nodes));
    if (!ramfs || !nodes) {
        kfree(ramfs);
        kfree(nodes);
        return nullptr;
    }

    // Read them; the first must be the root
    read_archive(archive, size, nodes);
    if (!is_same_string(nodes[0].path, ".") || !S_ISDIR(nodes[0].mode)) {
        printf("ramfs: archive does not start with \".\"\n");
        kfree(nodes);
        kfree(ramfs);
        return nullptr;
    }

    // Join hard links, and make a tree
    nodes[0].child = 0;
    join_links(nodes, count);
    link_tree(nodes, count);

    // Fill in the filesystem
    *ramfs = (struct ramfs){.fs = {.ops = &ramfs_ops,
                                   .vops = &ramfs_vops,
                                   .name = "ramfs",
                                   .root_ino = 1},
                            .nodes = nodes,
                            .count = count};
    printf("ramfs: %lu entries\n", count);
    return &ramfs->fs;
}
