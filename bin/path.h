#pragma once
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

// What the commands do with path names.

// Cut the slashes at the end; a path of only slashes keeps one.
static inline void trim_slashes(char *path) {
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/') {
        path[--len] = '\0';
    }
}

// What follows the last slash, or all of it.
static inline const char *get_last_part(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

// Make dir/name; false if it is too long.
static inline bool join_path(char result[PATH_MAX], const char *dir,
                             const char *name) {
    size_t dir_len = strlen(dir);
    bool has_end = dir_len > 0 && dir[dir_len - 1] == '/';
    if (snprintf(result, PATH_MAX, "%s%s%s", dir, has_end ? "" : "/", name) >=
        PATH_MAX) {
        errno = ENAMETOOLONG;
        return false;
    }
    return true;
}

// Is it a directory, or a link to one?
static inline bool is_directory(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

// Leave the directory it is in: /a/b becomes /a, and /a becomes /. False if
// there is no slash.
static inline bool cut_to_parent(char *path) {
    char *slash = strrchr(path, '/');
    if (!slash) {
        return false;
    }
    slash[slash == path ? 1 : 0] = '\0';
    return true;
}

// Are they of one file, by whatever names?
static inline bool is_same_file(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}
