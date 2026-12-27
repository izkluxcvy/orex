#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char *argv[]) {
    const char *pass = argc > 1 ? argv[1] : "secret";
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    char hash[128];
    strcpy(hash, crypt(pass, "$6$orexsalt$"));
    clock_gettime(CLOCK_MONOTONIC, &t1);
    printf("SHA-512: %s\n", hash);
    printf("5000 rounds took %ld ms\n",
           (t1.tv_sec - t0.tv_sec) * 1000 +
               (t1.tv_nsec - t0.tv_nsec) / 1000000);
    const char *guesses[] = {"Secret", pass};
    for (int i = 0; i < 2; i++) {
        printf("%-8s %s\n", guesses[i],
               strcmp(crypt(guesses[i], hash), hash) ? "wrong" : "right");
    }
    return 0;
}
