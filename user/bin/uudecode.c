#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static ssize_t readline(FILE *f, char **line, size_t *cap) {
    ssize_t n = getline(line, cap, f);
    while (n > 0 && ((*line)[n - 1] == '\n' || (*line)[n - 1] == '\r')) {
        (*line)[--n] = 0;
    }
    return n; // -1 at the end
}

static int b64val(int c) {
    const char *t =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const char *p = c ? strchr(t, c) : NULL;
    return p ? (int)(p - t) : -1;
}

int main(int argc, char **argv) {
    // Parse the options; open the input
    const char *outname = NULL;
    int c;
    while ((c = getopt(argc, argv, "o:")) != -1) {
        if (c != 'o') {
            goto usage;
        }
        outname = optarg;
    }
    if (argc - optind > 1) {
    usage:
        fputs("usage: uudecode [-o outfile] [file]\n", stderr);
        return 1;
    }
    FILE *in = argc > optind && strcmp(argv[optind], "-")
                   ? fopen(argv[optind], "r")
                   : stdin;
    if (!in) {
        err(1, "%s", argv[optind]);
    }

    // Read the begin line
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    unsigned mode;
    char name[4096];
    int base64 = -1;
    while ((n = readline(in, &line, &cap)) >= 0) {
        if (sscanf(line, "begin-base64 %o %4095[^\n]", &mode, name) == 2) {
            base64 = 1;
            break;
        }
        if (sscanf(line, "begin %o %4095[^\n]", &mode, name) == 2) {
            base64 = 0;
            break;
        }
    }
    if (base64 < 0) {
        errx(1, "no begin line");
    }

    // Open the output; decode the lines
    const char *path = outname ? outname : name;
    FILE *out =
        !strcmp(path, "/dev/stdout") || !strcmp(path, "-") ? stdout : NULL;
    if (!out) {
        int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode & 0777);
        if (fd < 0 || !(out = fdopen(fd, "w"))) {
            err(1, "%s", path);
        }
        if (fchmod(fd,
                   mode & 0777)) { // as the header has it, whatever the umask
            warn("%s", path);
        }
    }
    unsigned v = 0; // base64: the bits not yet written
    int bits = 0;   // and how many there are
    while ((n = readline(in, &line, &cap)) >= 0 &&
           strcmp(line, base64 ? "====" : "end")) {
        // base64: gather bits, write each 8
        if (base64) {
            for (char *p = line; *p && *p != '='; p++) {
                int d = b64val((unsigned char)*p);
                if (d < 0) {
                    errx(1, "bad character in base64 data");
                }
                v = v << 6 | (unsigned)d, bits += 6;
                if (bits >= 8) {
                    bits -= 8;
                    putc(v >> bits & 0xff, out);
                }
            }
            continue;
        }

        // Historical: the line's length, then four characters to three bytes
        int len = n ? (line[0] - ' ') & 63 : 0;
        for (int i = 1; len > 0; i += 4) {
            int q[4];
            for (int j = 0; j < 4; j++) {
                q[j] = i + j < n ? (line[i + j] - ' ') & 63 : 0;
            }
            v = q[0] << 18 | q[1] << 12 | q[2] << 6 | q[3];
            for (int j = 0; j < 3 && len > 0; j++, len--) {
                putc(v >> (16 - 8 * j) & 0xff, out);
            }
        }
    }
    if (n < 0) {
        errx(1, "no end line");
    }
    if (ferror(out) | fclose(out)) {
        err(1, "%s", path);
    }
    return 0;
}
