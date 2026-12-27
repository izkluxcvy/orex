#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wordexp.h>

extern char **environ;

int main() {
    // posix_spawnp
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/tmp/spawned",
                                     O_WRONLY | O_CREAT | O_TRUNC, 0644);
    char *argv[] = {"echo", "from posix_spawnp", nullptr};
    pid_t pid;
    int e = posix_spawnp(&pid, "echo", &fa, nullptr, argv, environ);
    int st;
    waitpid(pid, &st, 0);
    posix_spawn_file_actions_destroy(&fa);
    char *bad[] = {"nonesuch", nullptr};
    printf("spawned %d (error %d), exit %d; bad %d\n", (int)pid, e,
           WEXITSTATUS(st),
           posix_spawnp(&pid, "nonesuch", nullptr, nullptr, bad, environ));

    // system
    st = system("cat /tmp/spawned; exit 3");
    printf("system: exit %d\n", WEXITSTATUS(st));

    // popen
    FILE *p = popen("for f in a b c; do echo line $f; done", "r");
    char line[64];
    while (fgets(line, sizeof(line), p)) {
        printf("popen read: %s", line);
    }
    printf("pclose: %d\n", WEXITSTATUS(pclose(p)));

    // wordexp
    wordexp_t we;
    setenv("WHO", "orex user", 1);
    if (wordexp("\"$WHO\" $((6*7)) /etc/p* 'a b'", &we, 0) == 0) {
        for (size_t i = 0; i < we.we_wordc; i++) {
            printf("word %zu: [%s]\n", i, we.we_wordv[i]);
        }
        wordfree(&we);
    }
    printf("with a command: %d (WRDE_CMDSUB is %d)\n",
           wordexp("$(date)", &we, WRDE_NOCMD), WRDE_CMDSUB);
}
