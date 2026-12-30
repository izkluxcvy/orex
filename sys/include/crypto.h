#pragma once

#include <stddef.h>
#include <stdint.h>

#define SHA256_DIGEST_SIZE 32

struct sha256 {
    uint32_t h[8];
    uint64_t len;
    uint8_t buf[64];
    size_t n;
};

void sha256_start(struct sha256 *c);
void sha256_add(struct sha256 *c, const void *data, size_t n);
void sha256_finish(struct sha256 *c, uint8_t out[SHA256_DIGEST_SIZE]);

void chacha20_block(const uint8_t key[32], uint64_t counter, uint64_t nonce,
                    uint8_t out[64]);
