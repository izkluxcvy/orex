#include <ctype.h>
#include <dirent.h>
#include <err.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct proc {
    char name[64], state, tty[32], args[512];
    long pid, ppid, pgid, sid, uid, euid, gid, egid, nice, cpu_ms, start, vsize,
        threads;
};

struct col {
    const char *key, *head;
    int width, left; // left-aligned, and the last may run on
};

static const struct col cols[] = {
    {"ruser", "RUSER", 8, 1},    {"user", "USER", 8, 1},
    {"rgroup", "RGROUP", 8, 1},  {"group", "GROUP", 8, 1},
    {"pid", "PID", 5, 0},        {"ppid", "PPID", 5, 0},
    {"pgid", "PGID", 5, 0},      {"pcpu", "%CPU", 4, 0},
    {"vsz", "VSZ", 6, 0},        {"nice", "NI", 3, 0},
    {"etime", "ELAPSED", 11, 0}, {"time", "TIME", 8, 0},
    {"tty", "TT", 8, 1},         {"comm", "COMMAND", 16, 1},
    {"args", "COMMAND", 0, 1},   {"uid", "UID", 5, 0},
    {"state", "S", 1, 1},        {"s", "S", 1, 1},
    {"sid", "SID", 5, 0},        {"f", "F", 1, 0},
    {"pri", "PRI", 3, 0},        {"c", "C", 2, 0},
    {"stime", "STIME", 5, 0},    {"sz", "SZ", 5, 0},
    {"addr", "ADDR", 4, 0},      {"wchan", "WCHAN", 6, 1},
};

static struct {
    const struct col *c;
    char head[64];
} out[64];
static int nout;

static void add_format(const char *spec) {
    for (const char *s = spec;;) {
        s += strspn(s, ", \t");
        if (!*s) {
            return;
        }
        size_t len = strcspn(s, ", \t=");
        const char *eq = s[len] == '='
                             ? s + len + 1
                             : NULL; // the header: the rest of the operand
        size_t k = 0;
        while (k < sizeof cols / sizeof *cols &&
               (strlen(cols[k].key) != len || strncmp(cols[k].key, s, len))) {
            k++;
        }
        if (k == sizeof cols / sizeof *cols) {
            errx(1, "%.*s: no such field", (int)len, s);
        }
        if (nout == 64) {
            errx(1, "too many fields");
        }
        out[nout].c = &cols[k];
        snprintf(out[nout].head, sizeof out[nout].head, "%s",
                 eq ? eq : cols[k].head);
        nout++;
        if (eq) {
            return;
        }
        s += len;
    }
}

static int read_proc(const char *pid, struct proc *p) {
    // Read /proc/<pid>/status
    char path[64], line[256];
    snprintf(path, sizeof path, "/proc/%s/status", pid);
    FILE *f = fopen(path, "r");
    if (!f) {
        return 0;
    }
    memset(p, 0, sizeof *p);
    while (fgets(line, sizeof line, f)) {
        // Split each line into a key and a value
        char key[32], val[200];
        if (sscanf(line, "%31s %199[^\n]", key, val) != 2) {
            continue;
        }
        long v = strtol(val, NULL, 10);

        // Strings, then numbers
        if (!strcmp(key, "name")) {
            snprintf(p->name, sizeof p->name, "%s", val);
        } else if (!strcmp(key, "state")) {
            p->state = val[0];
        } else if (!strcmp(key, "tty")) {
            snprintf(p->tty, sizeof p->tty, "%s", val);
        }
        struct {
            const char *k;
            long *v;
        } nums[] = {
            {"pid", &p->pid},        {"ppid", &p->ppid},   {"pgid", &p->pgid},
            {"sid", &p->sid},        {"uid", &p->uid},     {"euid", &p->euid},
            {"gid", &p->gid},        {"egid", &p->egid},   {"nice", &p->nice},
            {"cpu_ms", &p->cpu_ms},  {"start", &p->start}, {"vsize", &p->vsize},
            {"threads", &p->threads}};
        for (size_t i = 0; i < sizeof nums / sizeof *nums; i++) {
            if (!strcmp(key, nums[i].k)) {
                *nums[i].v = v;
            }
        }
    }
    fclose(f);

    // Read the arguments from /proc/<pid>/cmdline
    snprintf(path, sizeof path, "/proc/%s/cmdline", pid);
    if ((f = fopen(path, "r"))) {
        size_t n = fread(p->args, 1, sizeof p->args - 1, f);
        fclose(f);
        for (size_t i = 0; i + 1 < n; i++) {
            if (!p->args[i]) {
                p->args[i] = ' ';
            } else if (iscntrl((unsigned char)p->args[i])) {
                p->args[i] =
                    '?'; // no line of its own, no orders to the terminal
            }
        }
        p->args[n] = 0;
    }

    // None: use the name in brackets
    if (!p->args[0]) {
        snprintf(p->args, sizeof p->args, "[%s]", p->name);
    }
    return 1;
}

static const char *user_name(long uid, char *buf, size_t n) {
    struct passwd *pw = getpwuid(uid);
    pw ? snprintf(buf, n, "%s", pw->pw_name) : snprintf(buf, n, "%ld", uid);
    return buf;
}

static const char *group_name(long gid, char *buf, size_t n) {
    struct group *gr = getgrgid(gid);
    gr ? snprintf(buf, n, "%s", gr->gr_name) : snprintf(buf, n, "%ld", gid);
    return buf;
}

static void field(const struct col *c, const struct proc *p, char *buf,
                  size_t n) {
    const char *k = c->key;
    long secs;
    if (!strcmp(k, "ruser")) {
        user_name(p->uid, buf, n);
    } else if (!strcmp(k, "user") || !strcmp(k, "uid")) {
        !strcmp(k, "uid") ? (void)snprintf(buf, n, "%ld", p->euid)
                          : (void)user_name(p->euid, buf, n);
    } else if (!strcmp(k, "rgroup")) {
        group_name(p->gid, buf, n);
    } else if (!strcmp(k, "group")) {
        group_name(p->egid, buf, n);
    } else if (!strcmp(k, "pid") || !strcmp(k, "ppid") || !strcmp(k, "pgid") ||
               !strcmp(k, "sid")) {
        snprintf(buf, n, "%ld",
                 k[1] == 'i'   ? p->pid
                 : k[1] == 'p' ? p->ppid
                 : k[0] == 'p' ? p->pgid
                               : p->sid);
    } else if (!strcmp(k, "pcpu") || !strcmp(k, "c")) {
        long el = time(NULL) - p->start;
        long pm =
            el > 0 ? p->cpu_ms / el : 0; // tenths of a percent of its life
        pm = pm > 1000 * p->threads ? 1000 * p->threads : pm;
        k[0] == 'c' ? snprintf(buf, n, "%ld", pm > 999 ? 99 : pm / 10)
                    : snprintf(buf, n, "%ld.%ld", pm / 10, pm % 10);
    } else if (!strcmp(k, "vsz") || !strcmp(k, "sz")) {
        snprintf(buf, n, "%ld",
                 k[0] == 'v' ? p->vsize / 1024 : p->vsize / 4096);
    } else if (!strcmp(k, "nice")) {
        snprintf(buf, n, "%ld", p->nice + 20); // as POSIX has it: 20 is none
    } else if (!strcmp(k, "pri")) {
        snprintf(buf, n, "%ld", 60 + p->nice);
    } else if (!strcmp(k, "etime")) { // [[dd-]hh:]mm:ss
        secs = time(NULL) - p->start;
        secs < 0 ? secs = 0 : 0;
        if (secs >= 86400) {
            snprintf(buf, n, "%ld-%02ld:%02ld:%02ld", secs / 86400,
                     secs / 3600 % 24, secs / 60 % 60, secs % 60);
        } else if (secs >= 3600) {
            snprintf(buf, n, "%02ld:%02ld:%02ld", secs / 3600, secs / 60 % 60,
                     secs % 60);
        } else {
            snprintf(buf, n, "%02ld:%02ld", secs / 60, secs % 60);
        }
    } else if (!strcmp(k, "time")) { // [dd-]hh:mm:ss
        secs = p->cpu_ms / 1000;
        if (secs >= 86400) {
            snprintf(buf, n, "%ld-%02ld:%02ld:%02ld", secs / 86400,
                     secs / 3600 % 24, secs / 60 % 60, secs % 60);
        } else {
            snprintf(buf, n, "%02ld:%02ld:%02ld", secs / 3600, secs / 60 % 60,
                     secs % 60);
        }
    } else if (!strcmp(k, "tty")) {
        snprintf(buf, n, "%s", p->tty[0] == '-' ? "?" : p->tty);
    } else if (!strcmp(k, "comm")) {
        snprintf(buf, n, "%s", p->name);
    } else if (!strcmp(k, "args")) {
        snprintf(buf, n, "%s", p->args);
    } else if (!strcmp(k, "state") || !strcmp(k, "s")) {
        snprintf(buf, n, "%c", p->state);
    } else if (!strcmp(k, "f")) {
        snprintf(buf, n, "%d", 1);
    } else if (!strcmp(k, "stime")) {
        time_t t = p->start;
        struct tm *tm = localtime(&t);
        strftime(buf, n, time(NULL) - t < 86400 ? "%H:%M" : "%b%d", tm);
    } else {
        snprintf(buf, n, "-"); // addr, wchan: not kept
    }
}

static char **list(const char *s, int *n) {
    char **v = NULL, *copy = strdup(s), *save;
    *n = 0;
    for (char *t = strtok_r(copy, ", \t", &save); t;
         t = strtok_r(NULL, ", \t", &save)) {
        v = realloc(v, (size_t)(*n + 1) * sizeof *v);
        v[(*n)++] = t;
    }
    return v;
}

static int in(char **v, int n, const char *s) {
    for (int i = 0; i < n; i++) {
        if (!strcmp(v[i], s)) {
            return 1;
        }
    }
    return 0;
}

static int in_ids(char **v, int n, long id, int group) {
    char buf[64];
    for (int i = 0; i < n; i++) {
        char *e;
        long x = strtol(v[i], &e, 10);
        if ((!*e && x == id) ||
            !strcmp(v[i], group ? group_name(id, buf, sizeof buf)
                                : user_name(id, buf, sizeof buf))) {
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    // Parse the options
    int all = 0, not_leaders = 0, others_tty = 0, full = 0, lng = 0, c;
    char **pids = NULL, **ttys = NULL, **users = NULL, **rusers = NULL,
         **groups = NULL, **rgroups = NULL;
    int npids = 0, nttys = 0, nusers = 0, nrusers = 0, ngroups = 0,
        nrgroups = 0, select = 0;
    while ((c = getopt(argc, argv, "aAdefg:G:ln:o:p:t:u:U:")) != -1) {
        switch (c) {
        case 'A':
        case 'e':
            all = 1;
            break;
        case 'a':
            others_tty = 1;
            break;
        case 'd':
            not_leaders = 1;
            break;
        case 'f':
            full = 1;
            break;
        case 'l':
            lng = 1;
            break;
        case 'n':
            break; // no name list to use
        case 'o':
            add_format(optarg);
            break;
        case 'p':
            pids = list(optarg, &npids), select = 1;
            break;
        case 't':
            ttys = list(optarg, &nttys), select = 1;
            break;
        case 'u':
            users = list(optarg, &nusers), select = 1;
            break;
        case 'U':
            rusers = list(optarg, &nrusers), select = 1;
            break;
        case 'g':
            groups = list(optarg, &ngroups), select = 1;
            break;
        case 'G':
            rgroups = list(optarg, &nrgroups), select = 1;
            break;
        default:
            fputs("usage: ps [-aA] [-defl] [-g grouplist] [-G grouplist] [-o "
                  "format] [-p proclist]\n"
                  "          [-t termlist] [-u userlist] [-U userlist]\n",
                  stderr);
            return 1;
        }
    }
    if (!nout) { // POSIX's columns and headings, a field at a time for the
                 // headings
        static const char *const plain[] = {"pid", "tty=TTY", "time",
                                            "comm=CMD"};
        static const char *const f[] = {"user=UID", "pid",     "ppid",
                                        "c",        "stime",   "tty=TTY",
                                        "time",     "args=CMD"};
        static const char *const l[] = {
            "f",    "s",    "uid", "pid",   "ppid",    "c",    "pri",
            "nice", "addr", "sz",  "wchan", "tty=TTY", "time", "comm=CMD"};
        static const char *const lf[] = {"f",       "s",    "user=UID", "pid",
                                         "ppid",    "c",    "pri",      "nice",
                                         "addr",    "sz",   "wchan",    "stime",
                                         "tty=TTY", "time", "args=CMD"};
        const char *const *v = lng ? (full ? lf : l) : full ? f : plain;
        size_t n = lng ? (full ? sizeof lf / sizeof *lf : sizeof l / sizeof *l)
                   : full ? sizeof f / sizeof *f
                          : sizeof plain / sizeof *plain;
        for (size_t i = 0; i < n; i++) {
            add_format(v[i]);
        }
    }

    // Find who we are
    // The caller's terminal and user: what ps alone shows.
    struct proc me = {0};
    char self[16];
    snprintf(self, sizeof self, "%d", getpid());
    read_proc(self, &me);

    // Read every process in /proc, as selected
    DIR *d = opendir("/proc");
    if (!d) {
        err(1, "/proc");
    }
    struct proc *ps = NULL;
    size_t n = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!isdigit((unsigned char)de->d_name[0])) {
            continue;
        }
        struct proc p;
        if (!read_proc(de->d_name, &p)) {
            continue;
        }
        int want;
        if (all) {
            want = 1;
        } else if (select || others_tty || not_leaders) {
            want = 0;
            if (others_tty && p.tty[0] != '-' && p.pid != p.sid) {
                want = 1; // with a terminal, not a session leader
            }
            if (not_leaders && p.pid != p.sid) {
                want = 1;
            }
            char pid[16];
            snprintf(pid, sizeof pid, "%ld", p.pid);
            want |= npids && in(pids, npids, pid);
            want |= nttys &&
                    (in(ttys, nttys, p.tty) || (!strncmp(p.tty, "pts/", 4) &&
                                                in(ttys, nttys, p.tty + 4)));
            want |= nusers && in_ids(users, nusers, p.euid, 0);
            want |= nrusers && in_ids(rusers, nrusers, p.uid, 0);
            want |= ngroups && in_ids(groups, ngroups, p.sid,
                                      1); // -g: sessions, by POSIX's leave
            want |= nrgroups && in_ids(rgroups, nrgroups, p.gid, 1);
        } else {
            want = p.euid == me.euid && !strcmp(p.tty, me.tty);
        }
        if (want) {
            ps = realloc(ps, (n + 1) * sizeof *ps);
            ps[n++] = p;
        }
    }
    closedir(d);

    // Print the header, then a line each
    int any_head = 0;
    for (int i = 0; i < nout; i++) {
        any_head |= out[i].head[0] != 0;
    }
    for (int pass = any_head ? 0 : 1; pass <= 1;
         pass++) { // the header, then each process
        for (size_t k = 0; k < (pass ? n : 1); k++) {
            for (int i = 0; i < nout; i++) {
                char buf[600];
                const char *s =
                    pass ? (field(out[i].c, &ps[k], buf, sizeof buf), buf)
                         : out[i].head;
                int w = out[i].c->width, hw = strlen(out[i].head);
                w = hw > w ? hw : w;
                if (i + 1 == nout) {
                    out[i].c->left ? printf("%s", s)
                                   : printf("%*s", w, s); // the last runs on
                } else if (out[i].c->left) {
                    printf("%-*s ", w, s);
                } else {
                    printf("%*s ", w, s);
                }
            }
            putchar('\n');
        }
    }
    return fflush(stdout) || !n; // none found: 1
}
