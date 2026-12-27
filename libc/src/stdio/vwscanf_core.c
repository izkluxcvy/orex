#define CH       wchar_t
#define WIDE     1
#define CORE     __vwscanf_core
#define SPACE(c) ((c) != EOF && iswspace((wint_t)(c)))
#include "vscanf_core.c"
