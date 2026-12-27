#include <stdio.h>

int main(void) {
    for (;;) {
        for (volatile long i = 0; i < 40000000; i++) {
        }
        putchar('.');
        fflush(stdout);
    }
}
