#include <stdint.h>

#include <printf.h>
#include <tty.h>

#include "io.h"
#include "ioapic.h"
#include "irq.h"
#include "serial.h"

// COM1: the kernel's log from the start, and later /dev/ttyS0, whose input
// comes by IRQ 4.

#define COM1_PORT 0x3f8
#define COM1_IRQ  4

static struct tty ttys0;

static bool is_transmit_ready() { return inb(COM1_PORT + 5) & 0x20; }

void serial_putc(char c) {
    while (!is_transmit_ready()) {
    }
    outb(COM1_PORT, c);
}

static size_t serial_output(struct tty *tty, const char *text, size_t len) {
    (void)tty;
    for (size_t i = 0; i < len; i++) {
        serial_putc(text[i]);
    }
    return len;
}

void serial_init() {
    outb(COM1_PORT + 1, 0x00); // Disable interrupts
    outb(COM1_PORT + 3, 0x80); // Enable DLAB
    outb(COM1_PORT + 0, 0x01); // Divisor low byte: 115200 baud
    outb(COM1_PORT + 1, 0x00); // Divisor high byte
    outb(COM1_PORT + 3, 0x03); // 8 bits, no parity, one stop bit
    outb(COM1_PORT + 2, 0xc7); // Enable FIFO, clear, 14-byte threshold
    outb(COM1_PORT + 4, 0x0b); // IRQs enabled, RTS/DSR set

    printf_add_sink(serial_putc);
}

static void serial_handle_irq(struct trapframe *frame) {
    (void)frame;
    while (inb(COM1_PORT + 5) & 0x01) { // data ready
        tty_input(&ttys0, inb(COM1_PORT));
    }
}

// Input too, once there is a tty to give it to.
void serial_init_late() {
    tty_init(&ttys0, serial_output);
    irq_register(IRQ_VECTOR_ISA + COM1_IRQ, serial_handle_irq);
    ioapic_route_isa(COM1_IRQ, IRQ_VECTOR_ISA + COM1_IRQ);
    outb(COM1_PORT + 1, 0x01); // an interrupt for each byte received
}

struct tty *tty_get_serial() { return ttys0.output ? &ttys0 : nullptr; }
