#include <err.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char b64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static char uu(int v) { return v ? v + ' ' : '`'; }

int main(int argc, char **argv) {
    // Parse the options; open the input; find its mode
    int base64 = 0, c;
    while ((c = getopt(argc, argv, "m")) != -1) {
        if (c != 'm') {
            goto usage;
        }
        base64 = 1;
    }
    int n = argc - optind;
    if (n < 1 || n > 2) {
    usage:
        fputs("usage: uuencode [-m] [file] decode_pathname\n", stderr);
        return 1;
    }
    FILE *in = stdin;
    mode_t mode = 0666 & ~umask(0);
    if (n == 2) {
        struct stat st;
        if (!(in = fopen(argv[optind], "r")) || fstat(fileno(in), &st)) {
            err(1, "%s", argv[optind]);
        }
        mode = st.st_mode & 0777;
    }

    // Write begin, the lines, end
    printf("begin%s %03o %s\n", base64 ? "-base64" : "", mode, argv[argc - 1]);
    unsigned char buf[57];
    size_t k;
    while ((k = fread(buf, 1, base64 ? 57 : 45, in)) > 0) {
        if (!base64) {
            putchar(uu(k));
        }
        for (size_t i = 0; i < k; i += 3) {
            // Three bytes make 24 bits
            unsigned v = (unsigned)buf[i] << 16 |
                         (i + 1 < k ? (unsigned)buf[i + 1] << 8 : 0) |
                         (i + 2 < k ? buf[i + 2] : 0);
            int got = k - i < 3 ? k - i : 3;

            // Which are four characters of 6 bits
            for (int s = 18, j = 0; j < 4; s -= 6, j++) {
                if (base64) {
                    putchar(j <= got ? b64[v >> s & 63] : '=');
                } else {
                    putchar(uu(v >> s & 63));
                }
            }
        }
        putchar('\n');
    }
    if (ferror(in)) {
        err(1, "%s", n == 2 ? argv[optind] : "stdin");
    }
    puts(base64 ? "====" : "`\nend");
    return fflush(stdout) ? 1 : 0;
}
