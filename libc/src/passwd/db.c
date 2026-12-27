#include <stdio.h>
#include <string.h>

#include <dbfile.h>

int __db_fields(char *line, char *field[], int max) {
    int n = 0;
    for (char *p = line; n < max;) {
        field[n++] = p;
        p = strchr(p, ':');
        if (!p) {
            break;
        }
        *p++ = '\0';
    }
    return n;
}

int __db_line(FILE *f, char **line, size_t *cap) {
    ssize_t n = getline(line, cap, f);
    if (n < 0) {
        return -1;
    }
    if (n && (*line)[n - 1] == '\n') {
        (*line)[n - 1] = '\0';
    }
    return 0;
}

char *__db_copy(const char *s, char **buf, size_t *size) {
    size_t n = strlen(s) + 1;
    if (n > *size) {
        return nullptr;
    }
    char *out = memcpy(*buf, s, n);
    *buf += n;
    *size -= n;
    return out;
}
