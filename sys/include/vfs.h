#pragma once

#include <stddef.h>
#include <stdint.h>

#include <mutex.h>

#define O_RDONLY    0
#define O_WRONLY    1
#define O_RDWR      2
#define O_ACCMODE   3
#define O_CREAT     0100
#define O_EXCL      0200
#define O_TRUNC     01000
#define O_APPEND    02000
#define O_NOCTTY    0400
#define O_NONBLOCK  04000
#define O_DSYNC     010000
#define O_LARGEFILE 0100000
#define O_DIRECTORY 0200000
#define O_NOFOLLOW  0400000
#define O_CLOEXEC   02000000
#define O_SYNC      04010000
#define O_PATH      010000000 // POSIX's O_SEARCH and O_EXEC
#define O_CLOFORK   040000000

// What stays in file->flags after open; F_SETFL changes the settable part.
#define O_STATUS   (O_ACCMODE | O_APPEND | O_NONBLOCK | O_SYNC | O_PATH)
#define O_SETTABLE (O_APPEND | O_NONBLOCK)

#define AT_FDCWD            (-100)
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_REMOVEDIR        0x200
#define AT_EACCESS          0x200
#define AT_EMPTY_PATH       0x1000

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

#define R_OK 4
#define W_OK 2
#define X_OK 1

#define PATH_MAX    4096
#define NAME_MAX    255
#define SYMLOOP_MAX 40

#define S_ISUID     04000
#define S_ISGID     02000
#define S_ISVTX     01000
#define MODE_BITS   07777 // the permissions, with the set-ID and sticky bits
#define S_IFMT      0170000
#define S_IFIFO     0010000
#define S_IFCHR     0020000
#define S_IFDIR     0040000
#define S_IFBLK     0060000
#define S_IFREG     0100000
#define S_IFLNK     0120000
#define S_IFSOCK    0140000
#define S_ISDIR(m)  (((m) & S_IFMT) == S_IFDIR)
#define S_ISREG(m)  (((m) & S_IFMT) == S_IFREG)
#define S_ISCHR(m)  (((m) & S_IFMT) == S_IFCHR)
#define S_ISBLK(m)  (((m) & S_IFMT) == S_IFBLK)
#define S_ISLNK(m)  (((m) & S_IFMT) == S_IFLNK)
#define S_ISFIFO(m) (((m) & S_IFMT) == S_IFIFO)
#define S_ISSOCK(m) (((m) & S_IFMT) == S_IFSOCK)

// d_type values, as in <dirent.h>.
#define DT_UNKNOWN 0
#define DT_FIFO    1
#define DT_CHR     2
#define DT_DIR     4
#define DT_BLK     6
#define DT_REG     8
#define DT_LNK     10
#define DT_SOCK    12

#define DT_OF(mode) ((uint8_t)(((mode) & S_IFMT) >> 12))

#define RENAME_NOREPLACE 1
struct file;
struct fs;
struct vnode;

struct vfs_dirent {
    uint64_t ino;
    uint8_t type; // DT_*
    char name[NAME_MAX + 1];
};

struct vnode_ops {
    int (*lookup)(struct vnode *dir, const char *name, size_t len,
                  uint64_t *ino); // ".." too, never "."
    long (*read)(struct vnode *vnode, void *buf, size_t size, uint64_t offset);
    // Fills the entry at *pos and advances it; 0 at the end.
    int (*readdir)(struct vnode *dir, uint64_t *pos, struct vfs_dirent *out);
    long (*readlink)(struct vnode *vnode, char *buf, size_t size);

    // Null for a read-only filesystem.
    long (*write)(struct vnode *vnode, const void *buf, size_t size,
                  uint64_t offset);
    int (*truncate)(struct vnode *vnode, uint64_t size);
    // Stores vnode->mode, vnode->uid and vnode->gid, already updated by the
    // caller.
    int (*setattr)(struct vnode *vnode);
    // Anything but directories and symlinks; mode carries the type.
    int (*create)(struct vnode *dir, const char *name, size_t len,
                  uint32_t mode, uint64_t rdev, uint32_t uid, uint32_t gid,
                  uint64_t *ino);
    int (*mkdir)(struct vnode *dir, const char *name, size_t len, uint32_t mode,
                 uint32_t uid, uint32_t gid);
    int (*symlink)(struct vnode *dir, const char *name, size_t len,
                   const char *target, size_t target_len, uint32_t uid,
                   uint32_t gid);
    int (*link)(struct vnode *dir, const char *name, size_t len,
                struct vnode *vnode);
    int (*unlink)(struct vnode *dir, const char *name, size_t len,
                  struct vnode *victim);
    int (*rmdir)(struct vnode *dir, const char *name, size_t len,
                 struct vnode *victim);
    // victim, if any, is what new_name names now; the VFS has checked it.
    int (*rename)(struct vnode *old_dir, const char *old_name, size_t old_len,
                  struct vnode *new_dir, const char *new_name, size_t new_len,
                  struct vnode *moved, struct vnode *victim);
    // The file's own memory, where it has one (tmpfs); referenced.
    struct vobj *(*get_vobj)(struct vnode *vnode);
};

// statfs's view: in blocks of bsize, and inodes.
struct fs_usage {
    uint64_t magic, bsize, blocks, bfree, bavail, files, ffree;
};

struct fs_ops {
    int (*vget)(struct fs *fs, uint64_t ino, struct vnode *vnode); // fill in
    void (*get_usage)(struct fs *fs, struct fs_usage *usage); // may be null
    void (*vput)(struct vnode *vnode);                        // may be null
    int (*open)(struct vnode *vnode, int flags, struct file **out);
    void (*shutdown)(struct fs *fs); // may be null: marks it cleanly unmounted
    int (*remount)(struct fs *fs, bool ro); // may be null: it stays as it is
    // may be null: unmounted, nothing left of it
    void (*destroy)(struct fs *fs);
};

struct fs {
    const struct fs_ops *ops;
    const struct vnode_ops *vops;
    const char *name;
    uint64_t root_ino;
    uint32_t dev; // st_dev
    void *priv;
    struct blkdev *blk; // what it is on, if a disk
    int releasing;      // vnodes out of the cache, but not done with yet
};

struct mount;
struct pipe;
struct vobj;

struct vnode {
    struct fs *fs;
    uint64_t ino;
    uint32_t mode;
    uint32_t uid, gid;
    uint32_t nlink;
    uint64_t rdev; // devices: (major << 8) | minor
    uint64_t size;
    int64_t atime, mtime, ctime; // seconds, before 1970 below zero
    uint32_t atime_ns, mtime_ns, ctime_ns;
    void *priv;
    int refs;
    struct mount *covered_by; // set if something is mounted on this dir
    struct mount *root_of;    // set if this is a mount's root
    struct pipe *fifo;        // FIFOs, while open
    struct lock *locks;       // fcntl record locks, under sched_lock
    // the page cache: once read or written, or mapped MAP_SHARED
    struct vobj *vobj;
    // held by an O_APPEND write: the end is found and written at once
    struct mutex append;
    struct vnode *next; // vnode cache
};

struct file_ops {
    long (*read)(struct file *file, void *buf, size_t size);
    long (*write)(struct file *file, const void *buf, size_t size);
    long (*size)(struct file *file); // null if not seekable
    // user arg
    long (*ioctl)(struct file *file, unsigned long request, void *arg);
    int (*poll)(struct file *file); // POLL* ready now; sched_lock held
    void (*close)(struct file *file);
};

struct file {
    const struct file_ops *ops;
    int refs;
    int flags;
    long offset;
    void *data;
    struct vnode *vnode; // null for pipes
    int owner;           // F_SETOWN's: a pid, or a process group negated
};

int vnode_get(struct fs *fs, uint64_t ino, struct vnode **out);
struct vnode *vnode_ref(struct vnode *vnode);
void vnode_put(struct vnode *vnode);
// Up to size bytes, fewer only at the end of the file.
long vnode_read(struct vnode *vnode, void *buf, size_t size, uint64_t offset);
// A write at offset, within RLIMIT_FSIZE, marking the times.
long vnode_write(struct vnode *vnode, const void *buf, size_t size,
                 uint64_t offset);
// The same with a user buffer, through a kernel one.
long vnode_read_user(struct vnode *vnode, void *user_buf, size_t size,
                     uint64_t offset);
long vnode_write_user(struct vnode *vnode, const void *user_buf, size_t size,
                      uint64_t offset);

int vfs_mount_root(struct fs *fs);
int vfs_mount(const char *path, struct fs *fs);
int vfs_umount(const char *path);
int vfs_remount(const char *path, bool ro);
struct blkdev;
bool vfs_is_blk_mounted(struct blkdev *dev); // some mounted filesystem is on it
struct kbuf;
void vfs_report_mounts(struct kbuf *buf); // "fsname path rw|ro" a line each
struct vnode *vfs_get_root();             // referenced

// Paths are resolved from base when relative; null means the cwd.
#define VFS_FOLLOW 1 // a final symlink is followed
#define VFS_REAL   2 // search permission by the real ids, for access()

int vfs_lookup(struct vnode *base, const char *path, int flags,
               struct vnode **out);
int vfs_open(struct vnode *base, const char *path, int flags, uint32_t mode,
             struct file **out);
int vfs_open_vnode(struct vnode *vnode, int flags, struct file **out);
int vfs_mkdir(struct vnode *base, const char *path, uint32_t mode);
int vfs_mknod(struct vnode *base, const char *path, uint32_t mode,
              uint64_t rdev);
int vfs_symlink(const char *target, struct vnode *base, const char *path);
long vfs_readlink(struct vnode *base, const char *path, char *buf, size_t size);
int vfs_link(struct vnode *old_base, const char *old_path,
             struct vnode *new_base, const char *new_path, int flags);
int vfs_rename(struct vnode *old_base, const char *old_path,
               struct vnode *new_base, const char *new_path, int flags);
int vfs_unlink(struct vnode *base, const char *path);
int vfs_rmdir(struct vnode *base, const char *path);
int vfs_check_access(struct vnode *base, const char *path, int mask, int flags);
int vfs_truncate(struct vnode *vnode, int64_t size);
int vfs_fsync(struct vnode *vnode);
void vfs_shutdown(); // everything written, every filesystem marked clean
// what MAP_SHARED maps; referenced
struct vobj *vfs_get_vobj(struct vnode *vnode);

int vfs_chdir(struct vnode *dir);
long vfs_getcwd(char *buf, size_t size); // the length with the NUL

int vfs_check_permission(struct vnode *vnode, int mask, bool real);

// The time, as a timestamp: whole seconds, and the nanoseconds past them.
void vfs_get_time(int64_t *sec, uint32_t *ns);

// Marks timestamps; sync also stores them, where the filesystem can.
#define VFS_ATIME 1
#define VFS_MTIME 2
#define VFS_CTIME 4
void vfs_touch(struct vnode *vnode, int what, bool sync);
void vfs_touch_atime(struct vnode *vnode); // atime, relatime style

struct k_timespec;
// times[2] or null
int vfs_utimes(struct vnode *vnode, const struct k_timespec *times);

int vfs_chmod(struct vnode *vnode, uint32_t mode);
int vfs_chown(struct vnode *vnode, uint32_t uid, uint32_t gid); // -1 keeps
int vfs_open_program(const char *path, struct vnode **out);     // checks X_OK
int vfs_check_program(struct vnode *vnode);

long vfs_lseek(struct file *file, long offset, int whence);

struct stat {
    uint64_t st_dev;
    uint64_t st_ino;
    uint64_t st_nlink;
    uint32_t st_mode;
    uint32_t st_uid;
    uint32_t st_gid;
    uint32_t pad0;
    uint64_t st_rdev;
    int64_t st_size;
    int64_t st_blksize;
    int64_t st_blocks;
    uint64_t st_atime, st_atime_nsec;
    uint64_t st_mtime, st_mtime_nsec;
    uint64_t st_ctime, st_ctime_nsec;
    int64_t unused[3];
};

void vfs_fill_stat(struct vnode *vnode, struct stat *stat);

struct file *vfs_open_console();

struct file *file_create(const struct file_ops *ops, int flags, void *data);
struct file *file_ref(struct file *file);
void file_unref(struct file *file);

int pipe_create(struct file *out[2]);
int fifo_open(struct vnode *vnode, int flags, struct file **out);

// Wakes poll and select, which look again; sched_lock held.
void poll_wakeup();

#define POLLIN   0x001
#define POLLPRI  0x002
#define POLLOUT  0x004
#define POLLERR  0x008
#define POLLHUP  0x010
#define POLLNVAL 0x020

// A path from user space and the directory a relative one starts from.
struct upath {
    char *path;
    struct vnode *base; // null for the cwd; the fd table holds it
};

long upath_get(long dirfd, const char *upath, struct upath *usage);
void upath_put(struct upath *usage);
long upath_lookup(long dirfd, const char *upath, long flags,
                  struct vnode **out);

struct k_statfs;
long sys_openat(long dirfd, const char *upath, long flags, long mode);
long sys_fstat(long fd, struct stat *user_stat);
long sys_fstatat(long dirfd, const char *upath, struct stat *user_stat,
                 long flags);
long sys_getdents64(long fd, void *user_buf, long count);
long sys_mkdirat(long dirfd, const char *upath, long mode);
long sys_mknodat(long dirfd, const char *upath, long mode, long dev);
long sys_unlinkat(long dirfd, const char *upath, long flags);
long sys_symlinkat(const char *user_target, long dirfd, const char *upath);
long sys_readlinkat(long dirfd, const char *upath, char *user_buf, long size);
long sys_linkat(long old_dirfd, const char *user_old, long new_dirfd,
                const char *user_new, long flags);
long sys_renameat2(long old_dirfd, const char *user_old, long new_dirfd,
                   const char *user_new, long flags);
long sys_truncate(const char *upath, long size);
long sys_ftruncate(long fd, long size);
long sys_faccessat(long dirfd, const char *upath, long mode, long flags);
// null path: dirfd
long sys_fchmodat(long dirfd, const char *upath, long mode, long flags);
long sys_fchownat(long dirfd, const char *upath, long uid, long gid,
                  long flags);
long sys_utimensat(long dirfd, const char *upath,
                   const struct k_timespec *utimes, long flags);
long sys_umask(long mask);
long sys_chdir(const char *upath);
long sys_fchdir(long fd);
long sys_getcwd(char *user_buf, long size);
long sys_statfs(const char *upath, struct k_statfs *user_stat);
long sys_fstatfs(long fd, struct k_statfs *user_stat);
long sys_sync();
long sys_mount(const char *user_src, const char *user_target,
               const char *user_type, unsigned long flags, const void *data);
long sys_umount2(const char *user_target, int flags);
