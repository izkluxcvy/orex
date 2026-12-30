#pragma once

#include <stddef.h>
#include <stdint.h>

// SHA-256 (FIPS 180-4) and the ChaCha20 block function (RFC 8439), for the
// random pool.

#define SHA256_BLOCK_SIZE   64
#define SHA256_DIGEST_SIZE  32
#define CHACHA20_BLOCK_SIZE 64
#define CHACHA20_KEY_SIZE   32

struct sha256 {
    uint32_t state[8];
    uint64_t total_size; // of the data added so far
    uint8_t block[SHA256_BLOCK_SIZE];
};

void sha256_start(struct sha256 *hash);
void sha256_add(struct sha256 *hash, const void *data, size_t size);
void sha256_finish(struct sha256 *hash, uint8_t digest[SHA256_DIGEST_SIZE]);

// One block of key stream: which one is the counter's to say.
void chacha20_make_block(uint8_t out[CHACHA20_BLOCK_SIZE],
                         const uint8_t key[CHACHA20_KEY_SIZE], uint64_t counter,
                         uint64_t nonce);
