#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <stdio.h>

struct spwd {
    char *sp_namp;
    char *sp_pwdp;
    long sp_lstchg;
    long sp_min;
    long sp_max;
    long sp_warn;
    long sp_inact;
    long sp_expire;
    unsigned long sp_flag;
};

void setspent(void);
void endspent(void);
struct spwd *getspent(void);
struct spwd *fgetspent(FILE *f);
struct spwd *sgetspent(const char *s);
int putspent(const struct spwd *sp, FILE *f);
struct spwd *getspnam(const char *name);
int getspnam_r(const char *name, struct spwd *sp, char *buf, size_t size,
               struct spwd **result);
int lckpwdf(void);
int ulckpwdf(void);

#ifdef __cplusplus
}
#endif
