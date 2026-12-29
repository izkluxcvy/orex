#include <stddef.h>
#include <stdint.h>

#include <boot_info.h>
#include <console.h>
#include <kstring.h>
#include <printf.h>

#include "font8x16.h"
#include "pmap.h"

// The screen as a terminal: characters in cells, drawn on the framebuffer.

enum { PIXEL_FORMAT_RGB = 0, PIXEL_FORMAT_BGR = 1 };

#define MAX_COLS 256
#define MAX_ROWS 128
// Colours: 0 to 15 are the sixteen, and this one the default, of the text or of
// the background.
#define DEFAULT_COLOR 16

// Where the palette has the two defaults.
enum { PALETTE_DEFAULT_FG = 16, PALETTE_DEFAULT_BG = 17, PALETTE_SIZE = 18 };

struct cell {
    uint8_t ch, attr, fg, bg;
};

static uint32_t *fb;
static size_t pitch; // pixels per scanline, not bytes
static int cols, rows;
static struct cell screen[MAX_ROWS * MAX_COLS];
static uint32_t palette[PALETTE_SIZE];
static bool tab_stop[MAX_COLS];

static struct {
    int col, row;
    bool wrap_pending; // at the last column, a character written: the next one
                       // wraps
    uint8_t attr, fg, bg;
    int top, bottom; // the scrolling region, inclusive
    bool autowrap, cursor_on;
} term;

static uint32_t pack_color(size_t format, uint8_t r, uint8_t g, uint8_t b) {
    // Channels are stored in ascending byte order, so on little endian the
    // first channel lands in the low bits.
    if (format == PIXEL_FORMAT_BGR) {
        return ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    }
    return ((uint32_t)b << 16) | ((uint32_t)g << 8) | r;
}

static int clamp(int value, int low, int high) {
    if (value < low) {
        return low;
    }
    return value > high ? high : value;
}

static struct cell *get_cell(int row, int col) {
    return &screen[row * cols + col];
}

static struct cell make_blank(void) {
    return (struct cell){' ', 0, term.fg, term.bg};
} // bce

static void draw_cell(int row, int col) {
    // Get the cell's colors
    const struct cell *cell = get_cell(row, col);
    int fg_index = cell->fg == DEFAULT_COLOR ? PALETTE_DEFAULT_FG : cell->fg;
    int bg_index = cell->bg == DEFAULT_COLOR ? PALETTE_DEFAULT_BG : cell->bg;

    // Swap them at the cursor
    bool is_cursor = row == term.row && col == term.col && term.cursor_on;
    bool swapped = is_cursor;
    uint32_t fg = palette[swapped ? bg_index : fg_index];
    uint32_t bg = palette[swapped ? fg_index : bg_index];

    // Find the glyph, and where it goes
    uint8_t ch = cell->ch >= FONT8X16_FIRST && cell->ch <= FONT8X16_LAST
                     ? cell->ch
                     : '?';
    const uint8_t *glyph = font8x16[ch - FONT8X16_FIRST];
    uint32_t *dest =
        fb + (size_t)row * FONT8X16_H * pitch + (size_t)col * FONT8X16_W;

    // Draw 16 rows of 8 pixels
    for (int y = 0; y < FONT8X16_H; y++) {
        uint8_t bits = glyph[y];
        for (int x = 0; x < FONT8X16_W; x++) {
            dest[x] = (bits & (0x80 >> x)) ? fg : bg;
        }
        dest += pitch;
    }
}

static void draw_rows(int from, int to) {
    for (int row = from; row <= to; row++) {
        for (int col = 0; col < cols; col++) {
            draw_cell(row, col);
        }
    }
}

// The cursor is drawn as the cell reversed, so moving it redraws both.
static void move_cursor(int row, int col) {
    int old_row = term.row, old_col = term.col;
    term.row = clamp(row, 0, rows - 1);
    term.col = clamp(col, 0, cols - 1);
    term.wrap_pending = false;
    if (old_row < rows && old_col < cols) {
        draw_cell(old_row, old_col);
    }
    draw_cell(term.row, term.col);
}

static void clear_cells(int row, int from, int to) {
    for (int col = from; col <= to; col++) {
        *get_cell(row, col) = make_blank();
        draw_cell(row, col);
    }
}

static void clear_rows(int from, int to) {
    for (int row = from; row <= to; row++) {
        clear_cells(row, 0, cols - 1);
    }
}

// Rows of cells and of pixels moved to another place, the two of them allowed
// to overlap.
static void move_rows(int dest, int src, int count) {
    size_t row_pixels = pitch * FONT8X16_H;
    memmove(get_cell(dest, 0), get_cell(src, 0),
            (size_t)count * cols * sizeof(struct cell));
    memmove(fb + dest * row_pixels, fb + src * row_pixels,
            count * row_pixels * sizeof(*fb));
}

// Lines top..bottom move up by lines (down if lines < 0), blanks coming in.
static void scroll_region(int top, int bottom, int lines) {
    // Limit the distance to the region's height
    int height = bottom - top + 1;
    lines = clamp(lines, -height, height);
    if (lines == 0) {
        return;
    }

    // Take the cursor off first: the drawn one is pixels too, and would move
    // with them
    bool was_on = term.cursor_on;
    term.cursor_on = false;
    draw_cell(term.row, term.col);
    term.cursor_on = was_on;

    // Move the rows that stay; clear the others
    if (lines > 0) {
        move_rows(top, top + lines, height - lines);
        clear_rows(bottom - lines + 1, bottom);
    } else {
        move_rows(top - lines, top, height + lines);
        clear_rows(top, top - lines - 1);
    }
    draw_cell(term.row, term.col);
}

static void move_down(void) {
    if (term.row == term.bottom) {
        scroll_region(term.top, term.bottom, 1);
    } else if (term.row < rows - 1) {
        move_cursor(term.row + 1, term.col);
    }
}

static void put_glyph(uint8_t ch) {
    if (term.wrap_pending && term.autowrap) {
        move_cursor(term.row, 0);
        move_down();
    }
    *get_cell(term.row, term.col) =
        (struct cell){ch, term.attr, term.fg, term.bg};
    if (term.col == cols - 1) {
        term.wrap_pending =
            true; // as VT100's: the cursor stays, the wrap waits for the next
        draw_cell(term.row, term.col);
    } else {
        move_cursor(term.row, term.col + 1);
    }
}

static void reset_attributes(void) {
    term.attr = 0;
    term.fg = DEFAULT_COLOR;
    term.bg = DEFAULT_COLOR;
}

static void reset_terminal(void) {
    for (int col = 0; col < MAX_COLS; col++) {
        tab_stop[col] = col && col % 8 == 0;
    }
    reset_attributes();
    term.top = 0;
    term.bottom = rows - 1;
    term.autowrap = true;
    term.cursor_on = true;
}

static void handle_control(char c) {
    switch (c) {
    case '\n':
    case '\v':
    case '\f':
        move_down();
        break;
    case '\r':
        move_cursor(term.row, 0);
        break;
    case '\b':
        move_cursor(term.row, term.col - 1);
        break;
    case '\t': {
        int next = term.col + 1;
        while (next < cols - 1 && !tab_stop[next]) {
            next++;
        }
        move_cursor(term.row, next);
        break;
    }
    }
}

void console_putc(char c) {
    if (!fb) {
        return;
    }
    uint8_t ch = c;

    // Obey a control character; draw any other
    if (ch < 0x20 || ch == 0x7f) {
        handle_control(ch);
    } else {
        put_glyph(ch < 0x80 ? ch : '?');
    }
}

void console_get_size(int *row_count, int *col_count) {
    *row_count = fb ? rows : 24;
    *col_count = fb ? cols : 80;
}

void console_init(const struct framebuffer *info) {
    // Check for a framebuffer we can use
    size_t format = info->pixel_format;
    if (!info->base || info->width < FONT8X16_W || info->height < FONT8X16_H) {
        printf("console: no framebuffer\n");
        return;
    }
    if (format != PIXEL_FORMAT_RGB && format != PIXEL_FORMAT_BGR) {
        printf("console: unsupported pixel format %lu\n", format);
        return;
    }

    // Work out its size in characters
    pitch = info->pixels_per_scanline;
    cols = info->width / FONT8X16_W;
    rows = info->height / FONT8X16_H;
    cols = cols > MAX_COLS ? MAX_COLS : cols;
    rows = rows > MAX_ROWS ? MAX_ROWS : rows;

    // Make the palette
    static const uint8_t vga[16][3] = {
        {0x00, 0x00, 0x00}, {0xaa, 0x00, 0x00}, {0x00, 0xaa, 0x00},
        {0xaa, 0x55, 0x00}, {0x00, 0x00, 0xaa}, {0xaa, 0x00, 0xaa},
        {0x00, 0xaa, 0xaa}, {0xaa, 0xaa, 0xaa}, {0x55, 0x55, 0x55},
        {0xff, 0x55, 0x55}, {0x55, 0xff, 0x55}, {0xff, 0xff, 0x55},
        {0x55, 0x55, 0xff}, {0xff, 0x55, 0xff}, {0x55, 0xff, 0xff},
        {0xff, 0xff, 0xff},
    };
    for (int i = 0; i < 16; i++) {
        palette[i] = pack_color(format, vga[i][0], vga[i][1], vga[i][2]);
    }
    palette[PALETTE_DEFAULT_FG] = pack_color(format, 0xc0, 0xc0, 0xc0);
    palette[PALETTE_DEFAULT_BG] = pack_color(format, 0x00, 0x00, 0x00);

    // Clear the cells and the screen
    fb = phys_to_virt(info->base);
    reset_terminal();
    for (int row = 0; row < rows; row++) {
        for (int col = 0; col < cols; col++) {
            *get_cell(row, col) = make_blank();
        }
    }
    for (size_t i = 0; i < pitch * info->height; i++) {
        fb[i] = palette[PALETTE_DEFAULT_BG];
    }
    draw_rows(0, rows - 1);

    // Print here too
    printf_add_sink(console_putc);

    printf("console: initialized %lux%lu, %dx%d chars\n", info->width,
           info->height, cols, rows);
}
