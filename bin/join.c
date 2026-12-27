#include <err.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct line {
    char *text;
    size_t size; // text's room, for getline
    char **f;    // the fields, in text
    size_t nf, cap;
};

static int tab = -1; // -t's character, or blanks
static const char *empty = "";
static int unpaired[3], only[3], jf[3] = {0, 1, 1};
static struct {
    int file, field; // file 0: the join field
} *olist;
static size_t no;

static void add_field(struct line *l, char *p) {
    if (l->nf == l->cap) {
        l->f = realloc(l->f, (l->cap = l->cap ? 2 * l->cap : 8) * sizeof *l->f);
        if (!l->f) {
            err(1, NULL);
        }
    }
    l->f[l->nf++] = p;
}

static void split(struct line *l) {
    char *p = l->text;
    l->nf = 0;

    // Without -t: split at blanks
    if (tab < 0) {
        for (;;) {
            while (*p == ' ' || *p == '\t') {
                p++;
            }
            if (!*p) {
                break;
            }
            add_field(l, p);
            while (*p && *p != ' ' && *p != '\t') {
                p++;
            }
            if (*p) {
                *p++ = 0;
            }
        }
        return;
    }

    // With -t: each delimiter ends a field
    for (;;) {
        add_field(l, p);
        char *e = strchr(p, tab);
        if (!e) {
            break;
        }
        *e = 0, p = e + 1;
    }
}

static int readline(FILE *f, struct line *l) {
    ssize_t n = getline(&l->text, &l->size, f);
    if (n < 0) {
        if (ferror(f)) {
            err(1, "read");
        }
        return 0;
    }
    if (n > 0 && l->text[n - 1] == '\n') {
        l->text[n - 1] = 0;
    }
    split(l);
    return 1;
}

static const char *field(const struct line *l, int k) {
    return l && k >= 0 && (size_t)k < l->nf ? l->f[k] : NULL;
}

static const char *keyof(const struct line *l, int file) {
    const char *k = field(l, jf[file] - 1);
    return k ? k : "";
}

static void sep(int *first) {
    if (!*first) {
        putchar(tab >= 0 ? tab : ' ');
    }
    *first = 0;
}

static void emit(const struct line *a, const struct line *b) {
    int first = 1;

    // -o: print the fields asked for
    if (olist) {
        for (size_t i = 0; i < no; i++) {
            const char *s;
            if (olist[i].file == 0) {
                s = a ? field(a, jf[1] - 1) : field(b, jf[2] - 1);
            } else {
                s = field(olist[i].file == 1 ? a : b, olist[i].field - 1);
            }
            sep(&first);
            fputs(s && *s ? s : empty, stdout);
        }
        putchar('\n');
        return;
    }

    // Otherwise print the key, then the other fields
    const struct line *k = a ? a : b;
    int kf = a ? jf[1] : jf[2];
    sep(&first);
    fputs(field(k, kf - 1) ? field(k, kf - 1) : "", stdout);
    for (int file = 1; file <= 2; file++) {
        const struct line *l = file == 1 ? a : b;
        for (size_t i = 0; l && i < l->nf; i++) {
            if ((int)i != jf[file] - 1) {
                sep(&first);
                fputs(l->f[i], stdout);
            }
        }
    }
    putchar('\n');
}

static void parse_olist(char *s) {
    for (char *t = strtok(s, ", \t"); t; t = strtok(NULL, ", \t")) {
        olist = realloc(olist, (no + 1) * sizeof *olist);
        if (!olist) {
            err(1, NULL);
        }
        if (!strcmp(t, "0")) {
            olist[no].file = 0, olist[no].field = 0;
        } else if ((t[0] == '1' || t[0] == '2') && t[1] == '.' &&
                   atoi(t + 2) > 0) {
            olist[no].file = t[0] - '0', olist[no].field = atoi(t + 2);
        } else {
            errx(1, "%s: bad -o list", t);
        }
        no++;
    }
}

static FILE *open_file(const char *name) {
    FILE *f = strcmp(name, "-") ? fopen(name, "r") : stdin;
    if (!f) {
        err(1, "%s", name);
    }
    return f;
}

int main(int argc, char **argv) {
    // Parse the options
    setlocale(LC_ALL, "");
    int c;
    while ((c = getopt(argc, argv, "a:e:o:t:v:1:2:")) != -1) {
        switch (c) {
        case 'a':
        case 'v':
            if (strcmp(optarg, "1") && strcmp(optarg, "2")) {
                errx(1, "%s: file number is 1 or 2", optarg);
            }
            (c == 'a' ? unpaired : only)[atoi(optarg)] = 1;
            break;
        case 'e':
            empty = optarg;
            break;
        case 'o':
            parse_olist(optarg);
            break;
        case 't':
            if (strlen(optarg) != 1) {
                errx(1, "-t takes one character");
            }
            tab = (unsigned char)optarg[0];
            break;
        case '1':
        case '2':
            jf[c - '0'] = atoi(optarg);
            if (jf[c - '0'] < 1) {
                errx(1, "%s: bad field", optarg);
            }
            break;
        default:
            goto usage;
        }
    }
    if (argc - optind != 2) {
    usage:
        fputs("usage: join [-a n] [-e s] [-o list] [-t c] [-v n] [-1 f] [-2 f] "
              "file1 file2\n",
              stderr);
        return 1;
    }

    // Merge on the key
    FILE *fa = open_file(argv[optind]), *fb = open_file(argv[optind + 1]);
    struct line la = {0}, lb = {0};
    struct line *run = NULL; // lines of file2 with one key
    size_t nrun = 0, caprun = 0;
    int ha = readline(fa, &la), hb = readline(fb, &lb);
    while (ha || hb) {
        int cmp = !ha ? 1 : !hb ? -1 : strcoll(keyof(&la, 1), keyof(&lb, 2));

        // A line without a partner
        if (cmp < 0) {
            if (unpaired[1] || only[1]) {
                emit(&la, NULL);
            }
            ha = readline(fa, &la);
            continue;
        }
        if (cmp > 0) {
            if (unpaired[2] || only[2]) {
                emit(NULL, &lb);
            }
            hb = readline(fb, &lb);
            continue;
        }

        // Gather the lines of file2 with this key
        nrun = 0;
        do {
            if (nrun == caprun) {
                run = realloc(run,
                              (caprun = caprun ? 2 * caprun : 4) * sizeof *run);
                if (!run) {
                    err(1, NULL);
                }
            }
            run[nrun++] =
                lb; // the line moves there; the next gets memory of its own
            lb = (struct line){0};
            hb = readline(fb, &lb);
        } while (hb && !strcoll(keyof(&lb, 2), keyof(&run[0], 2)));

        // Pair each line of file1 with all of them
        while (ha && !strcoll(keyof(&la, 1), keyof(&run[0], 2))) {
            for (size_t i = 0; i < nrun && !only[1] && !only[2]; i++) {
                emit(&la, &run[i]);
            }
            ha = readline(fa, &la);
        }
        for (size_t i = 0; i < nrun; i++) {
            free(run[i].text), free(run[i].f);
        }
    }
    return fflush(stdout) ? 1 : 0;
}
