#pragma once
#include <err.h>
#include <stdlib.h>
#include <string.h>

// A run of bytes that grows as it is added to. {} is an empty one.
struct buffer {
    char *data; // ends in a NUL that len does not count; nullptr until
                // something is added
    size_t len;
    size_t size;
};

static inline void add_bytes(struct buffer *buffer, const char *bytes,
                             size_t count) {
    size_t needed_size = buffer->len + count + 1;
    if (needed_size > buffer->size) {
        buffer->size = needed_size * 2;
        buffer->data = realloc(buffer->data, buffer->size);
        if (!buffer->data) {
            err(1, nullptr);
        }
    }
    memcpy(buffer->data + buffer->len, bytes, count);
    buffer->len += count;
    buffer->data[buffer->len] = '\0';
}

static inline void add_byte(struct buffer *buffer, char byte) {
    add_bytes(buffer, &byte, 1);
}

static inline void add_text(struct buffer *buffer, const char *text) {
    add_bytes(buffer, text, strlen(text));
}
