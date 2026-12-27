#!/usr/bin/env python3
import sys

WORDS = 265
GUARD = 128

def arctan_inv(n, one):
    total, term, k, sign = 0, one // n, 1, 1
    while term:
        total += sign * (term // k)
        term //= n * n
        k += 2
        sign = -sign
    return total


def main():
    bits = 64 * WORDS + GUARD
    one = 1 << bits
    pi = 4 * (4 * arctan_inv(5, one) - arctan_inv(239, one))
    two_over_pi = (2 << (2 * bits)) // pi
    words = [(two_over_pi >> (bits - 64 * (k + 1))) & (2**64 - 1) for k in range(WORDS)]
    w = sys.stdout.write
    w('// Bits of 2/pi: word k holds bits 64k+1 .. 64k+64 after the point.\n')
    w('#include <stdint.h>\n\n')
    w('const uint64_t __two_over_pi[%d] = {\n' % WORDS)
    for i in range(0, WORDS, 3):
        w('    ' + ' '.join('0x%016xULL,' % x for x in words[i:i + 3]) + '\n')
    w('};\n')


main()
