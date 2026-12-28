#include <err.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { STR, NUM, LIST };

struct kw {
    const char *name;
    int cat, kind;
    nl_item item; // or, for localeconv's, its index below
    int count;    // LIST: how many items from item on
};

#define LC(n) (1000 + (n))
static const struct kw kws[] = {
    {"decimal_point", LC_NUMERIC, STR, RADIXCHAR, 0},
    {"thousands_sep", LC_NUMERIC, STR, THOUSEP, 0},
    {"grouping", LC_NUMERIC, NUM, LC(0), 0},
    {"int_curr_symbol", LC_MONETARY, STR, LC(1), 0},
    {"currency_symbol", LC_MONETARY, STR, LC(2), 0},
    {"mon_decimal_point", LC_MONETARY, STR, LC(3), 0},
    {"mon_thousands_sep", LC_MONETARY, STR, LC(4), 0},
    {"mon_grouping", LC_MONETARY, NUM, LC(5), 0},
    {"positive_sign", LC_MONETARY, STR, LC(6), 0},
    {"negative_sign", LC_MONETARY, STR, LC(7), 0},
    {"int_frac_digits", LC_MONETARY, NUM, LC(8), 0},
    {"frac_digits", LC_MONETARY, NUM, LC(9), 0},
    {"p_cs_precedes", LC_MONETARY, NUM, LC(10), 0},
    {"p_sep_by_space", LC_MONETARY, NUM, LC(11), 0},
    {"n_cs_precedes", LC_MONETARY, NUM, LC(12), 0},
    {"n_sep_by_space", LC_MONETARY, NUM, LC(13), 0},
    {"p_sign_posn", LC_MONETARY, NUM, LC(14), 0},
    {"n_sign_posn", LC_MONETARY, NUM, LC(15), 0},
    {"int_p_cs_precedes", LC_MONETARY, NUM, LC(16), 0},
    {"int_p_sep_by_space", LC_MONETARY, NUM, LC(17), 0},
    {"int_n_cs_precedes", LC_MONETARY, NUM, LC(18), 0},
    {"int_n_sep_by_space", LC_MONETARY, NUM, LC(19), 0},
    {"int_p_sign_posn", LC_MONETARY, NUM, LC(20), 0},
    {"int_n_sign_posn", LC_MONETARY, NUM, LC(21), 0},
    {"crncystr", LC_MONETARY, STR, CRNCYSTR, 0},
    {"abday", LC_TIME, LIST, ABDAY_1, 7},
    {"day", LC_TIME, LIST, DAY_1, 7},
    {"abmon", LC_TIME, LIST, ABMON_1, 12},
    {"mon", LC_TIME, LIST, MON_1, 12},
    {"d_t_fmt", LC_TIME, STR, D_T_FMT, 0},
    {"d_fmt", LC_TIME, STR, D_FMT, 0},
    {"t_fmt", LC_TIME, STR, T_FMT, 0},
    {"am_pm", LC_TIME, LIST, AM_STR, 2},
    {"t_fmt_ampm", LC_TIME, STR, T_FMT_AMPM, 0},
    {"era", LC_TIME, STR, ERA, 0},
    {"era_d_fmt", LC_TIME, STR, ERA_D_FMT, 0},
    {"alt_digits", LC_TIME, STR, ALT_DIGITS, 0},
    {"era_d_t_fmt", LC_TIME, STR, ERA_D_T_FMT, 0},
    {"era_t_fmt", LC_TIME, STR, ERA_T_FMT, 0},
    {"yesexpr", LC_MESSAGES, STR, YESEXPR, 0},
    {"noexpr", LC_MESSAGES, STR, NOEXPR, 0},
    {"charmap", LC_CTYPE, STR, CODESET, 0},
};

static const struct {
    const char *name;
    int cat;
} cats[] = {{"LC_CTYPE", LC_CTYPE},       {"LC_COLLATE", LC_COLLATE},
            {"LC_TIME", LC_TIME},         {"LC_NUMERIC", LC_NUMERIC},
            {"LC_MONETARY", LC_MONETARY}, {"LC_MESSAGES", LC_MESSAGES}};

static const char *lconv_str(int i) {
    struct lconv *l = localeconv();
    const char *v[] = {l->grouping,          l->int_curr_symbol,
                       l->currency_symbol,   l->mon_decimal_point,
                       l->mon_thousands_sep, l->mon_grouping,
                       l->positive_sign,     l->negative_sign};
    return i < 8 ? v[i] : "";
}

static int lconv_num(int i) {
    struct lconv *l = localeconv();
    char v[] = {
        l->int_frac_digits,    l->frac_digits,       l->p_cs_precedes,
        l->p_sep_by_space,     l->n_cs_precedes,     l->n_sep_by_space,
        l->p_sign_posn,        l->n_sign_posn,       l->int_p_cs_precedes,
        l->int_p_sep_by_space, l->int_n_cs_precedes, l->int_n_sep_by_space,
        l->int_p_sign_posn,    l->int_n_sign_posn};
    return v[i - 8] == CHAR_MAX ? -1 : v[i - 8];
}

static void quoted(const char *s) {
    putchar('"');
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') {
            putchar('\\');
        }
        putchar(*s);
    }
    putchar('"');
}

static void grouping(const char *g) {
    if (!*g) {
        fputs("-1", stdout);
        return;
    }
    for (const char *p = g; *p; p++) {
        printf("%s%d", p == g ? "" : ";", *p == CHAR_MAX ? -1 : *p);
    }
}

static void show(const struct kw *k, bool keyword) {
    if (keyword) {
        printf("%s=", k->name);
    }
    if (k->kind ==
        LIST) { // as glibc has it: one string, the items joined by ';'
        char joined[1024] = "";
        for (int i = 0; i < k->count; i++) {
            size_t len = strlen(joined);
            snprintf(joined + len, sizeof joined - len, "%s%s", i ? ";" : "",
                     nl_langinfo(k->item + i));
        }
        keyword ? quoted(joined) : (void)fputs(joined, stdout);
    } else if (k->kind == NUM) {
        int i = k->item - 1000;
        if (i == 0 || i == 5) {
            grouping(lconv_str(i));
        } else {
            printf("%d", lconv_num(i));
        }
    } else if (k->item >= 1000) {
        const char *v = lconv_str(k->item - 1000);
        keyword ? quoted(v) : (void)fputs(v, stdout);
    } else {
        const char *v = nl_langinfo(k->item);
        keyword ? quoted(v) : (void)fputs(v, stdout);
    }
    putchar('\n');
}

int main(int argc, char **argv) {
    // Parse the options
    setlocale(LC_ALL, "");
    bool all = false, maps = false, cat_names = false, keywords = false;
    int c;
    while ((c = getopt(argc, argv, "amck")) != -1) {
        switch (c) {
        case 'a':
            all = true;
            break;
        case 'm':
            maps = true;
            break;
        case 'c':
            cat_names = true;
            break;
        case 'k':
            keywords = true;
            break;
        default:
            fputs("usage: locale [-a|-m]\n       locale [-ck] name...\n",
                  stderr);
            return 1;
        }
    }

    // -a and -m
    if (all) {
        puts("C"), puts("POSIX"), puts("C.UTF-8");
        return 0;
    }
    if (maps) {
        puts("ANSI_X3.4-1968"), puts("UTF-8");
        return 0;
    }

    // No names: print the settings
    if (optind == argc) {
        const char *lang = getenv("LANG"), *lc_all = getenv("LC_ALL");
        printf("LANG=%s\n", lang ? lang : "");
        for (size_t i = 0; i < sizeof cats / sizeof *cats; i++) {
            const char *set = getenv(cats[i].name);
            const char *v = setlocale(cats[i].cat, nullptr);
            if (set && *set && !(lc_all && *lc_all)) {
                printf("%s=%s\n", cats[i].name, v);
            } else {
                printf("%s=\"%s\"\n", cats[i].name, v); // implied, so quoted
            }
        }
        printf("LC_ALL=%s\n", lc_all ? lc_all : "");
        return 0;
    }

    // Print each name: a category or a keyword
    int status = 0;
    for (int i = optind; i < argc; i++) {
        bool found = false;
        for (size_t k = 0; k < sizeof cats / sizeof *cats;
             k++) { // a category: all its keywords
            if (strcmp(argv[i], cats[k].name)) {
                continue;
            }
            found = true;
            if (cat_names) {
                puts(cats[k].name);
            }
            for (size_t j = 0; j < sizeof kws / sizeof *kws; j++) {
                if (kws[j].cat == cats[k].cat) {
                    show(&kws[j], keywords);
                }
            }
        }
        for (size_t j = 0; !found && j < sizeof kws / sizeof *kws; j++) {
            if (strcmp(argv[i], kws[j].name)) {
                continue;
            }
            found = true;
            if (cat_names) {
                for (size_t k = 0; k < sizeof cats / sizeof *cats; k++) {
                    if (cats[k].cat == kws[j].cat) {
                        puts(cats[k].name);
                    }
                }
            }
            show(&kws[j], keywords);
        }
        if (!found) {
            warnx("%s: no such keyword or category", argv[i]);
            status = 1;
        }
    }
    return status;
}
