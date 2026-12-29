#include <stdarg.h>

#include <cpu.h>
#include <kbuf.h>
#include <printf.h>

#include "cpufunc.h"
#include "irq.h"

static void (*sinks[PRINTF_MAX_SINKS])(char c);
static int sink_count;

static void print_int(struct kbuf *buf, unsigned long long value, int base,
                      int width, char pad);

// One writer at a time; a CPU already writing (a fault inside printf) goes on
// regardless.
static volatile int printing_cpu = -1;

static bool print_lock(uint64_t *flags) {
    *flags = irq_save();
    int this_cpu = curcpu()->id;
    if (printing_cpu == this_cpu) {
        return false;
    }
    int expected = -1;
    while (!__atomic_compare_exchange_n(&printing_cpu, &expected, this_cpu, 0,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        expected = -1;
        cpu_relax();
    }
    return true;
}

static void print_unlock(bool taken, uint64_t flags) {
    if (taken) {
        __atomic_store_n(&printing_cpu, -1, __ATOMIC_RELEASE);
    }
    irq_restore(flags);
}

void printf_add_sink(void (*putc)(char c)) {
    if (sink_count < PRINTF_MAX_SINKS) {
        sinks[sink_count++] = putc;
    }
}

static void emit(char c) {
    for (int i = 0; i < sink_count; i++) {
        sinks[i](c);
    }
}

// What a program wrote: n bytes, each \n as \r\n.
void printf_write(const char *text, size_t len) {
    uint64_t flags;
    bool taken = print_lock(&flags);
    for (size_t i = 0; i < len; i++) {
        if (text[i] == '\n') {
            emit('\r');
        }
        emit(text[i]);
    }
    print_unlock(taken, flags);
}

// The same, as it is: for the tty, which has done its own output processing.
void printf_write_raw(const char *text, size_t len) {
    uint64_t flags;
    bool taken = print_lock(&flags);
    for (size_t i = 0; i < len; i++) {
        emit(text[i]);
    }
    print_unlock(taken, flags);
}

void printf_write_raw_except(void (*skip)(char c), const char *text,
                             size_t len) {
    uint64_t flags;
    bool taken = print_lock(&flags);
    for (size_t i = 0; i < len; i++) {
        for (int j = 0; j < sink_count; j++) {
            if (sinks[j] != skip) {
                sinks[j](text[i]);
            }
        }
    }
    print_unlock(taken, flags);
}

void printf(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
}

static void put_char(struct kbuf *buf, char c) {
    if (buf) {
        kbuf_put_char(buf, c);
    } else {
        emit(c);
    }
}

// Into buf; or if it is null, to the sinks, with the lock held.
static void format(struct kbuf *buf, const char *fmt, va_list args) {
    for (const char *pos = fmt; *pos != '\0'; pos++) {
        if (*pos == '\n' && !buf) {
            emit('\r');
        }
        if (*pos != '%') {
            put_char(buf, *pos);
            continue;
        }

        // Read the flags, width and l
        pos++;
        char pad = ' ';
        int width = 0;
        if (*pos == '0') {
            pad = '0';
            pos++;
        }
        while (*pos >= '0' && *pos <= '9') {
            width = width * 10 + (*pos++ - '0');
        }
        bool is_long = false;
        if (*pos == 'l') {
            is_long = true;
            pos++;
        }

        // Do the conversion
        switch (*pos) {
        case 'd': {
            long value = is_long ? va_arg(args, long) : va_arg(args, int);
            if (value < 0) {
                put_char(buf, '-');
                value = -value;
                width--;
            }
            print_int(buf, value, 10, width, pad);
            break;
        }
        case 'u': {
            unsigned long value = is_long ? va_arg(args, unsigned long)
                                          : va_arg(args, unsigned int);
            print_int(buf, value, 10, width, pad);
            break;
        }
        case 'x': {
            unsigned long value = is_long ? va_arg(args, unsigned long)
                                          : va_arg(args, unsigned int);
            print_int(buf, value, 16, width, pad);
            break;
        }
        case 'p': {
            unsigned long long value = (unsigned long long)va_arg(args, void *);
            print_int(buf, value, 16, width, pad);
            break;
        }
        case 'c':
            put_char(buf, va_arg(args, int));
            break;
        case 's': {
            const char *str = va_arg(args, const char *);
            while (*str) {
                put_char(buf, *str++);
            }
            break;
        }
        }
    }
}

void vprintf(const char *fmt, va_list args) {
    uint64_t flags;
    bool taken = print_lock(&flags);
    format(nullptr, fmt, args);
    print_unlock(taken, flags);
}

void kbuf_printf(struct kbuf *buf, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    format(buf, fmt, args);
    va_end(args);
}

const char *digits = "0123456789abcdef";

static void print_int(struct kbuf *buf, unsigned long long value, int base,
                      int width, char pad) {
    char text[32];
    char *end = text;

    do {
        *end++ = digits[value % base];
    } while (value /= base);
    for (int printed = end - text; printed < width; printed++) {
        put_char(buf, pad);
    }

    while (end > text) {
        put_char(buf, *--end);
    }
}
