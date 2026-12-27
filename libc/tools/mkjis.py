#!/usr/bin/env python3
import sys


def unicode_of(row, cell):
    try:
        s = bytes([0xa1 + row, 0xa1 + cell]).decode('euc_jp')
    except UnicodeDecodeError:
        return 0
    return ord(s) if len(s) == 1 else 0


def lines(items, per):
    for i in range(0, len(items), per):
        yield '    ' + ' '.join(items[i:i + per]) + '\n'


def main():
    table = [unicode_of(r, c) for r in range(94) for c in range(94)]
    rev = {}
    for j, u in enumerate(table):
        if u and u not in rev:
            rev[u] = j
    w = sys.stdout.write
    w("// JIS X 0208, from Python's euc_jp codec; do not edit.\n\n")
    w('#include <stdint.h>\n\n')
    w('// Row and cell (0-93 each) as row*94+cell to Unicode; 0 where there is none.\n')
    w('const uint16_t __jis0208[94 * 94] = {\n')
    w(''.join(lines(['0x%04x,' % u for u in table], 12)))
    w('};\n\n')
    w('// The other way, by Unicode: {Unicode, row*94+cell}.\n')
    w('const uint16_t __jis0208_rev[][2] = {\n')
    w(''.join(lines(['{0x%04x, %d},' % (u, rev[u]) for u in sorted(rev)], 6)))
    w('};\n')
    w('const unsigned __jis0208_rev_n = sizeof __jis0208_rev / sizeof __jis0208_rev[0];\n')


main()
