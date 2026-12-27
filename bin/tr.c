#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wctype.h>

struct seq {
    unsigned char c[4096];
    size_t n;
    long star; // a [x*] with no count: where it goes, to fill string2 out
    unsigned char star_c;
};

static int escape(const char **s) {
    const char *p = *s;

    // Not a backslash
    if (*p != '\\' || !p[1]) {
        *s = p + 1;
        return (unsigned char)*p;
    }
    p++;

    // A backslash and octal digits
    if (*p >= '0' && *p <= '7') {
        int v = 0;
        for (int k = 0; k < 3 && *p >= '0' && *p <= '7'; k++) {
            v = v * 8 + (*p++ - '0');
        }
        *s = p;
        return v & 0xff;
    }

    // A backslash and a letter
    *s = p + 1;
    switch (*p) {
    case 'a':
        return '\a';
    case 'b':
        return '\b';
    case 'f':
        return '\f';
    case 'n':
        return '\n';
    case 'r':
        return '\r';
    case 't':
        return '\t';
    case 'v':
        return '\v';
    }
    return (unsigned char)*p;
}

static void add(struct seq *q, int c) {
    if (q->n == sizeof q->c) {
        errx(1, "string too long");
    }
    q->c[q->n++] = c;
}

static void parse(struct seq *q, const char *s, int second) {
    q->star = -1;
    while (*s) {
        // [:class:]
        if (s[0] == '[' && s[1] == ':') {
            const char *e = strstr(s + 2, ":]");
            if (e) {
                char name[16];
                snprintf(name, sizeof name, "%.*s", (int)(e - s - 2), s + 2);
                wctype_t t = wctype(name);
                if (!t) {
                    errx(1, "%s: no such class", name);
                }
                for (int c = 0; c < 128; c++) { // ASCII alone: past it, bytes
                                                // are parts of characters
                    if (iswctype(c, t)) {
                        add(q, c);
                    }
                }
                s = e + 2;
                continue;
            }
        }

        // [=c=]
        if (s[0] == '[' && s[1] == '=') {
            const char *p = s + 2;
            int c = escape(&p);
            if (p[0] == '=' && p[1] == ']') {
                add(q, c); // equivalence classes are the character alone here
                s = p + 2;
                continue;
            }
        }

        // [x*n] and [x*], in the second string
        if (s[0] == '[' && second) { // [x*n] or [x*]
            const char *p = s + 1;
            int c = escape(&p);
            if (*p == '*') {
                char *e;
                p++;
                long n = strtol(p, &e, *p == '0' ? 8 : 10);
                if (*e == ']') {
                    if (e == p || n == 0) {
                        q->star = q->n, q->star_c = c;
                    } else {
                        for (long i = 0; i < n; i++) {
                            add(q, c);
                        }
                    }
                    s = e + 1;
                    continue;
                }
            }
        }

        // A character, or a range
        int c = escape(&s);
        if (s[0] == '-' && s[1]) { // a range
            s++;
            int hi = escape(&s);
            if (hi < c) {
                errx(1, "range out of order");
            }
            for (int x = c; x <= hi; x++) {
                add(q, x);
            }
            continue;
        }
        add(q, c);
    }
}

int main(int argc, char **argv) {
    // Parse the options
    int comp = 0, del = 0, squeeze = 0, c;
    while ((c = getopt(argc, argv, "cCds")) != -1) {
        switch (c) {
        case 'c':
        case 'C':
            comp = 1;
            break;
        case 'd':
            del = 1;
            break;
        case 's':
            squeeze = 1;
            break;
        default:
            goto usage;
        }
    }
    int n = argc - optind;
    if (n < 1 || n > 2 || (del && !squeeze && n != 1) ||
        (del && squeeze && n != 2) || (!del && !squeeze && n != 2)) {
    usage:
        fputs("usage: tr [-c|-C] [-s] string1 string2\n"
              "       tr -s [-c|-C] string1\n"
              "       tr -d [-c|-C] string1\n"
              "       tr -ds [-c|-C] string1 string2\n",
              stderr);
        return 1;
    }

    // Read the strings; -c
    static struct seq s1, s2;
    parse(&s1, argv[optind], 0);
    if (n == 2) {
        parse(&s2, argv[optind + 1], 1);
    }
    if (comp) { // every byte not in string1, in order
        unsigned char in[256] = {0};
        for (size_t i = 0; i < s1.n; i++) {
            in[s1.c[i]] = 1;
        }
        s1.n = 0;
        for (int x = 0; x < 256; x++) {
            if (!in[x]) {
                add(&s1, x);
            }
        }
    }

    // Build the map
    unsigned char in1[256] = {0}, sq[256] = {0};
    int map[256];
    for (int x = 0; x < 256; x++) {
        map[x] = x;
    }
    for (size_t i = 0; i < s1.n; i++) {
        in1[s1.c[i]] = 1;
    }
    if (!del && n == 2) {
        // Make string2 as long as string1
        if (s2.star >= 0) { // [x*] takes up what string1 has more
            long fill = (long)s1.n - (long)s2.n;
            if (fill > 0) {
                memmove(s2.c + s2.star + fill, s2.c + s2.star,
                        s2.n - (size_t)s2.star);
                memset(s2.c + s2.star, s2.star_c, fill);
                s2.n += fill;
            }
        }
        if (!s2.n) {
            errx(1, "string2 is empty");
        }

        // Pair the bytes
        for (size_t i = 0; i < s1.n; i++) {
            if (comp ||
                map[s1.c[i]] == s1.c[i]) { // the first mapping of a byte stands
                map[s1.c[i]] = s2.c[i < s2.n ? i : s2.n - 1];
            }
        }
    }

    // Choose what -s squeezes
    const struct seq *sqs = n == 2 ? &s2 : &s1;
    for (size_t i = 0; squeeze && i < sqs->n; i++) {
        sq[sqs->c[i]] = 1;
    }

    // Translate each byte
    int last = -1;
    while ((c = getchar()) != EOF) {
        if (del && in1[c]) {
            continue;
        }
        if (!del) {
            c = map[c];
        }
        if (squeeze && sq[c] && c == last) {
            continue;
        }
        last = c;
        putchar(c);
    }
    if (ferror(stdin)) {
        err(1, "stdin");
    }
    return fflush(stdout) ? 1 : 0;
}
