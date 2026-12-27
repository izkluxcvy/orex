#pragma once

#define FE_INVALID    0x01
#define FE_DIVBYZERO  0x04
#define FE_OVERFLOW   0x08
#define FE_UNDERFLOW  0x10
#define FE_INEXACT    0x20
#define FE_ALL_EXCEPT 0x3d

#define FE_TONEAREST  0x000
#define FE_DOWNWARD   0x400
#define FE_UPWARD     0x800
#define FE_TOWARDZERO 0xc00

typedef unsigned short fexcept_t;

typedef struct {
    unsigned short __cw, __r0, __sw, __r1, __tag, __r2;
    unsigned int __ip;
    unsigned short __cs, __op;
    unsigned int __dp;
    unsigned short __ds, __r3;
    unsigned int __mxcsr;
} fenv_t;

typedef struct {
    unsigned short __cw;
    unsigned int __mxcsr;
} femode_t;
