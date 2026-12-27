#include <err.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static bool force, interactive;

static bool yes() {
    int c = getchar();
    int first = c;
    while (c != '\n' && c != EOF) {
        c = getchar();
    }
    return first == 'y' || first == 'Y';
}

static int run(char *const argv[]) {
    pid_t pid = fork();
    if (pid == 0) {
        execv(argv[0], argv);
        _exit(127);
    }
    int st;
    if (pid < 0 || waitpid(pid, &st, 0) < 0) {
        return -1;
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int move(char *src, char *dst) {
    // Look up source
    struct stat ss, ds;
    if (lstat(src, &ss)) {
        warn("%s", src);
        return 1;
    }

    // Ask
    bool exists = !lstat(dst, &ds);
    if (exists && !force &&
        (interactive ||
         (!S_ISLNK(ds.st_mode) && access(dst, W_OK) && isatty(STDIN_FILENO)))) {
        fprintf(stderr, "mv: overwrite %s? ", dst);
        if (!yes()) {
            return 0;
        }
    }

    // Check if the same file
    if (exists && ss.st_dev == ds.st_dev && ss.st_ino == ds.st_ino) {
        return 0;
    }

    // Try rename
    if (!rename(src, dst)) {
        return 0;
    }
    if (errno != EXDEV) {
        warn("%s -> %s", src, dst);
        return 1;
    }

    // Another filesystem: copy and remove
    if (exists) {
        if (S_ISDIR(ds.st_mode) != S_ISDIR(ss.st_mode)) {
            warnx("%s: %s", dst,
                  S_ISDIR(ds.st_mode) ? "is a directory" : "not a directory");
            return 1;
        }
    }
    char *cp_argv[] = {"/bin/cp", "-PRp", "--", src, dst, nullptr};
    char *rm_argv[] = {"/bin/rm", "-rf", "--", src, nullptr};
    if (run(cp_argv)) {
        warnx("%s: failed to copy at %s", src, dst);
        return 1;
    }
    return run(rm_argv) ? 1 : 0;
}

int main(int argc, char *argv[]) {
    // Parse options
    int c;
    while ((c = getopt(argc, argv, "fi")) != -1) {
        switch (c) {
        case 'f':
            force = true;
            interactive = false;
            break;
        case 'i':
            interactive = true;
            force = false;
            break;
        default:
            goto usage;
        }
    }
    int n = argc - optind;
    if (n < 2) {
    usage:
        fputs("usage: mv [-if] source target\n"
              "       mv [-if] source... directory\n",
              stderr);
        return 1;
    }

    // Move files
    char *target = argv[argc - 1];
    struct stat st;
    bool is_dir = !stat(target, &st) && S_ISDIR(st.st_mode);
    if (n == 2 && !is_dir) {
        return move(argv[optind], target);
    }
    if (!is_dir) {
        errx(1, "%s: not a directory", target);
    }
    int status = 0;
    for (int i = optind; i < argc - 1; i++) {
        char path[PATH_MAX];
        char *src = argv[i];
        size_t len = strlen(src);
        while (len > 1 && src[len - 1] == '/') {
            src[--len] = '\0';
        }
        const char *base = strrchr(src, '/');
        base = base ? base + 1 : src;
        if (snprintf(path, sizeof(path), "%s/%s", target, base) >=
            (int)sizeof(path)) {
            warnc(ENAMETOOLONG, "%s/%s", target, base);
            status = 1;
            continue;
        }
        status |= move(src, path);
    }
    return status;
}
