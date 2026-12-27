#pragma once

#include_next <stdlib.h>

#include <sys/cdefs.h>

#include <stdint.h>

long long strtonum(const char *s, long long min, long long max,
                   const char **errstr);
const char *getprogname(void);
void setprogname(const char *name);
void *recallocarray(void *p, size_t oldn, size_t n, size_t size);
void freezero(void *p, size_t n);
uint32_t arc4random(void);
uint32_t arc4random_uniform(uint32_t bound);
void arc4random_buf(void *buf, size_t n);
void setproctitle(const char *fmt, ...);
#define srandom_deterministic(seed) srandom(seed)
int getloadavg(double loadavg[], int n);
int heapsort(void *base, size_t n, size_t size,
             int (*cmp)(const void *, const void *));
int mergesort(void *base, size_t n, size_t size,
              int (*cmp)(const void *, const void *));
int mkstemps(char *tmpl, int suffixlen);
char *mktemp(char *tmpl);
