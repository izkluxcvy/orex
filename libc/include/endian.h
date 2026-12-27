#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#define LITTLE_ENDIAN 1234
#define BIG_ENDIAN    4321
#define BYTE_ORDER    LITTLE_ENDIAN

static inline uint16_t __bswap16(uint16_t x) { return __builtin_bswap16(x); }
static inline uint32_t __bswap32(uint32_t x) { return __builtin_bswap32(x); }
static inline uint64_t __bswap64(uint64_t x) { return __builtin_bswap64(x); }

#define htobe16(x) __bswap16(x)
#define htobe32(x) __bswap32(x)
#define htobe64(x) __bswap64(x)
#define be16toh(x) __bswap16(x)
#define be32toh(x) __bswap32(x)
#define be64toh(x) __bswap64(x)
#define htole16(x) ((uint16_t)(x))
#define htole32(x) ((uint32_t)(x))
#define htole64(x) ((uint64_t)(x))
#define le16toh(x) ((uint16_t)(x))
#define le32toh(x) ((uint32_t)(x))
#define le64toh(x) ((uint64_t)(x))

#ifdef __cplusplus
}
#endif
