#include <dirent.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <locale.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

static bool all, almost, classify, slash, dirs_only, unsorted, inode, blocks,
    kilo, quote;
static bool rev, recurse, numeric, no_owner, no_group, deref_all, deref_args;
static char format; // 'l', 'C', 'x', 'm', '1'
static char sortby; // 't', 'S', 0
static char timeby = 'm';
static int status;
static int width = 80;
static bool printed;

struct ent {
    char *name;
    char *path;
    struct stat st;
    bool ok;
};

static const struct timespec *when(const struct stat *st) {
    if (timeby == 'c') {
        return &st->st_ctim;
    } else if (timeby == 'u') {
        return &st->st_atim;
    } else {
        return &st->st_mtim;
    }
}

static int cmp(const void *pa, const void *pb) {
    const struct ent *a = pa, *b = pb;
    int r = 0;
    if (sortby == 't') {
        const struct timespec *x = when(&a->st);
        const struct timespec *y = when(&b->st);
        if (x->tv_sec != y->tv_sec) {
            r = x->tv_sec < y->tv_sec ? 1 : -1;
        } else if (x->tv_nsec != y->tv_nsec) {
            r = x->tv_nsec < y->tv_nsec ? 1 : -1;
        } else {
            r = 0;
        }
    } else if (sortby == 'S') {
        if (a->st.st_size != b->st.st_size) {
            r = a->st.st_size < b->st.st_size ? 1 : -1;
        } else {
            r = 0;
        }
    }
    if (!r) {
        r = strcoll(a->name, b->name);
    }
    return rev ? -r : r;
}

static long long blocks_of(const struct stat *st) {
    long long b = (long long)st->st_blocks;
    return kilo ? (b + 1) / 2 : b;
}

static char indicator(const struct stat *st) {
    if (slash || classify) {
        if (S_ISDIR(st->st_mode)) {
            return '/';
        }
    }
    if (!classify) {
        return 0;
    }
    if (S_ISLNK(st->st_mode)) {
        return '@';
    }
    if (S_ISFIFO(st->st_mode)) {
        return '|';
    }
    if (S_ISSOCK(st->st_mode)) {
        return '=';
    }
    if (S_ISREG(st->st_mode) && (st->st_mode & 0111)) {
        return '*';
    }
    return 0;
}

static int shown(const char *name, char *out, size_t size) {
    int w = 0;
    size_t o = 0;
    mbstate_t ms = {0};
    for (const char *p = name; *p && o + 8 < size;) {
        wchar_t wc;
        size_t n = mbrtowc(&wc, p, strlen(p), &ms);
        if (n == (size_t)-1 || n == (size_t)-2) {
            memset(&ms, 0, sizeof(ms));
            out[o++] = quote ? '?' : *p;
            p++;
            w++;
            continue;
        }

        int cw = wcwidth(wc);
        if (quote && cw < 0) {
            out[o++] = '?';
            w++;
        } else {
            memcpy(out + o, p, n);
            o += n;
            w += cw > 0 ? cw : 0;
        }
        p += n;
    }
    out[o] = 0;
    return w;
}

static void mode_string(mode_t m, char *s) {
    // Type
    s[0] = S_ISDIR(m)    ? 'd'
           : S_ISLNK(m)  ? 'l'
           : S_ISCHR(m)  ? 'c'
           : S_ISBLK(m)  ? 'b'
           : S_ISFIFO(m) ? 'p'
           : S_ISSOCK(m) ? 's'
                         : '-';

    // rwx
    const char *rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; i++) {
        s[i + 1] = (m & (0400 >> i)) ? rwx[i] : '-';
    }

    // setuid, setgid, sticky
    if (m & S_ISUID) {
        s[3] = (m & S_IXUSR) ? 's' : 'S';
    }
    if (m & S_ISGID) {
        s[6] = (m & S_IXGRP) ? 's' : 'S';
    }
    if (m & S_ISVTX) {
        s[9] = (m & S_IXOTH) ? 't' : 'T';
    }
    s[10] = 0;
}

static void long_line(const struct ent *e, int wl, int wu, int wg, int ws,
                      int wi, int wb) {
    char mode[12], name[4 * PATH_MAX], date[64];

    // Print inode, blocks, mode, links
    mode_string(e->st.st_mode, mode);
    if (inode) {
        printf("%*llu ", wi, (unsigned long long)e->st.st_ino);
    }
    if (blocks) {
        printf("%*lld ", wb, blocks_of(&e->st));
    }
    printf("%s %*lu ", mode, wl, (unsigned long)e->st.st_nlink);

    // Print owner and group
    if (!no_owner) {
        struct passwd *pw = numeric ? nullptr : getpwuid(e->st.st_uid);
        if (pw) {
            printf("%-*s ", wu, pw->pw_name);
        } else {
            printf("%-*u ", wu, (unsigned)e->st.st_uid);
        }
    }
    if (!no_group) {
        struct group *gr = numeric ? nullptr : getgrgid(e->st.st_gid);
        if (gr) {
            printf("%-*s ", wg, gr->gr_name);
        } else {
            printf("%-*u ", wg, (unsigned)e->st.st_gid);
        }
    }

    // Print size or device numbers
    if (S_ISCHR(e->st.st_mode) || S_ISBLK(e->st.st_mode)) {
        printf("%*u, %*u ", ws > 5 ? ws - 5 : 3, (unsigned)(e->st.st_rdev >> 8),
               3, (unsigned)(e->st.st_rdev & 0xff));
    } else {
        printf("%*lld ", ws, (long long)e->st.st_size);
    }

    // Print date, name
    time_t t = when(&e->st)->tv_sec;
    time_t now = time(nullptr);
    struct tm *tm = localtime(&t);
    strftime(date, sizeof(date),
             t > now - 15778476 && t <= now ? "%b %e %H:%M" : "%b %e  %Y", tm);
    shown(e->name, name, sizeof(name));
    printf("%s %s", date, name);

    // Print link target or indicator
    char ind = indicator(&e->st);
    if (S_ISLNK(e->st.st_mode)) {
        char target[PATH_MAX];
        ssize_t n = readlink(e->path, target, sizeof(target) - 1);
        if (n >= 0) {
            target[n] = 0;
            shown(target, name, sizeof(name));
            printf(" -> %s", name);
        }
        ind = 0;
    }
    if (ind) {
        putchar(ind);
    }
    putchar('\n');
}

static int digits(unsigned long long v) {
    int n = 1;
    while (v >= 10) {
        v /= 10;
        n++;
    }
    return n;
}

static void list(struct ent *v, size_t n, bool is_dir_listing) {
    // Sort
    if (!unsorted) {
        qsort(v, n, sizeof(*v), cmp);
    }

    // Print total
    if (format == 'l' || (blocks && is_dir_listing)) {
        long long total = 0;
        for (size_t i = 0; i < n; i++) {
            total += blocks_of(&v[i].st);
        }
        if (is_dir_listing && (format == 'l' || blocks)) {
            printf("total %lld\n", total);
        }
    }

    // -l: find column widths, then print each line
    if (format == 'l') {
        int wl = 1, wu = 1, wg = 1, ws = 1, wi = 1, wb = 1;
        for (size_t i = 0; i < n; i++) {
            char buf[32];
            struct passwd *pw = numeric ? nullptr : getpwuid(v[i].st.st_uid);
            struct group *gr = numeric ? nullptr : getgrgid(v[i].st.st_gid);
            int k;
            wl = (k = digits(v[i].st.st_nlink)) > wl ? k : wl;
            wu = (k = pw ? (int)strlen(pw->pw_name)
                         : snprintf(buf, sizeof(buf), "%u",
                                    (unsigned)v[i].st.st_uid)) > wu
                     ? k
                     : wu;
            wg = (k = gr ? (int)strlen(gr->gr_name)
                         : snprintf(buf, sizeof(buf), "%u",
                                    (unsigned)v[i].st.st_gid)) > wg
                     ? k
                     : wg;
            k = S_ISCHR(v[i].st.st_mode) || S_ISBLK(v[i].st.st_mode)
                    ? 8
                    : digits((unsigned long long)v[i].st.st_size);
            ws = k > ws ? k : ws;
            wi = (k = digits(v[i].st.st_ino)) > wi ? k : wi;
            wb = (k = digits((unsigned long long)blocks_of(&v[i].st))) > wb
                     ? k
                     : wb;
        }
        for (size_t i = 0; i < n; i++) {
            long_line(&v[i], wl, wu, wg, ws, wi, wb);
        }
        return;
    }

    // Other formats: make each cell and width
    char **cells = malloc((n ? n : 1) * sizeof(*cells));
    int *cw = malloc((n ? n : 1) * sizeof(*cw));
    int maxw = 0, wi = 1, wb = 1;
    for (size_t i = 0; i < n; i++) {
        int k;
        wi = (k = digits(v[i].st.st_ino)) > wi ? k : wi;
        wb =
            (k = digits((unsigned long long)blocks_of(&v[i].st))) > wb ? k : wb;
    }
    for (size_t i = 0; i < n; i++) {
        char name[4 * PATH_MAX];
        char cell[4 * PATH_MAX];
        int w = shown(v[i].name, name, sizeof(name));
        int len = 0;
        if (inode) {
            len += snprintf(cell + len, sizeof(cell) - (size_t)len, "%*llu ",
                            wi, (unsigned long long)v[i].st.st_ino);
        }
        if (blocks) {
            len += snprintf(cell + len, sizeof(cell) - (size_t)len, "%*lld ",
                            wb, blocks_of(&v[i].st));
        }
        w += len;
        char ind = indicator(&v[i].st);
        len += snprintf(cell + len, sizeof(cell) - (size_t)len, "%s", name);
        if (ind) {
            cell[len++] = ind;
            cell[len] = 0;
            w++;
        }
        cells[i] = strdup(cell);
        cw[i] = w;
        maxw = w > maxw ? w : maxw;
    }

    // Print cells
    if (format == 'm') {
        int col = 0;
        for (size_t i = 0; i < n; i++) {
            int need = cw[i] + (i + 1 < n ? 2 : 0);
            if (col && col + need > width) {
                putchar('\n');
                col = 0;
            }
            printf("%s%s", cells[i], i + 1 < n ? ", " : "");
            col += need;
        }
        if (n) {
            putchar('\n');
        }
    } else if (format == '1') {
        for (size_t i = 0; i < n; i++) {
            puts(cells[i]);
        }
    } else if (n) {
        int colw = maxw + 2;
        int ncols = width / colw > 0 ? width / colw : 1;
        int nrows = (int)((n + (size_t)ncols - 1) / (size_t)ncols);
        if (format == 'C') {
            ncols = (int)((n + (size_t)nrows - 1) / (size_t)nrows);
        }
        for (int r = 0; r < nrows; r++) {
            for (int c = 0; c < ncols; c++) {
                size_t i = format == 'x' ? (size_t)(r * ncols + c)
                                         : (size_t)(c * nrows + r);
                if (i >= n) {
                    continue;
                }
                size_t next = format == 'x' ? i + 1 : i + (size_t)nrows;
                bool last = c == ncols - 1 || next >= n ||
                            (format == 'x' && (int)(next % (size_t)ncols) == 0);
                printf("%s", cells[i]);
                if (!last) {
                    printf("%*s", colw - cw[i], "");
                }
            }
            putchar('\n');
        }
    }

    // Free cells
    for (size_t i = 0; i < n; i++) {
        free(cells[i]);
    }
    free(cells);
    free(cw);
}

static int get(struct ent *e, bool follow) {
    if ((follow ? stat : lstat)(e->path, &e->st)) {
        if (follow && !lstat(e->path, &e->st)) {
            return 1;
        }
        warn("%s", e->name);
        status = 1;
        return 0;
    }
    return 1;
}

static void list_dir(const char *path, bool header);

static void entries_of(const char *path) {
    // Open directory
    DIR *d = opendir(path);
    if (!d) {
        warn("%s", path);
        status = 1;
        return;
    }

    // Read entries
    struct ent *v = nullptr;
    size_t n = 0, cap = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        const char *nm = de->d_name;
        if (nm[0] == '.' && !all &&
            !(almost && strcmp(nm, ".") && strcmp(nm, ".."))) {
            continue;
        }
        if (n == cap) {
            v = realloc(v, (cap = cap ? 2 * cap : 64) * sizeof(*v));
        }
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%s%s%s", path,
                 path[strlen(path) - 1] == '/' ? "" : "/", nm);
        v[n].name = strdup(nm);
        v[n].path = strdup(full);
        v[n].ok = get(&v[n], deref_all);
        if (v[n].ok) {
            n++;
        } else {
            free(v[n].name);
            free(v[n].path);
        }
    }

    // List entries
    closedir(d);
    list(v, n, true);

    // -R: list subdirectories
    if (recurse) {
        for (size_t i = 0; i < n; i++) {
            if (S_ISDIR(v[i].st.st_mode) && strcmp(v[i].name, ".") &&
                strcmp(v[i].name, "..")) {
                list_dir(v[i].path, true);
            }
        }
    }
    for (size_t i = 0; i < n; i++) {
        free(v[i].name);
        free(v[i].path);
    }
    free(v);
}

static void list_dir(const char *path, bool header) {
    if (printed) {
        putchar('\n');
    }
    if (header) {
        printf("%s:\n", path);
    }
    printed = true;
    entries_of(path);
}

int main(int argc, char *argv[]) {
    // Find terminal width
    setlocale(LC_ALL, "");
    bool tty = isatty(STDOUT_FILENO);
    quote = tty;
    const char *cols = getenv("COLUMNS");
    struct winsize ws;
    if (cols && atoi(cols) > 0) {
        width = atoi(cols);
    } else if (tty && !ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) && ws.ws_col) {
        width = ws.ws_col;
    }

    // Parse options
    int c;
    while ((c = getopt(argc, argv, "ACFHLRSacdfgiklmnopqrstux1")) != -1) {
        switch (c) {
        case 'A':
            almost = true;
            break;
        case 'a':
            all = true;
            break;
        case 'C':
        case 'x':
        case 'm':
        case '1':
            format = (char)c;
            break;
        case 'l':
            format = 'l';
            break;
        case 'g':
            format = 'l';
            no_owner = true;
            break;
        case 'o':
            format = 'l';
            no_group = true;
            break;
        case 'n':
            format = 'l';
            numeric = true;
            break;
        case 'F':
            classify = true;
            break;
        case 'p':
            slash = true;
            break;
        case 'H':
            deref_args = true;
            break;
        case 'L':
            deref_all = true;
            break;
        case 'R':
            recurse = true;
            break;
        case 'S':
            sortby = 'S';
            break;
        case 't':
            sortby = 't';
            break;
        case 'c':
        case 'u':
            timeby = (char)c;
            break;
        case 'd':
            dirs_only = true;
            break;
        case 'f':
            all = true;
            unsorted = true;
            break;
        case 'i':
            inode = true;
            break;
        case 'k':
            kilo = true;
            break;
        case 'q':
            quote = true;
            break;
        case 'r':
            rev = true;
            break;
        case 's':
            blocks = true;
            break;
        default:
            fputs("usage: ls [-ACFHLRSacdfgiklmnopqrstux1] [file...]\n",
                  stderr);
            return 1;
        }
    }

    // Fill in defaults
    if (!format) {
        format = tty ? 'C' : '1';
    }

    if (unsorted) {
        rev = false;
        sortby = 0;
    }
    int n = argc - optind;
    char *dot = ".";
    char **ops = n ? argv + optind : &dot;
    size_t nops = n ? (size_t)n : 1;
    struct ent *files = calloc(nops, sizeof(*files));
    struct ent *dirs = calloc(nops, sizeof(*dirs));
    size_t nf = 0, nd = 0;
    bool follow_ops =
        deref_all || deref_args || (!dirs_only && !classify && format != 'l');
    for (size_t i = 0; i < nops; i++) {
        struct ent e = {ops[i], ops[i], {0}, false};
        if (!get(&e, follow_ops)) {
            continue;
        }
        if (S_ISDIR(e.st.st_mode) && !dirs_only) {
            dirs[nd++] = e;
        } else {
            files[nf++] = e;
        }
    }

    // List files first, then directories
    if (nf) {
        list(files, nf, false);
        printed = true;
    }
    if (!unsorted) {
        qsort(dirs, nd, sizeof(*dirs), cmp);
    }
    for (size_t i = 0; i < nd; i++) {
        list_dir(dirs[i].path, nf + nd > 1 || recurse);
    }
    if (fflush(stdout)) {
        err(1, "stdout");
    }
    return status;
}
