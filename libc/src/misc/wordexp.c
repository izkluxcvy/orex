#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wordexp.h>

static int check(const char *s, int flags) {
    char quote = 0;
    for (; *s; s++) {
        // Inside '...'
        if (quote == '\'') {
            quote = *s == '\'' ? 0 : quote;
            continue;
        }

        // Backslash and quotes
        if (*s == '\\') {
            if (s[1]) {
                s++;
            }
            continue;
        }
        if (*s == '"') {
            quote = quote ? 0 : '"';
            continue;
        }
        if (*s == '\'' && !quote) {
            quote = '\'';
            continue;
        }

        // Skip $(), ${} and ``
        if (*s == '`' || (*s == '$' && (s[1] == '(' || s[1] == '{'))) {
            bool arith = *s == '$' && s[1] == '(' && s[2] == '(';
            if ((flags & WRDE_NOCMD) &&
                (*s == '`' || (s[1] == '(' && !arith))) {
                return WRDE_CMDSUB;
            }
            if (*s == '`') {
                for (s++; *s && *s != '`'; s++) {
                    if (*s == '\\' && s[1]) {
                        s++;
                    }
                }
                if (!*s) {
                    return WRDE_SYNTAX;
                }
                continue;
            }
            char open = s[1];
            char close = open == '(' ? ')' : '}';
            int depth = 0;
            for (s++; *s; s++) {
                if (*s == '\\' && s[1]) {
                    s++;
                } else if (*s == open) {
                    depth++;
                } else if (*s == close && !--depth) {
                    break;
                }
            }
            if (!*s) {
                return WRDE_SYNTAX;
            }
            continue;
        }

        // Special characters
        if (!quote && strchr("|&;<>(){}\n", *s)) {
            return WRDE_BADCHAR;
        }
    }
    return quote ? WRDE_SYNTAX : 0;
}

static int run(const char *words, int flags, bool undef, char **out,
               size_t *len) {
    static const char script[] = "eval \"printf %s\\\\\\\\0 '' $1\"";
    static const char undef_first[] =
        "set -u; eval \"printf %s\\\\\\\\0 '' $1\"";

    // Run sh, stdout to pipe
    int p[2];
    if (pipe2(p, O_CLOEXEC) < 0) {
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(p[0]);
        close(p[1]);
        return -1;
    }
    if (pid == 0) {
        dup2(p[1], STDOUT_FILENO);
        if (!(flags & WRDE_SHOWERR)) {
            int null = open("/dev/null", O_WRONLY);
            if (null >= 0) {
                dup2(null, STDERR_FILENO);
            }
        }
        execl("/bin/sh", "sh", "-c", undef ? undef_first : script, "sh", words,
              (char *)nullptr);
        _exit(127);
    }

    // Read all output
    close(p[1]);
    size_t n = 0, cap = 256;
    char *buf = malloc(cap);
    for (;;) {
        if (buf && n == cap) {
            char *g = realloc(buf, cap *= 2);
            if (!g) {
                free(buf);
                buf = nullptr;
            } else {
                buf = g;
            }
        }
        char sink[256];
        ssize_t k =
            buf ? read(p[0], buf + n, cap - n) : read(p[0], sink, sizeof(sink));
        if (k < 0 && errno == EINTR) {
            continue;
        }
        if (k <= 0) {
            break;
        }
        n += buf ? (size_t)k : 0;
    }
    close(p[0]);

    // Wait for sh
    int st;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    if (!buf) {
        return -1;
    }
    *out = buf;
    *len = n;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}

int wordexp(const char *__restrict words, wordexp_t *__restrict we, int flags) {
    // Check words
    int err = check(words, flags);
    if (err) {
        return err;
    }

    // Run sh
    if ((flags & WRDE_REUSE) && !(flags & WRDE_APPEND)) {
        wordfree(we);
    }
    char *out;
    size_t len;
    int st = run(words, flags, !!(flags & WRDE_UNDEF), &out, &len);
    if (st < 0) {
        return WRDE_NOSPACE;
    }
    if (st) {
        free(out);
        if (!(flags & WRDE_UNDEF)) {
            return WRDE_SYNTAX;
        }
        st = run(words, flags, false, &out, &len);
        if (st < 0) {
            return WRDE_NOSPACE;
        }
        free(out);
        return st ? WRDE_SYNTAX : WRDE_BADVAL;
    }

    // Count words
    size_t count = 0;
    for (size_t i = 0; i < len; i++) {
        count += !out[i];
    }
    count = count ? count - 1 : 0;

    // Make room in we_wordv
    size_t offs = flags & WRDE_DOOFFS ? we->we_offs : 0;
    size_t have = flags & WRDE_APPEND ? we->we_wordc : 0;
    char **v = realloc(flags & WRDE_APPEND ? we->we_wordv : nullptr,
                       (offs + have + count + 1) * sizeof(*v));
    if (!v) {
        free(out);
        return WRDE_NOSPACE;
    }
    if (!(flags & WRDE_APPEND)) {
        for (size_t i = 0; i < offs; i++) {
            v[i] = nullptr;
        }
    }

    // Copy words
    const char *p = out + strlen(out) + 1;
    size_t k = 0;
    for (; k < count; k++) {
        size_t n = strlen(p);
        char *w = malloc(n + 1);
        if (!w) {
            break;
        }
        memcpy(w, p, n + 1);
        v[offs + have + k] = w;
        p += n + 1;
    }
    v[offs + have + k] = nullptr;
    free(out);

    // Store results
    we->we_wordv = v;
    we->we_wordc = have + k;
    we->we_offs = offs;
    return k < count ? WRDE_NOSPACE : 0;
}

void wordfree(wordexp_t *we) {
    if (!we->we_wordv) {
        return;
    }
    for (size_t i = 0; i < we->we_wordc; i++) {
        free(we->we_wordv[we->we_offs + i]);
    }
    free(we->we_wordv);
    we->we_wordv = nullptr;
    we->we_wordc = 0;
}
