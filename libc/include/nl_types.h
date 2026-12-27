#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define __NEED_nl_item
#include <bits/alltypes.h>

#define NL_SETD       1
#define NL_CAT_LOCALE 1

typedef struct __nl_cat *nl_catd;

nl_catd catopen(const char *name, int flag);
char *catgets(nl_catd catd, int set, int msg, const char *s);
int catclose(nl_catd catd);

#ifdef __cplusplus
}
#endif
