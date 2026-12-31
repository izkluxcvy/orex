#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void try_family(const char *name, int family) {
    int sock = socket(family, SOCK_STREAM, 0);
    if (sock < 0) {
        printf("socket(%s): %s\n", name, strerror(errno));
        return;
    }
    printf("socket(%s): descriptor %d\n", name, sock);
    close(sock);
}

static void try_listen(const char *name, int fd) {
    if (listen(fd, 1) < 0) {
        printf("listen(%s): %s\n", name, strerror(errno));
    }
}

int main() {
    try_family("AF_UNIX", AF_UNIX);
    try_family("AF_INET", AF_INET);
    try_listen("standard input", STDIN_FILENO);
    try_listen("99", 99);
    return 0;
}
