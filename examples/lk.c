#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>

static int lock(int fd, int cmd, int type, off_t start, off_t len) {
    struct flock fl = {
        .l_type = type, .l_whence = SEEK_SET, .l_start = start, .l_len = len};
    return fcntl(fd, cmd, &fl);
}

int main() {
    int fd = open("/tmp.lock", O_RDWR | O_CREAT | O_TRUNC, 0644);
    lock(fd, F_SETLK, F_WRLCK, 0, 10);
    pid_t pid = fork();
    if (pid == 0) {
        int r = lock(fd, F_SETLK, F_WRLCK, 5, 1);
        printf("child: byte 5 at once: %s\n", r ? strerror(errno) : "locked");
        struct flock who = {
            .l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 5, .l_len = 1};
        fcntl(fd, F_GETLK, &who);
        printf("child: it is held by pid %d, bytes %ld-%ld\n", who.l_pid,
               (long)who.l_start, (long)(who.l_start + who.l_len - 1));

        lock(fd, F_SETLKW, F_WRLCK, 5, 1);
        printf("child: byte 5 after waiting: locked\n");

        lock(fd, F_SETLK, F_WRLCK, 20, 1); // B
        sleep(1);
        r = lock(fd, F_SETLKW, F_WRLCK, 0, 1); // A
        printf("child: byte 0 while the parent waits on me: %s\n",
               r ? strerror(errno) : "locked");
        _exit(0);
    }

    sleep(1);
    printf("parent: unlocking 0-9\n");
    lock(fd, F_SETLK, F_UNLCK, 0, 10);

    lock(fd, F_SETLK, F_WRLCK, 0, 1); // A
    sleep(1);
    lock(fd, F_SETLKW, F_WRLCK, 20, 1);
    printf("parent: byte 20 once the child is gone\n");
    waitpid(pid, nullptr, 0);
    close(fd);

    int a = open("/tmp.lock", O_RDWR);
    int b = open("/tmp.lock", O_RDWR);
    flock(a, LOCK_EX);
    int r = flock(b, LOCK_EX | LOCK_NB);
    printf("flock through a second open: %s\n", r ? strerror(errno) : "locked");
    unlink("/tmp.lock");
    return 0;
}
