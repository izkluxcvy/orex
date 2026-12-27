#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv) {
    mode_t mode = 0666;
    int c, status = 0, explicit = 0;
    while ((c = getopt(argc, argv, "m:")) != -1) {
        void *set;
        if (c != 'm' || !(set = setmode(optarg))) {
            fprintf(stderr, "usage: mkfifo [-m mode] file...\n");
            return 2;
        }
        mode = getmode(set, 0666);
        free(set);
        explicit = 1;
    }
    for (int i = optind; i < argc; i++) {
        if (mkfifo(argv[i], mode) != 0 ||
            (explicit && chmod(argv[i], mode) != 0)) {
            fprintf(stderr, "mkfifo: %s: %s\n", argv[i], strerror(errno));
            status = 1;
        }
    }
    return status;
}
