#define _GNU_SOURCE // strptime, wcwidth, program_invocation_short_name
#include <errno.h>
#include <stddef.h>
long long strtonum(const char *s, long long min, long long max,
                   const char **errstr);
void *recallocarray(void *p, size_t oldn, size_t n, size_t size);
#define __dead __attribute__((noreturn))
#define DEF_WEAK(x)
#define getprogname() program_invocation_short_name
#define EFTYPE        EINVAL
#define _PATH_LOCALE  "/usr/share/locale"
