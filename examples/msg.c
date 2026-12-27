#include <libintl.h>
#include <locale.h>
#include <monetary.h>
#include <nl_types.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static void write_mo(const char *path, int n, const char *const *orig,
                     const size_t *olen, const char *const *trans,
                     const size_t *tlen) {
    FILE *f = fopen(path, "w");
    uint32_t head[7] = {0x950412de, 0, (uint32_t)n, 28, 28 + 8 * (uint32_t)n,
                        0,          0};
    fwrite(head, 4, 7, f);
    uint32_t at = 28 + 16 * (uint32_t)n;
    for (int t = 0; t < 2; t++) {
        for (int i = 0; i < n; i++) {
            uint32_t len = (uint32_t)(t ? tlen[i] : olen[i]);
            uint32_t e[2] = {len, at};
            fwrite(e, 4, 2, f);
            at += len + 1;
        }
    }
    for (int t = 0; t < 2; t++) {
        for (int i = 0; i < n; i++) {
            fwrite(t ? trans[i] : orig[i], 1, (t ? tlen[i] : olen[i]) + 1, f);
        }
    }
    fclose(f);
}

static void say() {
    printf("  %s\n", gettext("Hello, world"));
    for (int n = 1; n <= 2; n++) {
        printf("  ");
        printf(ngettext("%d file\n", "%d files\n", (unsigned long)n), n);
    }
}

int main() {
    mkdir("/tmp", 0777);
    mkdir("/tmp/loc", 0777);
    mkdir("/tmp/loc/ja", 0777);
    mkdir("/tmp/loc/ja/LC_MESSAGES", 0777);
    const char *orig[] = {"", "%d file\n\0%d files\n", "Hello, world"};
    size_t olen[] = {0, 18, 12};
    const char *trans[] = {("Content-Type: text/plain; charset=UTF-8\n"
                            "Plural-Forms: nplurals=1; plural=0;\n"),
                           "%d 個のファイル\n", "こんにちは、世界"};
    size_t tlen[] = {strlen(trans[0]), strlen(trans[1]), strlen(trans[2])};
    write_mo("/tmp/loc/ja/LC_MESSAGES/demo.mo", 3, orig, olen, trans, tlen);

    textdomain("demo");
    bindtextdomain("demo", "/tmp/loc");
    printf("C:\n");
    say();
    setlocale(LC_ALL, "ja_JP.UTF-8");
    printf("ja_JP.UTF-8:\n");
    say();

    FILE *f = fopen("/tmp/demo.cat", "w");
    uint32_t e[] = {1, 7, 0, 5};
    fwrite("orexcat", 1, 8, f);
    fwrite(&(uint32_t){1}, 4, 1, f);
    fwrite(e, 4, 4, f);
    fwrite("seven", 1, 6, f);
    fclose(f);
    nl_catd cat = catopen("/tmp/demo.cat", 0);
    printf("catgets 1/7: %s, 1/8: %s\n", catgets(cat, 1, 7, "?"),
           catgets(cat, 1, 8, "(none)"));
    catclose(cat);

    char buf[64];
    strfmon(buf, sizeof(buf), "[%n] [%#5n] [%(n] [%!=*12n]", 1234.5, 3.14159,
            -42.0, 7.0);
    printf("strfmon: %s\n", buf);
    return 0;
}
