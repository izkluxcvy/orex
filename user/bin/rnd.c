#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <unistd.h>

static int global;

static void hex(const char *what, const unsigned char *p, int n) {
    printf("%-12s", what);
    for (int i = 0; i < n; i++) {
        printf("%02x", p[i]);
    }
    printf("\n");
}

int main() {
    unsigned char buf[16];
    // getentropy()
    if (getentropy(buf, sizeof(buf)) == 0) {
        hex("getentropy", buf, sizeof(buf));
    }

    // /dev/urandom
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0 && read(fd, buf, sizeof(buf)) == sizeof(buf)) {
        hex("urandom", buf, sizeof(buf));
    }
    close(fd);

    // AT_RANDOM
    hex("AT_RANDOM", (unsigned char *)getauxval(AT_RANDOM), 16);

    // Memory layout
    int local;
    void *heap = malloc(16);
    void *map =
        mmap(nullptr, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    printf("code %p data %p heap %p mmap %p stack %p\n", (void *)main,
           (void *)&global, heap, map, (void *)&local);
    return 0;
}
