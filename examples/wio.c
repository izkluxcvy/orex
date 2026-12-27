#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <wchar.h>

int main() {
    setlocale(LC_ALL, "C.UTF-8");
    wprintf(L"[%ls] [%5lc] [%-6ls] [%d]\n", L"日本語", L'字', L"abc", 123);

    wchar_t line[64];
    wprintf(L"type a line: ");
    fflush(stdout);
    if (fgetws(line, 64, stdin)) {
        size_t n = wcslen(line);
        wprintf(L"%zu chars, %d columns: %ls", n, wcswidth(line, n - 1), line);
    }

    wchar_t buf[32];
    int r = swprintf(buf, 32, L"%ls-%03d", L"番号", 7);
    wprintf(L"swprintf returned %d: %ls\n", r, buf);
    int a;
    wchar_t word[8];
    swscanf(L"  123 漢字かな", L"%d %7ls", &a, word);
    wprintf(L"swscanf read %d and %ls\n", a, word);

    struct tm tm = {.tm_year = 126, .tm_mon = 9, .tm_mday = 1, .tm_wday = 4};
    wcsftime(buf, 32, L"%Y年%m月%d日 (%a)", &tm);
    wprintf(L"wcsftime: %ls\n", buf);

    wchar_t *mem;
    size_t size;
    FILE *f = open_wmemstream(&mem, &size);
    fwprintf(f, L"%ls%ls", L"ワイド", L"文字");
    fclose(f);
    wprintf(L"open_wmemstream: %zu chars, %ls\n", size, mem);
    free(mem);
    return 0;
}
