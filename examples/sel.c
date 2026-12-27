#include <poll.h>
#include <stdio.h>
#include <sys/select.h>
#include <unistd.h>

int main() {
    int p[2];
    pipe(p);
    if (fork() == 0) {
        close(p[0]);
        sleep(1);
        write(p[1], "from child\n", 11);
        sleep(2);
        _exit(0);
    }
    close(p[1]);
    struct pollfd fds[2] = {{.fd = 0, .events = POLLIN},
                            {.fd = p[0], .events = POLLIN}};
    while (1) {
        int n = poll(fds, 2, 1500);
        if (n == 0) {
            printf("1.5s timeout\n");
            continue;
        }
        char buf[64];
        ssize_t k;
        if (fds[0].revents & POLLIN) {
            k = read(0, buf, sizeof(buf));
            printf("stdin: %.*s", (int)k, buf);
        }
        if (fds[1].revents & POLLIN) {
            k = read(p[0], buf, sizeof(buf));
            printf("pipe: %.*s", (int)k, buf);
        } else if (fds[1].revents & POLLHUP) {
            printf("pipe closed\n");
            break;
        }
    }
    struct timeval tv = {0, 250000};
    int r = select(0, nullptr, nullptr, nullptr, &tv);
    printf("select with no fds: %d\n", r);
    return 0;
}
