#include <histedit.h>
#include <stdarg.h>

static int dummy;

EditLine *el_init(const char *prog, FILE *in, FILE *out, FILE *err) {
    (void)prog, (void)in, (void)out, (void)err;
    return (EditLine *)&dummy;
}

void el_end(EditLine *el) { (void)el; }

int el_set(EditLine *el, int op, ...) {
    (void)el, (void)op;
    return 0;
}

int el_get(EditLine *el, int op, ...) {
    (void)el;
    va_list ap;
    va_start(ap, op);
    if (op == EL_EDITMODE) {
        *va_arg(ap, int *) = 0;
    }
    va_end(ap);
    return 0;
}

const char *el_gets(EditLine *el, int *count) {
    (void)el;
    *count = 0;
    return NULL;
}

const LineInfo *el_line(EditLine *el) {
    (void)el;
    static const LineInfo none = {"", "", ""};
    return &none;
}

void el_push(EditLine *el, const char *s) { (void)el, (void)s; }

int el_source(EditLine *el, const char *file) {
    (void)el, (void)file;
    return 0;
}

void el_reset(EditLine *el) { (void)el; }
History *history_init(void) { return (History *)&dummy; }
void history_end(History *h) { (void)h; }

int history(History *h, HistEvent *ev, int op, ...) {
    (void)h, (void)ev, (void)op;
    return 0;
}
