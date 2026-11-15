#ifndef WINE_MONO_TEST_SWITCH_H
#define WINE_MONO_TEST_SWITCH_H

/* libnx's SHA-256 context for a host build of source/wine_mono.c. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SHA256_HASH_SIZE 32

typedef struct
{
    uint32_t state[8];
    uint64_t length;
    unsigned char block[64];
    size_t used;
} Sha256Context;

static const uint32_t test_sha256_k[64] =
{
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define TEST_ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static inline void test_sha256_block( Sha256Context *c, const unsigned char *p )
{
    uint32_t w[64], s[8], t1, t2;
    int i;

    for (i = 0; i < 16; i++) w[i] = (uint32_t)p[i * 4] << 24 | p[i * 4 + 1] << 16 | p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (; i < 64; i++)
        w[i] = (TEST_ROR( w[i - 2], 17 ) ^ TEST_ROR( w[i - 2], 19 ) ^ (w[i - 2] >> 10)) + w[i - 7] +
               (TEST_ROR( w[i - 15], 7 ) ^ TEST_ROR( w[i - 15], 18 ) ^ (w[i - 15] >> 3)) + w[i - 16];
    memcpy( s, c->state, sizeof(s) );
    for (i = 0; i < 64; i++)
    {
        t1 = s[7] + (TEST_ROR( s[4], 6 ) ^ TEST_ROR( s[4], 11 ) ^ TEST_ROR( s[4], 25 )) +
             ((s[4] & s[5]) ^ (~s[4] & s[6])) + test_sha256_k[i] + w[i];
        t2 = (TEST_ROR( s[0], 2 ) ^ TEST_ROR( s[0], 13 ) ^ TEST_ROR( s[0], 22 )) +
             ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        memmove( s + 1, s, 7 * sizeof(s[0]) );
        s[4] += t1;
        s[0] = t1 + t2;
    }
    for (i = 0; i < 8; i++) c->state[i] += s[i];
}

static inline void sha256ContextCreate( Sha256Context *c )
{
    static const uint32_t initial[8] =
        { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };

    memset( c, 0, sizeof(*c) );
    memcpy( c->state, initial, sizeof(initial) );
}

static inline void sha256ContextUpdate( Sha256Context *c, const void *data, size_t size )
{
    const unsigned char *p = data;

    c->length += size;
    while (size)
    {
        size_t part = 64 - c->used < size ? 64 - c->used : size;

        memcpy( c->block + c->used, p, part );
        c->used += part;
        p += part;
        size -= part;
        if (c->used == 64) { test_sha256_block( c, c->block ); c->used = 0; }
    }
}

static inline void sha256ContextGetHash( Sha256Context *c, void *out )
{
    unsigned char *digest = out, pad = 0x80, length[8];
    uint64_t bits = c->length * 8;
    int i;

    for (i = 0; i < 8; i++) length[i] = bits >> (56 - 8 * i);
    sha256ContextUpdate( c, &pad, 1 );
    pad = 0;
    while (c->used != 56) sha256ContextUpdate( c, &pad, 1 );
    sha256ContextUpdate( c, length, 8 );
    for (i = 0; i < 32; i++) digest[i] = c->state[i / 4] >> (24 - 8 * (i % 4));
}

#endif
