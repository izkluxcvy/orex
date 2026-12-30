#include <stdint.h>

#include <printf.h>
#include <tty.h>

#include "io.h"
#include "ioapic.h"
#include "irq.h"
#include "trap.h"

#define PS2_DATA   0x60
#define PS2_STATUS 0x64 // read
#define PS2_CMD    0x64 // write

#define STATUS_OUT_FULL 0x01
#define STATUS_IN_FULL  0x02

#define CMD_READ_CONFIG   0x20
#define CMD_WRITE_CONFIG  0x60
#define CMD_DISABLE_PORT2 0xa7
#define CMD_DISABLE_PORT1 0xad
#define CMD_ENABLE_PORT1  0xae

#define CONFIG_PORT1_IRQ   0x01
#define CONFIG_PORT1_CLOCK 0x10 // set = disabled
#define CONFIG_TRANSLATE   0x40

#define KBD_ENABLE_SCAN 0xf4

#define KBD_IRQ 1

#define SC_LSHIFT 0x2a
#define SC_RSHIFT 0x36
#define SC_CTRL   0x1d
#define SC_CAPS   0x3a
#define SC_EXT    0xe0
#define SC_BREAK  0x80

// clang-format off
static const char keymap[128] = {
    0,    27,  '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 0x7f, '\t',
    'q',  'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\r', 0,   'a',  's',
    'd',  'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0,  '\\', 'z', 'x', 'c',  'v',
    'b',  'n', 'm', ',', '.', '/', 0,   '*', 0,   ' ',
};
static const char keymap_shift[128] = {
    0,    27,  '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 0x7f, '\t',
    'Q',  'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\r', 0,   'A',  'S',
    'D',  'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0,   '|', 'Z', 'X', 'C',  'V',
    'B',  'N', 'M', '<', '>', '?', 0,   '*', 0,   ' ',
};
// clang-format on

static bool is_shift_down, is_ctrl_down, is_caps_on, next_is_extended;

// The keys that send sequences, as terminfo's "orex" has them.
static const char *get_sequence(bool is_extended, uint8_t code) {
    if (is_extended) {
        switch (code) {
        case 0x48:
            return "\033[A";
        case 0x50:
            return "\033[B";
        case 0x4d:
            return "\033[C";
        case 0x4b:
            return "\033[D";
        case 0x47:
            return "\033[1~";
        case 0x52:
            return "\033[2~";
        case 0x53:
            return "\033[3~";
        case 0x4f:
            return "\033[4~";
        case 0x49:
            return "\033[5~";
        case 0x51:
            return "\033[6~";
        case 0x1c:
            return "\r"; // the keypad's Enter
        case 0x35:
            return "/";
        }
        return nullptr;
    }
    switch (code) {
    case 0x3b:
        return "\033OP";
    case 0x3c:
        return "\033OQ";
    case 0x3d:
        return "\033OR";
    case 0x3e:
        return "\033OS";
    case 0x3f:
        return "\033[15~";
    case 0x40:
        return "\033[17~";
    case 0x41:
        return "\033[18~";
    case 0x42:
        return "\033[19~";
    case 0x43:
        return "\033[20~";
    case 0x44:
        return "\033[21~";
    case 0x57:
        return "\033[23~";
    case 0x58:
        return "\033[24~";
    }
    return nullptr;
}

static void wait_writable() {
    for (int i = 0; i < 100000 && (inb(PS2_STATUS) & STATUS_IN_FULL); i++) {
    }
}

static bool wait_readable() {
    for (int i = 0; i < 100000; i++) {
        if (inb(PS2_STATUS) & STATUS_OUT_FULL) {
            return true;
        }
    }
    return false;
}

static void send_command(uint8_t command) {
    wait_writable();
    outb(PS2_CMD, command);
}

// What a key with no sequence types, with Shift, Caps Lock and Ctrl as they
// are; 0 for none.
static char get_char(uint8_t code) {
    char c = (is_shift_down ? keymap_shift : keymap)[code];
    if (is_caps_on && c >= 'a' && c <= 'z') {
        c -= 'a' - 'A';
    } else if (is_caps_on && c >= 'A' && c <= 'Z') {
        c += 'a' - 'A';
    }
    return is_ctrl_down ? c & 0x1f : c; // Ctrl keeps the low 5 bits
}

static void handle_key(uint8_t scancode) {
    // E0: an extended key comes next
    if (scancode == SC_EXT) {
        next_is_extended = true;
        return;
    }
    bool is_extended = next_is_extended;
    next_is_extended = false;

    // Split pressed or released, and which key
    bool is_pressed = !(scancode & SC_BREAK);
    uint8_t code = scancode & ~SC_BREAK;

    // Shift and Ctrl: their state
    // E0 2A is a fake one
    if (!is_extended && (code == SC_LSHIFT || code == SC_RSHIFT)) {
        is_shift_down = is_pressed;
        return;
    }
    if (code == SC_CTRL) { // left, or right with the E0 prefix
        is_ctrl_down = is_pressed;
        return;
    }

    // Released: nothing more
    if (!is_pressed) {
        return;
    }

    // Send a sequence for special keys
    const char *sequence = get_sequence(is_extended, code);
    if (sequence) {
        for (; *sequence; sequence++) {
            tty_input(tty_get_fb(), *sequence);
        }
        return;
    }
    if (is_extended) {
        return;
    }

    // Flip Caps Lock
    if (code == SC_CAPS) {
        is_caps_on = !is_caps_on;
        return;
    }

    // Pass its character to the terminal
    char c = get_char(code);
    if (c) {
        tty_input(tty_get_fb(), c);
    }
}

static void ps2kbd_irq(struct trapframe *frame) {
    (void)frame;
    while (inb(PS2_STATUS) & STATUS_OUT_FULL) {
        handle_key(inb(PS2_DATA));
    }
}

void ps2kbd_init() {
    // Turn both ports off; drain the buffer
    send_command(CMD_DISABLE_PORT1);
    send_command(CMD_DISABLE_PORT2);
    while (inb(PS2_STATUS) & STATUS_OUT_FULL) {
        inb(PS2_DATA);
    }

    // Turn on interrupts and translation in the config
    send_command(CMD_READ_CONFIG);
    uint8_t config = wait_readable() ? inb(PS2_DATA) : 0;
    config |= CONFIG_PORT1_IRQ | CONFIG_TRANSLATE;
    config &= ~CONFIG_PORT1_CLOCK;
    send_command(CMD_WRITE_CONFIG);
    wait_writable();
    outb(PS2_DATA, config);

    // Turn port 1 on; start scanning
    send_command(CMD_ENABLE_PORT1);
    wait_writable();
    outb(PS2_DATA, KBD_ENABLE_SCAN);
    if (wait_readable()) {
        inb(PS2_DATA); // ack
    }

    // Register its interrupt
    irq_register(IRQ_VECTOR_ISA + KBD_IRQ, ps2kbd_irq);
    ioapic_route_isa(KBD_IRQ, IRQ_VECTOR_ISA + KBD_IRQ);
    printf("ps2kbd: initialized\n");
}
