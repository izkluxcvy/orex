#include <errno.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <stdio_impl.h>

FILE *popen(const char *cmd, const char *mode) {
    // Check mode
    bool reading = *mode == 'r';
    if ((*mode != 'r' && *mode != 'w') || (mode[1] && mode[1] != 'e')) {
        errno = EINVAL;
        return nullptr;
    }

    // Make pipe
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0) {
        return nullptr;
    }

    // Run command
    int mine = reading ? p[0] : p[1];
    int theirs = reading ? p[1] : p[0];
    pid_t pid = fork();
    if (pid == 0) {
        int to = reading ? STDOUT_FILENO : STDIN_FILENO;
        if (theirs == to) {
            fcntl(to, F_SETFD, 0);
        } else {
            dup2(theirs, to);
        }
        execl("/bin/sh", "sh", "-c", cmd, (char *)nullptr);
        _exit(127);
    }

    // Wrap our end in FILE
    close(theirs);
    FILE *f = pid > 0 ? fdopen(mine, reading ? "r" : "w") : nullptr;
    if (!f) {
        int saved = errno;
        close(mine);
        if (pid > 0) {
            waitpid(pid, nullptr, 0);
        }
        errno = saved;
        return nullptr;
    }
    f->pipe_pid = pid;
    return f;
}

int pclose(FILE *f) {
    pid_t pid = f->pipe_pid;
    if (pid <= 0) {
        errno = ECHILD;
        return -1;
    }
    fclose(f);

    int status;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    return status;
}
