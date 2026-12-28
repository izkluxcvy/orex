#include <err.h>
#include <errno.h>
#include <iconv.h>
#include <langinfo.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *names[] = {
    "UTF-8",       "UTF-16",   "UTF-16LE", "UTF-16BE",  "UTF-32",
    "UTF-32LE",    "UTF-32BE", "UCS-2",    "UCS-2LE",   "UCS-4",
    "UCS-4LE",     "WCHAR_T",  "ASCII",    "US-ASCII",  "ISO-8859-1",
    "ISO-8859-15", "CP1252",   "EUC-JP",   "SHIFT_JIS", "ISO-2022-JP"};

static int status;
static bool omit, silent;
static size_t unit =
    1; // the bytes that every character of the source is a multiple of

static size_t unit_of(const char *code) {
    return strstr(code, "32") || strstr(code, "UCS-4") || strstr(code, "WCHAR")
               ? 4
           : strstr(code, "UTF-16") || strstr(code, "UCS-2") ? 2
                                                             : 1;
}

static void convert(iconv_t cd, FILE *f, const char *name) {
    char in[8192], out[32768];
    size_t have = 0;
    long base = 0; // where in is in the file
    for (;;) {
        // Read more after what is left
        size_t n = fread(in + have, 1, sizeof in - have, f);
        bool eof = n == 0;
        have += n;

        // Convert
        char *ip = in, *op = out;
        size_t il = have, ol = sizeof out;
        while (il) {
            size_t r = iconv(cd, &ip, &il, &op, &ol);
            if (r != (size_t)-1) {
                status |= r > 0; // -c left some out
                break;
            }

            // The output is full: write it out
            if (errno == E2BIG) {
                fwrite(out, 1, op - out, stdout);
                op = out, ol = sizeof out;
                continue;
            }

            // A character cut by the buffer
            if (errno == EINVAL && !eof) {
                break;
            }

            // -c: leave out what is no character
            if (omit) {
                size_t skip = il < unit ? il : unit;
                ip += skip, il -= skip;
                status = 1;
                continue;
            }

            // Any other error
            if (!silent) {
                warnx("%s: cannot convert at byte %ld", name, base + (ip - in));
            }
            fwrite(out, 1, op - out, stdout);
            status = 1;
            return;
        }

        // Write it; keep what is left
        fwrite(out, 1, op - out, stdout);
        base += ip - in;
        memmove(in, ip, il);
        have = il;
        if (eof) {
            break;
        }
    }
    if (ferror(f)) {
        warn("%s", name);
        status = 1;
    }

    // Go back to the initial state
    char *op = out;
    size_t ol = sizeof out;
    iconv(cd, nullptr, nullptr, &op,
          &ol); // any shift back to the initial state
    fwrite(out, 1, op - out, stdout);
}

int main(int argc, char **argv) {
    // Parse the options
    setlocale(LC_ALL, "");
    const char *from = nullptr, *to = nullptr;
    bool list = false;
    int c;
    while ((c = getopt(argc, argv, "csf:t:l")) != -1) {
        switch (c) {
        case 'c':
            omit = true;
            break;
        case 's':
            silent = true;
            break;
        case 'f':
            from = optarg;
            break;
        case 't':
            to = optarg;
            break;
        case 'l':
            list = true;
            break;
        default:
            fputs(
                "usage: iconv [-cs] -f from -t to [file...]\n       iconv -l\n",
                stderr);
            return 1;
        }
    }

    // -l lists; else make the converter
    if (list) {
        for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
            puts(names[i]);
        }
        return 0;
    }
    const char *here = nl_langinfo(CODESET); // either left out: the locale's
    from = from ? from : here, to = to ? to : here;
    char target[128];
    snprintf(target, sizeof target, "%s%s", to, omit ? "//IGNORE" : "");
    iconv_t cd = iconv_open(target, from);
    if (cd == (iconv_t)-1) {
        err(1, "%s to %s", from, to);
    }
    unit = unit_of(from);

    // Convert each file
    for (int i = optind; i < argc || i == optind; i++) {
        const char *name = i < argc ? argv[i] : "-";
        FILE *f = strcmp(name, "-") ? fopen(name, "r") : stdin;
        if (!f) {
            warn("%s", name);
            status = 1;
            continue;
        }
        convert(cd, f, name);
        if (f != stdin) {
            fclose(f);
        }
    }
    return fflush(stdout) ? 1 : status;
}
