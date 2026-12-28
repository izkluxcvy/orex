#include <pty.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char **argv) {
    // Start a shell on a pty
    int m;
    char name[64];
    pid_t pid = forkpty(&m, name, NULL, NULL);
    if (pid < 0) {
        perror("forkpty");
        return 1;
    }
    if (pid == 0) {
        execl("/bin/sh", "sh", "-i", (char *)NULL);
        _exit(127);
    }

    // Type into it; show what comes back
    printf("the shell %d is on %s\n", pid, name);
    const char *typed =
        argc > 1 ? argv[1]
                 : "tty; ps -o pid,tty,args\nstty -echo; echo quiet\nexit\n";
    write(m, typed, strlen(typed));
    char buf[512];
    ssize_t n;
    while ((n = read(m, buf, sizeof buf)) > 0) { // EIO once the shell is gone
        fwrite(buf, 1, n, stdout);
    }

    // Wait for its end
    int st;
    waitpid(pid, &st, 0);
    printf("[shell ended, status %d]\n", WEXITSTATUS(st));
    return 0;
}
