#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    // Take the operands
    int i = 1;
    if (i < argc && !strcmp(argv[i], "--")) {
        i++;
    }
    if (argc - i < 1 || argc - i > 2) {
        fputs("usage: basename string [suffix]\n", stderr);
        return 1;
    }

    // Strip trailing slashes; all slashes is /
    char *s = argv[i];
    size_t n = strlen(s);
    while (n > 1 && s[n - 1] == '/') {
        n--;
    }
    if (n == 0) {
        puts("");
        return 0;
    }
    if (n == 1 && s[0] == '/') {
        puts("/");
        return 0;
    }
    s[n] = 0;

    // Take what follows the last slash; strip the suffix
    char *b = strrchr(s, '/');
    b = b ? b + 1 : s;
    if (argc - i == 2) {
        size_t bl = strlen(b), sl = strlen(argv[i + 1]);
        if (sl < bl && !strcmp(b + bl - sl, argv[i + 1])) {
            b[bl - sl] = 0;
        }
    }
    puts(b);
    return 0;
}
