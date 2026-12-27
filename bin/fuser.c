#include <ctype.h>
#include <dirent.h>
#include <err.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv) {
    // Parse the options
    int mount = 0, user = 0, c, status = 0;
    while ((c = getopt(argc, argv, "cfu")) != -1) {
        switch (c) {
        case 'c':
            mount = 1;
            break;
        case 'f':
            mount = 0;
            break;
        case 'u':
            user = 1;
            break;
        default:
            fputs("usage: fuser [-cfu] file...\n", stderr);
            return 1;
        }
    }
    if (optind == argc) {
        fputs("usage: fuser [-cfu] file...\n", stderr);
        return 1;
    }

    // Show who has each file open
    for (int i = optind; i < argc; i++) {
        // Find the file; start its line
        struct stat st;
        if (stat(argv[i], &st)) {
            warn("%s", argv[i]);
            status = 1;
            continue;
        }
        fflush(stdout);
        fprintf(stderr, "%s:", argv[i]);

        // Look through each process's files
        DIR *d = opendir("/proc");
        struct dirent *de;
        while (d && (de = readdir(d))) {
            if (!isdigit((unsigned char)de->d_name[0])) {
                continue;
            }
            char path[64], line[128];
            snprintf(path, sizeof path, "/proc/%s/fds", de->d_name);
            FILE *f = fopen(path, "r");
            if (!f) {
                continue;
            }
            int uses = 0, cwd = 0; // any use, and as a working directory
            while (fgets(line, sizeof line, f)) {
                char what[16];
                unsigned long long dev, ino;
                if (sscanf(line, "%15s %llu %llu", what, &dev, &ino) != 3 ||
                    dev != (unsigned long long)st.st_dev ||
                    (!mount && ino != (unsigned long long)st.st_ino)) {
                    continue;
                }
                uses = 1;
                cwd |= !strcmp(what, "cwd");
            }
            fclose(f);
            if (!uses) {
                continue;
            }

            // Print its number; how, and whose, on standard error
            printf(" %s", de->d_name);
            fflush(stdout);
            if (cwd) {
                fputc('c', stderr);
            }
            if (user) {
                snprintf(path, sizeof path, "/proc/%s", de->d_name);
                struct stat ps;
                if (!stat(path, &ps)) { // else it has ended since
                    struct passwd *pw = getpwuid(ps.st_uid);
                    pw ? fprintf(stderr, "(%s)", pw->pw_name)
                       : fprintf(stderr, "(%lu)", (unsigned long)ps.st_uid);
                }
            }
        }
        d ? closedir(d) : 0;
        fputc('\n', stderr);
    }
    return status;
}
