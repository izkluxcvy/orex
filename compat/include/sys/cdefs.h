#pragma once

#define __BEGIN_DECLS
#define __END_DECLS
#define __dead             __attribute__((__noreturn__))
#define __unused           __attribute__((__unused__))
#define __used             __attribute__((__used__))
#define __packed           __attribute__((__packed__))
#define __aligned(x)       __attribute__((__aligned__(x)))
#define __pure             __attribute__((__pure__))
#define __printflike(f, a) __attribute__((__format__(__printf__, f, a)))
#define __scanflike(f, a)  __attribute__((__format__(__scanf__, f, a)))
#define __predict_true(e)  __builtin_expect((e) != 0, 1)
#define __predict_false(e) __builtin_expect((e) != 0, 0)
#define __UNCONST(p)       ((void *)(unsigned long)(const void *)(p))
#define __CONCAT(a, b)     a##b
#define __STRING(x)        #x
#define __P(p)             p
#define __BSD_VISIBLE      1
#define __POSIX_VISIBLE    202405
#define __XPG_VISIBLE      800
#define __ISO_C_VISIBLE    2011
#define __warn_references(sym, msg)
#define __weak_alias(a, b)
#define __strong_alias(a, b)
#define DEF_WEAK(x)
#define DEF_STRONG(x)
#define PROTO_NORMAL(x)
#define __OpenBSD_prereq(a, b) 0
#define __BEGIN_HIDDEN_DECLS
#define __END_HIDDEN_DECLS
typedef __builtin_va_list __va_list;
