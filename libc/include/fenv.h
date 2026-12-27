#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <bits/fenv.h>

#define FE_DFL_ENV  ((const fenv_t *)-1)
#define FE_DFL_MODE ((const femode_t *)-1)

int feclearexcept(int e);
int fegetexceptflag(fexcept_t *f, int e);
int feraiseexcept(int e);
int fesetexcept(int e);
int fesetexceptflag(const fexcept_t *f, int e);
int fetestexcept(int e);
int fetestexceptflag(const fexcept_t *f, int e);
int fegetround(void);
int fesetround(int r);
int fegetenv(fenv_t *e);
int feholdexcept(fenv_t *e);
int fesetenv(const fenv_t *e);
int feupdateenv(const fenv_t *e);
int fegetmode(femode_t *m);
int fesetmode(const femode_t *m);

#ifdef __cplusplus
}
#endif
