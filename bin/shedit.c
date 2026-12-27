#include <ctype.h>
#include <errno.h>
#include <glob.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>
#include <wchar.h>

#include "shedit.h"

struct line {
    char *s;
    size_t n, cap;
};

static struct line cur, undo, orig;
static struct line fresh;
static size_t pos, undo_pos;
static const char *prompt;
static size_t prompt_w;
static size_t scroll;
static int hist_at;
static struct termios saved;
static int interrupted;
static char yank_buf[4096];
static size_t yank_n;
static char last_find[2];
static char search[256];
static int search_back;
static unsigned char replay[4096];
static size_t replay_n, replay_at;
static unsigned char rec[4096], last_change[4096];
static size_t rec_n, last_change_n;
static int recording;

static void out(const char *s, size_t n) {
    while (n) {
        ssize_t w = write(STDERR_FILENO, s, n);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) {
                continue;
            }
            return;
        }
        s += w, n -= (size_t)w;
    }
}

static void outs(const char *s) { out(s, strlen(s)); }
static void bell(void) { out("\a", 1); }

static int columns(void) {
    struct winsize ws;
    if (ioctl(STDERR_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 10) {
        return ws.ws_col;
    }
    const char *c = getenv("COLUMNS");
    int n = c ? atoi(c) : 0;
    return n > 10 ? n : 80;
}

static int key(void) {
    if (replay_at < replay_n) {
        int c = replay[replay_at++];
        if (replay_at == replay_n) {
            replay_at = replay_n = 0;
        }
        return c;
    }
    unsigned char c;
    for (;;) {
        ssize_t r = read(STDIN_FILENO, &c, 1);
        if (r == 1) {
            break;
        }
        if (r < 0 && errno == EINTR) {
            if (sh_interrupted()) {
                interrupted = 1;
                return -1;
            }
            continue;
        }
        return -1;
    }
    if (recording && rec_n < sizeof rec) {
        rec[rec_n++] = c;
    }
    return c;
}

static void give_back(const char *s, size_t n) {
    if (replay_n + n > sizeof replay) {
        return;
    }
    memmove(replay + n, replay + replay_at, replay_n - replay_at);
    replay_n -= replay_at, replay_at = 0;
    memcpy(replay, s, n);
    replay_n += n;
}

static size_t char_len(const char *s, size_t n) {
    if (!n) {
        return 0;
    }
    mbstate_t st = {0};
    size_t k = mbrtowc(nullptr, s, n, &st);
    return k == (size_t)-1 || k == (size_t)-2 || k == 0 ? 1 : k;
}

static size_t next_char(size_t i) {
    return i < cur.n ? i + char_len(cur.s + i, cur.n - i) : i;
}

static size_t prev_char(size_t i) {
    if (!i) {
        return 0;
    }
    size_t k = i - 1;
    while (k > 0 && ((unsigned char)cur.s[k] & 0xc0) == 0x80 && i - k < 4) {
        k--;
    }
    return next_char(k) == i ? k : i - 1;
}

static size_t width_at(size_t i) {
    unsigned char c = (unsigned char)cur.s[i];
    if (c < ' ' || c == 0x7f) {
        return 2;
    }
    if (c < 0x80) {
        return 1;
    }
    wchar_t w;
    mbstate_t st = {0};
    size_t k = mbrtowc(&w, cur.s + i, cur.n - i, &st);
    int cw = k == (size_t)-1 || k == (size_t)-2 ? 1 : wcwidth(w);
    return cw < 0 ? 1 : (size_t)cw;
}

static size_t width(size_t from, size_t to) {
    size_t w = 0;
    for (size_t i = from; i < to; i = next_char(i)) {
        w += width_at(i);
    }
    return w;
}

static void show_char(size_t i) {
    unsigned char c = (unsigned char)cur.s[i];
    if (c < ' ' || c == 0x7f) {
        char ctl[2] = {'^', (char)(c == 0x7f ? '?' : c + '@')};
        out(ctl, 2);
    } else {
        out(cur.s + i, char_len(cur.s + i, cur.n - i));
    }
}

static void redraw(void) {
    size_t room = (size_t)columns() - 1 - prompt_w;
    room = room < 8 ? 8 : room;
    if (pos < scroll) {
        scroll = pos;
    }
    while (width(scroll, pos) >= room) {
        scroll = next_char(scroll);
    }
    out("\r", 1);
    outs(prompt);
    size_t w = 0, i = scroll, end = scroll;
    for (; i < cur.n && w + width_at(i) <= room; i = next_char(i)) {
        show_char(i);
        w += width_at(i), end = next_char(i);
    }
    outs("\033[K");
    out("\r", 1);
    outs(prompt);
    for (i = scroll; i < pos && i < end; i = next_char(i)) {
        show_char(i);
    }
}

static void reserve(struct line *l, size_t n) {
    if (n + 1 > l->cap) {
        l->cap = (n + 1) * 2;
        l->s = realloc(l->s, l->cap);
    }
}

static void set_line(struct line *l, const char *s, size_t n) {
    reserve(l, n);
    memcpy(l->s, s, n);
    l->n = n;
    l->s[n] = 0;
}

static void save_undo(void) {
    set_line(&undo, cur.s ? cur.s : "", cur.n);
    undo_pos = pos;
}

static void insert(const char *s, size_t n) {
    reserve(&cur, cur.n + n);
    memmove(cur.s + pos + n, cur.s + pos, cur.n - pos);
    memcpy(cur.s + pos, s, n);
    cur.n += n, pos += n;
    cur.s[cur.n] = 0;
}

static void erase(size_t from, size_t to, int yank) {
    if (to <= from) {
        return;
    }
    if (yank) {
        yank_n = to - from < sizeof yank_buf ? to - from : sizeof yank_buf;
        memcpy(yank_buf, cur.s + from, yank_n);
    }
    memmove(cur.s + from, cur.s + to, cur.n - to);
    cur.n -= to - from;
    cur.s[cur.n] = 0;
    pos = from;
}

static void clamp(void) {
    if (pos >= cur.n && cur.n) {
        pos = prev_char(cur.n);
    }
}

static int is_word(unsigned char c) {
    return isalnum(c) || c == '_' || c >= 0x80;
}
static int is_blank(unsigned char c) { return c == ' ' || c == '\t'; }

static int kind(size_t i, int big) {
    unsigned char c = (unsigned char)cur.s[i];
    return is_blank(c) ? 0 : big || is_word(c) ? 1 : 2;
}

static size_t word_fwd(size_t i, int big) {
    if (i >= cur.n) {
        return i;
    }
    int k = kind(i, big);
    while (i < cur.n && k && kind(i, big) == k) {
        i = next_char(i);
    }
    while (i < cur.n && !kind(i, big)) {
        i = next_char(i);
    }
    return i;
}

static size_t word_back(size_t i, int big) {
    while (i > 0 && !kind(prev_char(i), big)) {
        i = prev_char(i);
    }
    if (!i) {
        return 0;
    }
    int k = kind(prev_char(i), big);
    while (i > 0 && kind(prev_char(i), big) == k) {
        i = prev_char(i);
    }
    return i;
}

static size_t word_end(size_t i, int big) {
    size_t j = next_char(i);
    while (j < cur.n && !kind(j, big)) {
        j = next_char(j);
    }
    if (j >= cur.n) {
        return i;
    }
    int k = kind(j, big);
    while (next_char(j) < cur.n && kind(next_char(j), big) == k) {
        j = next_char(j);
    }
    return j;
}

static size_t first_nonblank(void) {
    size_t i = 0;
    while (i < cur.n && is_blank((unsigned char)cur.s[i])) {
        i++;
    }
    return i;
}

static long find(int how, int c, int count) {
    size_t i = pos;
    for (int n = 0; n < count; n++) {
        long found = -1;
        if (how == 'f' || how == 't') {
            for (size_t j = next_char(how == 't' && n == 0 ? next_char(i) : i);
                 j < cur.n; j = next_char(j)) {
                if ((unsigned char)cur.s[j] == c) {
                    found = (long)j;
                    break;
                }
            }
        } else {
            for (size_t j = how == 'T' && n == 0 ? prev_char(i) : i; j > 0;) {
                j = prev_char(j);
                if ((unsigned char)cur.s[j] == c) {
                    found = (long)j;
                    break;
                }
            }
        }
        if (found < 0) {
            return -1;
        }
        i = (size_t)found;
    }
    if (how == 't') {
        i = prev_char(i);
    } else if (how == 'T') {
        i = next_char(i);
    }
    return (long)i;
}

static long motion(int m, int count, int *incl) {
    *incl = 0;
    size_t i = pos;
    switch (m) {
    case 'l':
    case ' ':
        for (int n = 0; n < count && i < cur.n; n++) {
            i = next_char(i);
        }
        return (long)i;
    case 'h':
    case '\b':
    case 0x7f:
        for (int n = 0; n < count && i > 0; n++) {
            i = prev_char(i);
        }
        return (long)i;
    case 'w':
    case 'W':
        for (int n = 0; n < count; n++) {
            i = word_fwd(i, m == 'W');
        }
        return (long)i;
    case 'b':
    case 'B':
        for (int n = 0; n < count; n++) {
            i = word_back(i, m == 'B');
        }
        return (long)i;
    case 'e':
    case 'E':
        for (int n = 0; n < count; n++) {
            i = word_end(i, m == 'E');
        }
        *incl = 1;
        return (long)i;
    case '0':
        return 0;
    case '^':
        return (long)first_nonblank();
    case '$':
        *incl = 1;
        return cur.n ? (long)prev_char(cur.n) : 0;
    case '|': {
        size_t j = 0;
        for (int n = 1; n < count && next_char(j) < cur.n; n++) {
            j = next_char(j);
        }
        return (long)j;
    }
    case 'f':
    case 'F':
    case 't':
    case 'T': {
        int c = key();
        if (c < 0) {
            return -1;
        }
        last_find[0] = (char)m, last_find[1] = (char)c;
        *incl = m == 'f' || m == 't';
        return find(m, c, count);
    }
    case ';':
    case ',': {
        if (!last_find[0]) {
            return -1;
        }
        int how = last_find[0];
        if (m == ',') {
            how = how == 'f' ? 'F' : how == 'F' ? 'f' : how == 't' ? 'T' : 't';
        }
        *incl = how == 'f' || how == 't';
        return find(how, (unsigned char)last_find[1], count);
    }
    }
    return -1;
}

static void load(int at) {
    const char *h = sh_hist_get(at);
    set_line(&cur, h ? h : "", h ? strlen(h) : 0);
    hist_at = at, pos = 0, scroll = 0;
    set_line(&orig, cur.s, cur.n);
}

static int matches(const char *h, const char *pat) {
    return pat[0] == '^' ? !strncmp(h, pat + 1, strlen(pat + 1))
                         : strstr(h, pat) != nullptr;
}

static void do_search(int back) {
    int n = sh_hist_count();
    for (int at = hist_at + (back ? -1 : 1); at >= 0 && at < n;
         at += back ? -1 : 1) {
        if (matches(sh_hist_get(at), search)) {
            load(at);
            return;
        }
    }
    bell();
}

static int read_search(int c) {
    char pat[256];
    size_t n = 0;
    out("\r", 1), out((char *)&c, 1), outs("\033[K");
    for (;;) {
        int k = key();
        if (k < 0 || k == 033) {
            return 0;
        }
        if (k == '\n' || k == '\r') {
            break;
        }
        if (k == saved.c_cc[VERASE] || k == '\b' || k == 0x7f) {
            if (!n) {
                return 0;
            }
            n--;
            outs("\b \b");
            continue;
        }
        if (n + 1 < sizeof pat) {
            pat[n++] = (char)k;
            out((char *)&pat[n - 1], 1);
        }
    }
    pat[n] = 0;
    if (n) {
        memcpy(search, pat, n + 1);
    }
    return search[0] != 0;
}

static void current_word(size_t *from, size_t *to) {
    size_t i = pos < cur.n && !is_blank((unsigned char)cur.s[pos])
                   ? next_char(pos)
                   : pos;
    size_t s = i;
    while (s > 0 && !is_blank((unsigned char)cur.s[prev_char(s)])) {
        s = prev_char(s);
    }
    while (i < cur.n && !is_blank((unsigned char)cur.s[i])) {
        i = next_char(i);
    }
    *from = s, *to = i;
}

static void quote_into(struct line *l, const char *s) {
    for (; *s; s++) {
        if (strchr(" \t\n|&;<>()$`\\\"'*?[#~=%", *s)) {
            reserve(l, l->n + 1);
            l->s[l->n++] = '\\';
        }
        reserve(l, l->n + 1);
        l->s[l->n++] = *s;
    }
    reserve(l, l->n);
    l->s[l->n] = 0;
}

static void complete(int how) {
    size_t from, to;
    current_word(&from, &to);
    char *word = strndup(cur.s + from, to - from);
    char *pat = malloc(strlen(word) + 2);
    strcpy(pat, word);
    if (!strpbrk(word, "*?[")) {
        strcat(pat, "*");
    }
    glob_t g;
    int r = glob(pat, GLOB_MARK, nullptr, &g);
    free(pat);
    if (r || !g.gl_pathc) {
        bell();
        free(word);
        if (!r) {
            globfree(&g);
        }
        return;
    }
    if (how == '=') {
        outs("\r\n");
        for (size_t i = 0; i < g.gl_pathc; i++) {
            char num[16];
            snprintf(num, sizeof num, "%zu\t", i + 1);
            outs(num), outs(g.gl_pathv[i]), outs("\r\n");
        }
    } else {
        save_undo();
        struct line text = {0};
        if (how == '*') {
            for (size_t i = 0; i < g.gl_pathc; i++) {
                quote_into(&text, g.gl_pathv[i]);
                reserve(&text, text.n + 1), text.s[text.n++] = ' ',
                                            text.s[text.n] = 0;
            }
        } else if (g.gl_pathc == 1) {
            const char *p = g.gl_pathv[0];
            quote_into(&text, p);
            if (p[0] && p[strlen(p) - 1] != '/') {
                reserve(&text, text.n + 1), text.s[text.n++] = ' ',
                                            text.s[text.n] = 0;
            }
        } else {
            size_t common = strlen(g.gl_pathv[0]);
            for (size_t i = 1; i < g.gl_pathc; i++) {
                size_t k = 0;
                while (k < common && g.gl_pathv[i][k] == g.gl_pathv[0][k]) {
                    k++;
                }
                common = k;
            }
            char *p = strndup(g.gl_pathv[0], common);
            quote_into(&text, p);
            free(p);
            bell();
        }
        erase(from, to, 0);
        insert(text.s ? text.s : "", text.n);
        free(text.s);
    }
    globfree(&g);
    free(word);
}

enum { GO_ON, ACCEPT, AT_EOF };

static int insert_mode(int replace) {
    size_t start = pos;
    int shown = 0;
    for (;;) {
        if (!shown) {
            redraw();
        }
        shown = 0;
        int c = key();
        if (c < 0) {
            return AT_EOF;
        }
        if (c == '\n' || c == '\r') {
            return ACCEPT;
        }
        if (c == 033) {
            if (pos > 0) {
                pos = prev_char(pos);
            }
            return GO_ON;
        }
        if (c == saved.c_cc[VEOF] && !cur.n) {
            return AT_EOF;
        }
        if (c == saved.c_cc[VERASE] || c == '\b' || c == 0x7f) {
            if (pos > start || (!replace && pos > 0)) {
                erase(prev_char(pos), pos, 0);
                start = start > pos ? pos : start;
            } else {
                bell();
            }
            continue;
        }
        if (c == saved.c_cc[VKILL]) {
            erase(0, cur.n, 0);
            start = 0;
            continue;
        }
        if (c == saved.c_cc[VWERASE] || c == 027) {
            size_t to = pos, from = word_back(pos, 0);
            erase(from, to, 0);
            start = start > pos ? pos : start;
            continue;
        }
        if (c == saved.c_cc[VLNEXT] || c == 026) {
            out("^\b", 2);
            c = key();
            if (c < 0) {
                return AT_EOF;
            }
        } else if (c == '\\') {
            char b = '\\';
            insert(&b, 1);
            redraw();
            int d = key();
            if (d < 0) {
                return AT_EOF;
            }
            if (d == saved.c_cc[VERASE] || d == saved.c_cc[VKILL]) {
                erase(pos - 1, pos, 0);
                c = d;
            } else {
                give_back((char *)&(char){(char)d}, 1);
                if (recording && rec_n) {
                    rec_n--;
                }
                continue;
            }
        }
        char ch = (char)c;
        if (replace && pos < cur.n) {
            erase(pos, next_char(pos), 0);
        }
        insert(&ch, 1);

        if (pos == cur.n && !scroll && (unsigned char)ch >= ' ' && ch != 0x7f &&
            (unsigned char)ch < 0x80 &&
            prompt_w + width(0, cur.n) + 1 < (size_t)columns() && !replay_n) {
            out(&ch, 1);
            shown = 1;
        }
    }
}

static void end_change(void) {
    if (recording) {
        memcpy(last_change, rec, rec_n);
        last_change_n = rec_n;
        recording = 0;
    }
}

static int command(void) {
    int count = 0, c;
    rec_n = 0;
    recording = 1;
    while ((c = key()) >= 0 && (isdigit(c) && (c != '0' || count))) {
        count = count * 10 + (c - '0');
    }
    if (c < 0) {
        return AT_EOF;
    }
    int n = count ? count : 1, incl, r = GO_ON;
    switch (c) {
    case '\n':
    case '\r':
        recording = 0;
        return ACCEPT;
    case 033:
        recording = 0;
        return GO_ON;
    case 014:
        recording = 0;
        outs("\r\n");
        redraw();
        return GO_ON;
    case 'i':
    case 'a':
    case 'I':
    case 'A':
        save_undo();
        pos = c == 'I'   ? first_nonblank()
              : c == 'A' ? cur.n
              : c == 'a' ? next_char(pos)
                         : pos;
        r = insert_mode(0);
        end_change();
        return r;
    case 'R':
        save_undo();
        r = insert_mode(1);
        end_change();
        return r;
    case 'x':
    case 'X':
        if (!cur.n || (c == 'X' && !pos)) {
            bell();
            break;
        }
        save_undo();
        if (c == 'x') {
            size_t to = pos;
            for (int k = 0; k < n && to < cur.n; k++) {
                to = next_char(to);
            }
            erase(pos, to, 1);
        } else {
            size_t from = pos;
            for (int k = 0; k < n && from > 0; k++) {
                from = prev_char(from);
            }
            erase(from, pos, 1);
        }
        end_change();
        break;
    case 'r': {
        int k = key();
        if (k < 0) {
            return AT_EOF;
        }
        size_t to = pos;
        int have = 0;
        for (; have < n && to < cur.n; have++) {
            to = next_char(to);
        }
        if (have < n) {
            bell();
            break;
        }
        save_undo();
        memset(cur.s + pos, k, (size_t)n);
        memmove(cur.s + pos + n, cur.s + to, cur.n - to);
        cur.n -= to - pos - (size_t)n;
        cur.s[cur.n] = 0;
        pos += (size_t)n - 1;
        end_change();
        break;
    }
    case '~':
        save_undo();
        for (int k = 0; k < n && pos < cur.n; k++) {
            unsigned char ch = (unsigned char)cur.s[pos];
            cur.s[pos] = (char)(islower(ch)   ? toupper(ch)
                                : isupper(ch) ? tolower(ch)
                                              : ch);
            pos = next_char(pos);
        }
        end_change();
        break;
    case 'D':
    case 'C':
        save_undo();
        erase(pos, cur.n, 1);
        if (c == 'C') {
            r = insert_mode(0);
        }
        end_change();
        return r;
    case 'S':
        save_undo();
        erase(0, cur.n, 1);
        r = insert_mode(0);
        end_change();
        return r;
    case 's': {
        save_undo();
        size_t to = pos;
        for (int k = 0; k < n && to < cur.n; k++) {
            to = next_char(to);
        }
        erase(pos, to, 1);
        r = insert_mode(0);
        end_change();
        return r;
    }
    case 'Y':
        yank_n = cur.n - pos < sizeof yank_buf ? cur.n - pos : sizeof yank_buf;
        memcpy(yank_buf, cur.s + pos, yank_n);
        recording = 0;
        break;
    case 'c':
    case 'd':
    case 'y': {
        int cn = 0, m;
        while ((m = key()) >= 0 && isdigit(m) && (m != '0' || cn)) {
            cn = cn * 10 + (m - '0');
        }
        if (m < 0) {
            return AT_EOF;
        }
        n *= cn ? cn : 1;
        size_t from, to;
        if (m == c) {
            from = 0, to = cur.n;
        } else {
            if (c == 'c' && (m == 'w' || m == 'W') && pos < cur.n &&
                kind(pos, 0)) {
                m = m == 'w' ? 'e' : 'E';
            }
            long e = motion(m, n, &incl);
            if (e < 0) {
                bell();
                recording = 0;
                break;
            }
            from = pos < (size_t)e ? pos : (size_t)e;
            to = pos < (size_t)e ? (size_t)e : pos;
            if (incl && to < cur.n) {
                to = next_char(to);
            }
        }
        if (c == 'y') {
            yank_n = to - from < sizeof yank_buf ? to - from : sizeof yank_buf;
            memcpy(yank_buf, cur.s + from, yank_n);
            pos = from;
            recording = 0;
            break;
        }
        save_undo();
        erase(from, to, 1);
        if (c == 'c') {
            r = insert_mode(0);
        }
        end_change();
        return r;
    }
    case 'p':
    case 'P':
        if (!yank_n) {
            bell();
            break;
        }
        save_undo();
        if (c == 'p' && cur.n) {
            pos = next_char(pos);
        }
        for (int k = 0; k < n; k++) {
            insert(yank_buf, yank_n);
        }
        pos = pos ? prev_char(pos) : 0;
        end_change();
        break;
    case 'u': {
        struct line t = {0};
        set_line(&t, cur.s ? cur.s : "", cur.n);
        size_t tp = pos;
        set_line(&cur, undo.s ? undo.s : "", undo.n);
        pos = undo_pos;
        set_line(&undo, t.s, t.n);
        undo_pos = tp;
        free(t.s);
        recording = 0;
        break;
    }
    case 'U':
        save_undo();
        set_line(&cur, orig.s ? orig.s : "", orig.n);
        pos = 0;
        recording = 0;
        break;
    case '.':
        recording = 0;
        if (!last_change_n) {
            bell();
            break;
        }
        if (count) {
            size_t k = 0;
            while (k < last_change_n && isdigit(last_change[k])) {
                k++;
            }
            char num[16];
            int len = snprintf(num, sizeof num, "%d", count);
            give_back((char *)last_change + k, last_change_n - k);
            give_back(num, (size_t)len);
        } else {
            give_back((char *)last_change, last_change_n);
        }
        break;
    case '#': {
        save_undo();
        struct line t = {0};
        for (size_t i = 0; i <= cur.n; i++) {
            if (i == 0 || cur.s[i - 1] == '\n') {
                reserve(&t, t.n + 1), t.s[t.n++] = '#';
            }
            if (i < cur.n) {
                reserve(&t, t.n + 1), t.s[t.n++] = cur.s[i];
            }
        }
        set_line(&cur, t.s ? t.s : "#", t.s ? t.n : 1);
        free(t.s);
        recording = 0;
        return ACCEPT;
    }
    case '_': {
        recording = 0;
        int last = sh_hist_count() - 1;
        const char *h = last >= 0 ? sh_hist_get(last) : nullptr;
        if (!h) {
            bell();
            break;
        }
        const char *words[256];
        size_t lens[256], nw = 0;
        for (const char *p = h; *p && nw < 256;) {
            while (*p && isspace((unsigned char)*p)) {
                p++;
            }
            if (!*p) {
                break;
            }
            words[nw] = p;
            while (*p && !isspace((unsigned char)*p)) {
                p++;
            }
            lens[nw] = (size_t)(p - words[nw]), nw++;
        }
        size_t k = count ? (size_t)count - 1 : nw - 1;
        if (!nw || k >= nw) {
            bell();
            break;
        }
        save_undo();
        if (cur.n) {
            pos = next_char(pos);
        }
        insert(" ", 1);
        insert(words[k], lens[k]);
        return insert_mode(0);
    }
    case '@': {
        recording = 0;
        int k = key();
        if (k < 0) {
            return AT_EOF;
        }
        char name[3] = {'_', (char)k, 0};
        const char *v = sh_alias_value(name);
        if (v) {
            give_back(v, strlen(v));
        }
        break;
    }
    case 'v': {
        recording = 0;
        char cmd[64];
        if (count) {
            snprintf(cmd, sizeof cmd, "fc -e \"${VISUAL:-${EDITOR:-vi}}\" %d",
                     count);
        } else {
            sh_hist_add(cur.s ? cur.s : "");
            snprintf(cmd, sizeof cmd, "fc -e \"${VISUAL:-${EDITOR:-vi}}\"");
        }
        set_line(&cur, cmd, strlen(cmd));
        return ACCEPT;
    }
    case '\\':
    case '*':
    case '=':
        recording = 0;
        complete(c);
        if (c == '*' || c == '\\') {
            if (c == '*' || (pos && cur.s[pos - 1] == ' ') ||
                (pos && cur.s[pos - 1] == '/')) {
                return insert_mode(0);
            }
            pos = pos ? prev_char(pos) : 0;
        }
        break;
    case 'k':
    case '-':
    case 'j':
    case '+':
    case 'G': {
        recording = 0;
        int total = sh_hist_count(), at;
        if (c == 'G') {
            at = 0;
            if (count) {
                at = -1;
                for (int i = 0; i < total; i++) {
                    if (sh_hist_number(i) == count) {
                        at = i;
                    }
                }
            }
        } else {
            at = hist_at + (c == 'k' || c == '-' ? -n : n);
        }
        if (at < 0 || at > total || !total) {
            bell();
            break;
        }
        if (hist_at == total) {
            set_line(&fresh, cur.s ? cur.s : "", cur.n);
        }
        if (at == total) {
            set_line(&cur, fresh.s ? fresh.s : "", fresh.n);
            set_line(&orig, cur.s, cur.n);
            hist_at = total, pos = 0, scroll = 0;
        } else {
            load(at);
        }
        break;
    }
    case '/':
    case '?':
        recording = 0;
        if (read_search(c)) {
            search_back = c == '/';
            do_search(search_back);
        }
        break;
    case 'n':
    case 'N':
        recording = 0;
        if (!search[0]) {
            bell();
            break;
        }
        do_search(c == 'n' ? search_back : !search_back);
        break;
    default: {
        recording = 0;
        long e = motion(c, n, &incl);
        if (e < 0) {
            bell();
            break;
        }
        pos = (size_t)e;
    }
    }
    if (c != 'A' && c != 'a') {
        clamp();
    }
    return GO_ON;
}

char *vi_edit(const char *full_prompt, int *intr) {
    *intr = 0;
    interrupted = 0;
    const char *nl = strrchr(full_prompt, '\n');
    prompt = nl ? nl + 1 : full_prompt;
    if (nl) {
        out(full_prompt, (size_t)(nl + 1 - full_prompt));
    }
    prompt_w = 0;
    for (const char *p = prompt; *p;) {
        mbstate_t st = {0};
        wchar_t w;
        size_t k = mbrtowc(&w, p, strlen(p), &st);
        if (k == (size_t)-1 || k == (size_t)-2 || !k) {
            k = 1, w = (unsigned char)*p;
        }
        int cw = *p == '\033' ? 0 : wcwidth(w);
        prompt_w += cw > 0 ? (size_t)cw : 0;
        p += k;
    }
    if (tcgetattr(STDIN_FILENO, &saved) != 0) {
        return nullptr;
    }
    struct termios raw = saved;
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ECHONL | IEXTEN);
    raw.c_iflag &= ~(tcflag_t)(ICRNL | INLCR);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSADRAIN, &raw);
    set_line(&cur, "", 0);
    set_line(&orig, "", 0);
    set_line(&undo, "", 0);
    pos = scroll = undo_pos = 0;
    hist_at = sh_hist_count();
    replay_n = replay_at = 0;
    int r = insert_mode(0);
    while (r == GO_ON) {
        redraw();
        r = command();
    }
    if (r == ACCEPT) {
        pos = cur.n;
        redraw();
    }
    outs("\r\n");
    tcsetattr(STDIN_FILENO, TCSADRAIN, &saved);
    if (interrupted) {
        *intr = 1;
        return nullptr;
    }
    if (r == AT_EOF) {
        return nullptr;
    }
    char *line = malloc(cur.n + 2);
    memcpy(line, cur.s ? cur.s : "", cur.n);
    line[cur.n] = '\n';
    line[cur.n + 1] = 0;
    return line;
}
