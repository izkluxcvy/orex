#include <fenv.h>

static void getenv87(fenv_t *e) {
    __asm__ __volatile__("fnstenv %0" : "=m"(*e));
    __asm__ __volatile__("fldenv %0" : : "m"(*e));
}

static void setenv87(const fenv_t *e) {
    __asm__ __volatile__("fldenv %0" : : "m"(*e));
}

static unsigned mxcsr() {
    unsigned v;
    __asm__ __volatile__("stmxcsr %0" : "=m"(v));
    return v;
}

static void set_mxcsr(unsigned v) {
    __asm__ __volatile__("ldmxcsr %0" : : "m"(v));
}

int feclearexcept(int e) {
    fenv_t env;
    e &= FE_ALL_EXCEPT;
    getenv87(&env);
    env.__sw &= (unsigned short)~e;
    setenv87(&env);
    set_mxcsr(mxcsr() & ~(unsigned)e);
    return 0;
}

int fetestexcept(int e) {
    unsigned short sw;
    __asm__ __volatile__("fnstsw %0" : "=a"(sw));
    return (int)((sw | mxcsr()) & (unsigned)e & FE_ALL_EXCEPT);
}

int fegetexceptflag(fexcept_t *f, int e) {
    *f = (fexcept_t)fetestexcept(e);
    return 0;
}

int fesetexcept(int e) {
    set_mxcsr(mxcsr() | ((unsigned)e & FE_ALL_EXCEPT));
    return 0;
}

int feraiseexcept(int e) { return fesetexcept(e); }

int fesetexceptflag(const fexcept_t *f, int e) {
    e &= FE_ALL_EXCEPT;
    feclearexcept(e);
    return fesetexcept(*f & e);
}

int fetestexceptflag(const fexcept_t *f, int e) {
    return *f & e & FE_ALL_EXCEPT;
}

int fegetround() {
    unsigned short cw;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw));
    return cw & 0xc00;
}

int fesetround(int r) {
    if (r & ~0xc00) {
        return -1;
    }
    unsigned short cw;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw));
    cw = (unsigned short)((cw & ~0xc00) | r);
    __asm__ __volatile__("fldcw %0" : : "m"(cw));
    set_mxcsr((mxcsr() & ~0x6000U) | (unsigned)r << 3);
    return 0;
}

int fegetenv(fenv_t *e) {
    getenv87(e);
    e->__mxcsr = mxcsr();
    return 0;
}

int fesetenv(const fenv_t *e) {
    fenv_t cur;
    getenv87(&cur);
    if (e == FE_DFL_ENV) {
        cur.__cw = 0x37f;
        cur.__sw = 0;
        setenv87(&cur);
        set_mxcsr(0x1f80);
        return 0;
    }
    cur.__cw = e->__cw;
    cur.__sw = e->__sw;
    setenv87(&cur);
    set_mxcsr(e->__mxcsr);
    return 0;
}

int feholdexcept(fenv_t *e) {
    fegetenv(e);
    feclearexcept(FE_ALL_EXCEPT);
    return 0;
}

int feupdateenv(const fenv_t *e) {
    int raised = fetestexcept(FE_ALL_EXCEPT);
    fesetenv(e);
    return feraiseexcept(raised);
}

int fegetmode(femode_t *m) {
    __asm__ __volatile__("fnstcw %0" : "=m"(m->__cw));
    m->__mxcsr = mxcsr() & ~0x3fU;
    return 0;
}

int fesetmode(const femode_t *m) {
    unsigned short cw = m == FE_DFL_MODE ? 0x37f : m->__cw;
    unsigned csr = m == FE_DFL_MODE ? 0x1f80 : m->__mxcsr;
    __asm__ __volatile__("fldcw %0" : : "m"(cw));
    set_mxcsr((mxcsr() & 0x3f) | (csr & ~0x3fU));
    return 0;
}
