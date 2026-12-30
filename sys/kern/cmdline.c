#include <cmdline.h>
#include <printf.h>

static char line[256];

void cmdline_init(const char *loader_line) {
    unsigned len = 0;
    for (; loader_line[len] && len < sizeof line - 1; len++) {
        line[len] = loader_line[len];
    }
    line[len] = 0;
    if (len) {
        printf("cmdline: %s\n", line);
    }
}

const char *cmdline_get() { return line; }

// What follows key at the start of word: "=" and a value, or the word's end.
// Null if the word is another.
static const char *match_key(const char *word, const char *key) {
    while (*key && *word == *key) {
        word++, key++;
    }
    bool is_match = !*key && (*word == '=' || *word == ' ' || !*word);
    return is_match ? word : nullptr;
}

// The word's rest from pos, cut short to fit out.
static void copy_word(char *out, unsigned size, const char *pos) {
    unsigned len = 0;
    for (; *pos && *pos != ' ' && len + 1 < size; pos++) {
        out[len++] = *pos;
    }
    if (size) {
        out[len] = 0;
    }
}

// The last one wins, as on Linux.
bool cmdline_find(const char *key, char *out, unsigned size) {
    bool is_found = false;
    for (const char *pos = line; *pos;) {
        // Go to the next word; compare it with the key
        while (*pos == ' ') {
            pos++;
        }
        const char *rest = match_key(pos, key);
        if (rest) {
            is_found = true;
            copy_word(out, size, *rest == '=' ? rest + 1 : rest);
        }

        // Skip to its end
        while (*pos && *pos != ' ') {
            pos++;
        }
    }
    return is_found;
}
