#pragma once

#include <stdio.h>

typedef struct editline EditLine;
typedef struct history History;

typedef struct {
    int num;
    const char *str;
} HistEvent;

typedef struct lineinfo {
    const char *buffer, *cursor, *lastchar;
} LineInfo;

enum {
    EL_PROMPT,
    EL_TERMINAL,
    EL_EDITOR,
    EL_SIGNAL,
    EL_BIND,
    EL_TELLTC,
    EL_SETTC,
    EL_ECHOTC,
    EL_SETTY,
    EL_ADDFN,
    EL_HIST,
    EL_EDITMODE,
    EL_RPROMPT,
    EL_GETCFN,
    EL_CLIENTDATA,
    EL_UNBUFFERED,
    EL_PREP_TERM
};
enum {
    H_FUNC,
    H_SETSIZE,
    H_GETSIZE,
    H_FIRST,
    H_LAST,
    H_PREV,
    H_NEXT,
    H_CURR,
    H_SET,
    H_ADD,
    H_ENTER,
    H_APPEND,
    H_END,
    H_NEXT_STR,
    H_PREV_STR,
    H_NEXT_EVENT,
    H_PREV_EVENT,
    H_LOAD,
    H_SAVE,
    H_CLEAR
};
#define CC_NORM      0
#define CC_EOF       2
#define CC_REDISPLAY 8
#define CC_ERROR     6

EditLine *el_init(const char *prog, FILE *in, FILE *out, FILE *err);
void el_end(EditLine *el);
int el_set(EditLine *el, int op, ...);
int el_get(EditLine *el, int op, ...);
const char *el_gets(EditLine *el, int *count);
const LineInfo *el_line(EditLine *el);
void el_push(EditLine *el, const char *s);
int el_source(EditLine *el, const char *file);
void el_reset(EditLine *el);
History *history_init(void);
void history_end(History *h);
int history(History *h, HistEvent *ev, int op, ...);
