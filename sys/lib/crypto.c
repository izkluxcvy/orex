#include <crypto.h>
#include <memcpy.h>
#include <memset.h>

static uint32_t rotate_right(uint32_t x, int count) {
    return x >> count | x << (32 - count);
}
static uint32_t rotate_left(uint32_t x, int count) {
    return x << count | x >> (32 - count);
}

// --- SHA-256 -----------------------------------------------------------------

static const uint32_t SHA256_CONSTANTS[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

static uint32_t read_big_endian(const uint8_t bytes[4]) {
    return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 |
           (uint32_t)bytes[2] << 8 | bytes[3];
}

static void write_big_endian(uint8_t bytes[4], uint32_t value) {
    for (int i = 0; i < 4; i++) {
        bytes[i] = (uint8_t)(value >> (24 - 8 * i));
    }
}

// The full block into the state.
static void sha256_mix_block(struct sha256 *hash) {
    // Build the message schedule: 16 words of the block, and 64 made from them
    uint32_t words[64];
    for (int i = 0; i < 16; i++) {
        words[i] = read_big_endian(hash->block + 4 * i);
    }
    for (int i = 16; i < 64; i++) {
        uint32_t near = words[i - 2], far = words[i - 15];
        uint32_t mixed_near =
            rotate_right(near, 17) ^ rotate_right(near, 19) ^ near >> 10;
        uint32_t mixed_far =
            rotate_right(far, 7) ^ rotate_right(far, 18) ^ far >> 3;
        words[i] = words[i - 16] + mixed_far + words[i - 7] + mixed_near;
    }

    // Do 64 rounds; the letters are the standard's
    uint32_t a = hash->state[0], b = hash->state[1], c = hash->state[2],
             d = hash->state[3];
    uint32_t e = hash->state[4], f = hash->state[5], g = hash->state[6],
             h = hash->state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t mixed_e =
            rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
        uint32_t mixed_a =
            rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
        uint32_t choice = (e & f) ^ (~e & g);
        uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        uint32_t added = h + mixed_e + choice + SHA256_CONSTANTS[i] + words[i];

        h = g;
        g = f;
        f = e;
        e = d + added;
        d = c;
        c = b;
        b = a;
        a = added + mixed_a + majority;
    }

    // Add them to the state
    hash->state[0] += a;
    hash->state[1] += b;
    hash->state[2] += c;
    hash->state[3] += d;
    hash->state[4] += e;
    hash->state[5] += f;
    hash->state[6] += g;
    hash->state[7] += h;
}

void sha256_start(struct sha256 *hash) {
    static const uint32_t FIRST_STATE[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372,
                                            0xa54ff53a, 0x510e527f, 0x9b05688c,
                                            0x1f83d9ab, 0x5be0cd19};
    memcpy(hash->state, FIRST_STATE, sizeof FIRST_STATE);
    hash->total_size = 0;
}

void sha256_add(struct sha256 *hash, const void *data, size_t size) {
    const uint8_t *next = data;
    while (size > 0) {
        size_t filled = hash->total_size % SHA256_BLOCK_SIZE;
        size_t space = SHA256_BLOCK_SIZE - filled;
        size_t count = size < space ? size : space;
        memcpy(hash->block + filled, next, count);
        hash->total_size += count;
        next += count;
        size -= count;
        if (count == space) {
            sha256_mix_block(hash);
        }
    }
}

void sha256_finish(struct sha256 *hash, uint8_t digest[SHA256_DIGEST_SIZE]) {
    // Pad with 0x80, zeros and the number of bits, up to the end of a block
    const size_t length_offset = SHA256_BLOCK_SIZE - 8;
    uint8_t padding[SHA256_BLOCK_SIZE + 8] = {0x80};
    uint64_t bit_count = hash->total_size * 8;
    size_t filled = hash->total_size % SHA256_BLOCK_SIZE;
    size_t end = filled < length_offset ? length_offset
                                        : SHA256_BLOCK_SIZE + length_offset;
    size_t size = end - filled;
    write_big_endian(padding + size, bit_count >> 32);
    write_big_endian(padding + size + 4, (uint32_t)bit_count);
    sha256_add(hash, padding, size + 8);

    // Write the digest, and leave nothing behind
    for (int i = 0; i < 8; i++) {
        write_big_endian(digest + 4 * i, hash->state[i]);
    }
    memset(hash, 0, sizeof *hash);
}

// --- ChaCha20 ----------------------------------------------------------------

static uint32_t read_little_endian(const uint8_t bytes[4]) {
    return bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 |
           (uint32_t)bytes[3] << 24;
}

static void write_little_endian(uint8_t bytes[4], uint32_t value) {
    for (int i = 0; i < 4; i++) {
        bytes[i] = (uint8_t)(value >> (8 * i));
    }
}

// Four of the 16 words mixed, chosen by their indices.
static void mix_quarter(uint32_t words[16], int ia, int ib, int ic, int id) {
    uint32_t a = words[ia], b = words[ib], c = words[ic], d = words[id];
    a += b, d = rotate_left(d ^ a, 16);
    c += d, b = rotate_left(b ^ c, 12);
    a += b, d = rotate_left(d ^ a, 8);
    c += d, b = rotate_left(b ^ c, 7);
    words[ia] = a, words[ib] = b, words[ic] = c, words[id] = d;
}

void chacha20_make_block(uint8_t out[CHACHA20_BLOCK_SIZE],
                         const uint8_t key[CHACHA20_KEY_SIZE], uint64_t counter,
                         uint64_t nonce) {
    // Set up the state: constants, key, counter, nonce
    // "expand 32-byte k"
    uint32_t state[16] = {0x61707865, 0x3320646e, 0x79622d32, 0x6b206574};
    for (int i = 0; i < 8; i++) {
        state[4 + i] = read_little_endian(key + 4 * i);
    }
    state[12] = (uint32_t)counter;
    state[13] = counter >> 32;
    state[14] = (uint32_t)nonce;
    state[15] = nonce >> 32;

    // Do 20 rounds, two at a time: the columns, then the diagonals
    uint32_t words[16];
    memcpy(words, state, sizeof words);
    for (int i = 0; i < 10; i++) {
        mix_quarter(words, 0, 4, 8, 12);
        mix_quarter(words, 1, 5, 9, 13);
        mix_quarter(words, 2, 6, 10, 14);
        mix_quarter(words, 3, 7, 11, 15);

        mix_quarter(words, 0, 5, 10, 15);
        mix_quarter(words, 1, 6, 11, 12);
        mix_quarter(words, 2, 7, 8, 13);
        mix_quarter(words, 3, 4, 9, 14);
    }

    // Add the state, and write it out
    for (int i = 0; i < 16; i++) {
        write_little_endian(out + 4 * i, words[i] + state[i]);
    }
}
