#include <string.h>

#include "crypto.h"

static uint32_t rol(uint32_t v, unsigned n) { return (v << n) | (v >> (32 - n)); }

static void block(uint32_t s[4], const uint8_t p[64])
{
    static const uint8_t o2[16] = {0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15};
    static const uint8_t o3[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
    static const uint8_t s1[4] = {3, 7, 11, 19}, s2[4] = {3, 5, 9, 13}, s3[4] = {3, 9, 11, 15};
    uint32_t x[16], v[4] = {s[0], s[1], s[2], s[3]};
    for (int i = 0; i < 16; i++)
        x[i] = (uint32_t)p[i * 4] | ((uint32_t)p[i * 4 + 1] << 8) | ((uint32_t)p[i * 4 + 2] << 16) | ((uint32_t)p[i * 4 + 3] << 24);
    for (int i = 0; i < 48; i++) {
        /* v[0] is the register being updated this step; rotate roles after. */
        uint32_t a = v[0], b = v[1], c = v[2], d = v[3], f, k, add, sh;
        if (i < 16) {
            f = (b & c) | (~b & d);
            k = (uint32_t)i;
            add = 0;
            sh = s1[i % 4];
        } else if (i < 32) {
            f = (b & c) | (b & d) | (c & d);
            k = o2[i - 16];
            add = 0x5a827999;
            sh = s2[i % 4];
        } else {
            f = b ^ c ^ d;
            k = o3[i - 32];
            add = 0x6ed9eba1;
            sh = s3[i % 4];
        }
        a = rol(a + f + x[k] + add, (unsigned)sh);
        v[0] = d;
        v[1] = a;
        v[2] = b;
        v[3] = c;
    }
    s[0] += v[0];
    s[1] += v[1];
    s[2] += v[2];
    s[3] += v[3];
}

void smb_md4_init(smb_md_ctx *c)
{
    c->s[0] = 0x67452301;
    c->s[1] = 0xefcdab89;
    c->s[2] = 0x98badcfe;
    c->s[3] = 0x10325476;
    c->len = 0;
    c->used = 0;
}

void smb_md4_update(smb_md_ctx *c, const void *data, uint32_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    c->len += n;
    while (n) {
        uint32_t k = 64 - c->used;
        if (k > n)
            k = n;
        memcpy(c->buf + c->used, p, k);
        c->used += k;
        p += k;
        n -= k;
        if (c->used == 64) {
            block(c->s, c->buf);
            c->used = 0;
        }
    }
}

void smb_md4_final(smb_md_ctx *c, uint8_t out[16])
{
    uint64_t bits = c->len * 8;
    uint8_t pad = 0x80, z = 0, lenb[8];
    smb_md4_update(c, &pad, 1);
    while (c->used != 56)
        smb_md4_update(c, &z, 1);
    for (int i = 0; i < 8; i++)
        lenb[i] = (uint8_t)(bits >> (8 * i));
    smb_md4_update(c, lenb, 8);
    for (int i = 0; i < 16; i++)
        out[i] = (uint8_t)(c->s[i / 4] >> (8 * (i % 4)));
}
