#include <fnmatch.h>
#include <glob.h>
#include <locale.h>
#include <regex.h>
#include <stdio.h>

static void try(const char *pattern, int flags, const char *s) {
    regex_t re;
    regmatch_t m[4];
    int err = regcomp(&re, pattern, flags);
    if (err) {
        char msg[64];
        regerror(err, &re, msg, sizeof(msg));
        printf("%-22s: %s\n", pattern, msg);
        return;
    }
    printf("%-22s: %-14s", pattern, s);
    if (regexec(&re, s, 4, m, 0) != 0) {
        printf(" no match\n");
    } else {
        for (size_t i = 0; i <= re.re_nsub && i < 4; i++) {
            if (m[i].rm_so < 0) {
                printf(" \\%zu:-", i);
            } else {
                printf(" \\%zu:\"%.*s\"", i, (int)(m[i].rm_eo - m[i].rm_so),
                       s + m[i].rm_so);
            }
        }
        printf("\n");
    }
    regfree(&re);
}

int main() {
    setlocale(LC_ALL, "C.UTF-8");
    try("a\\(b*\\)c", 0, "xabbbcy");
    try("(a|ab)(c|bcd)", REG_EXTENDED, "abcd");
    try("x*", REG_EXTENDED, "abc");
    try("([a-z]+)@([a-z]+)", REG_EXTENDED, "mail me@orex now");
    try("\\(.\\)\\1", 0, "abccd");
    try("[[:alpha:]]+", REG_EXTENDED, "123日本語abc!");
    try("HELLO", REG_EXTENDED | REG_ICASE, "say hello");
    try("a{2,3}", REG_EXTENDED, "caaaat");
    try("(unclosed", REG_EXTENDED, "");

    printf("fnmatch *.c main.c: %d, */x a/b/x with FNM_PATHNAME: %d\n",
           fnmatch("*.c", "main.c", 0), fnmatch("*/x", "a/b/x", FNM_PATHNAME));
    glob_t g;
    if (glob("/etc/[gp]*", 0, nullptr, &g) == 0) {
        printf("/etc/[gp]*:");
        for (size_t i = 0; i < g.gl_pathc; i++) {
            printf(" %s", g.gl_pathv[i]);
        }
        printf("\n");
        globfree(&g);
    }
    return 0;
}
