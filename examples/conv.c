#include <errno.h>
#include <iconv.h>
#include <stdio.h>
#include <string.h>

static void show(const char *code, const char *text) {
    iconv_t to = iconv_open(code, "UTF-8");
    iconv_t back = iconv_open("UTF-8", code);
    char buf[64], again[64];
    char *in = (char *)text;
    char *out = buf;
    size_t inleft = strlen(text);
    size_t outleft = sizeof(buf);
    size_t r = iconv(to, &in, &inleft, &out, &outleft);
    int e = errno;
    iconv(to, nullptr, nullptr, &out, &outleft);
    size_t n = sizeof(buf) - outleft;
    printf("%-18s", code);
    for (size_t i = 0; i < n; i++) {
        printf("%02x", (unsigned char)buf[i]);
    }
    in = buf;
    inleft = n;
    out = again;
    outleft = sizeof(again) - 1;
    iconv(back, &in, &inleft, &out, &outleft);
    *out = 0;
    printf(" -> %s", again);
    if (r == (size_t)-1) {
        printf(" (stopped: %s)", strerror(e));
    } else if (r) {
        printf(" (%zu irreversible)", r);
    }
    printf("\n");
    iconv_close(to);
    iconv_close(back);
}

int main() {
    const char *text = "Aかな漢字ｱ";
    show("EUC-JP", text);
    show("SHIFT_JIS", text);
    show("ISO-2022-JP", text);
    show("UTF-16", text);
    show("ASCII//TRANSLIT", text);
    iconv_t a = iconv_open("ASCII", "UTF-8");
    char *in = (char *)text;
    char buf[16];
    char *out = buf;
    size_t inleft = strlen(text);
    size_t outleft = sizeof(buf);
    if (iconv(a, &in, &inleft, &out, &outleft) == (size_t)-1) {
        perror("ASCII without //TRANSLIT");
    }
    return 0;
}
