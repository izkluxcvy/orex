#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NGROUPS 16

static const char *name_of(unsigned id, int is_group) {
    if (is_group) {
        struct group *gr = getgrgid(id);
        return gr ? gr->gr_name : NULL;
    }
    struct passwd *pw = getpwuid(id);
    return pw ? pw->pw_name : NULL;
}

static void who(const char *tag, unsigned id, int is_group) {
    const char *name = name_of(id, is_group);
    printf("%s%u", tag, id);
    if (name) {
        printf("(%s)", name);
    }
}

static void one(unsigned id, int is_group, int names) {
    const char *name = names ? name_of(id, is_group) : NULL;
    if (name) {
        fputs(name, stdout);
    } else {
        printf("%u", id);
    }
}

int main(int argc, char **argv) {
    // Parse the options
    int mode = 0, names = 0, real = 0, c;
    while ((c = getopt(argc, argv, "ugGnr")) != -1) {
        if (c == 'n') {
            names = 1;
        } else if (c == 'r') {
            real = 1;
        } else if (c == 'u' || c == 'g' || c == 'G') {
            mode = c;
        } else {
            fputs("usage: id [-u | -g | -G] [-nr] [user]\n", stderr);
            return 2;
        }
    }
    if (argc - optind > 1) {
        fputs("usage: id [-u | -g | -G] [-nr] [user]\n", stderr);
        return 2;
    }

    // Get ours, or another user's
    uid_t ru = getuid(), eu = geteuid();
    gid_t rg = getgid(), eg = getegid(), groups[NGROUPS];
    int n = getgroups(NGROUPS, groups);
    if (argc > optind) { // another user: as their login would have them
        struct passwd *pw = getpwnam(argv[optind]);
        char *end;
        unsigned long num = strtoul(argv[optind], &end, 10);
        if (!pw && !*end && *argv[optind]) {
            pw = getpwuid((uid_t)num);
        }
        if (!pw) {
            fprintf(stderr, "id: %s: no such user\n", argv[optind]);
            return 1;
        }
        ru = eu = pw->pw_uid, rg = eg = pw->pw_gid, n = 0;
        struct group *gr;
        setgrent();
        while ((gr = getgrent()) && n < NGROUPS) {
            for (char **m = gr->gr_mem; *m; m++) {
                if (!strcmp(*m, pw->pw_name)) {
                    groups[n++] = gr->gr_gid;
                    break;
                }
            }
        }
        endgrent();
    }

    // -u, -g and -G
    if (mode == 'u' || mode == 'g') {
        one(mode == 'u' ? (real ? ru : eu) : (real ? rg : eg), mode == 'g',
            names);
        putchar('\n');
        return 0;
    }
    if (mode == 'G') {
        one(eg, 1, names);
        for (int i = 0; i < n; i++) {
            if (groups[i] != eg) {
                putchar(' ');
                one(groups[i], 1, names);
            }
        }
        putchar('\n');
        return 0;
    }

    // Print all of it
    who("uid=", ru, 0);
    if (eu != ru) {
        who(" euid=", eu, 0);
    }
    who(" gid=", rg, 1);
    if (eg != rg) {
        who(" egid=", eg, 1);
    }
    who(" groups=", eg, 1);
    for (int i = 0; i < n; i++) {
        if (groups[i] != eg) {
            who(",", groups[i], 1);
        }
    }
    putchar('\n');
    return 0;
}
