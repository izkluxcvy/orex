#include <stdarg.h>
#include <stdint.h>

#include <panic.h>
#include <printf.h>

#include "cpufunc.h"
#include "irq.h"

[[noreturn]] static void hang() {
    while (1) {
        cpu_halt();
    }
}

[[noreturn]] void panic(const char *fmt, ...) {
    (void)irq_save();
    // Print the message
    va_list args;
    va_start(args, fmt);
    printf("\npanic: ");
    vprintf(fmt, args);
    va_end(args);
    printf("\n");
    hang();
}
