#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    int i = 1;
    if (i < argc && !strcmp(argv[i], "--")) {
        i++;
    }
    if (argc - i != 1) {
        fputs("usage: dirname string\n", stderr);
        return 1;
    }
    char *s = argv[i];
    size_t n = strlen(s);
    if (!n) {
        puts(".");
        return 0;
    }
    while (n > 1 && s[n - 1] == '/') { // trailing slashes
        n--;
    }
    while (n > 0 && s[n - 1] != '/') { // the last component
        n--;
    }
    if (n == 0) {
        puts(".");
        return 0;
    }
    while (n > 1 && s[n - 1] == '/') { // the slashes before it
        n--;
    }
    printf("%.*s\n", (int)n, s);
    return 0;
}
