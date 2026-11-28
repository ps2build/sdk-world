#include <string.h>

#include "crypto2.h"

static uint8_t sbox[256];
static int sbox_ready;

static uint8_t xtime(uint8_t x)
{
    return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0));
}

/* S-box from its definition: multiplicative inverse in GF(2^8) then the affine map. */
static void make_sbox(void)
{
    uint8_t p = 1, q = 1;
    do {
        uint8_t x;
        p = (uint8_t)(p ^ xtime(p)); /* p *= 3 */
        q ^= (uint8_t)(q << 1);      /* q /= 3 */
        q ^= (uint8_t)(q << 2);
        q ^= (uint8_t)(q << 4);
        if (q & 0x80)
            q ^= 0x09;
        x = (uint8_t)(q ^ ((q << 1) | (q >> 7)) ^ ((q << 2) | (q >> 6)) ^ ((q << 3) | (q >> 5)) ^
                      ((q << 4) | (q >> 4)));
        sbox[p] = (uint8_t)(x ^ 0x63);
    } while (p != 1);
    sbox[0] = 0x63;
    sbox_ready = 1;
}

void smb_aes128_encrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    uint8_t rk[176], s[16], rcon = 1;
    int i, r;
    if (!sbox_ready)
        make_sbox();
    memcpy(rk, key, 16);
    for (i = 16; i < 176; i += 4) {
        uint8_t t[4];
        memcpy(t, rk + i - 4, 4);
        if (i % 16 == 0) {
            uint8_t k = t[0];
            t[0] = (uint8_t)(sbox[t[1]] ^ rcon);
            t[1] = sbox[t[2]];
            t[2] = sbox[t[3]];
            t[3] = sbox[k];
            rcon = xtime(rcon);
        }
        for (r = 0; r < 4; r++)
            rk[i + r] = (uint8_t)(rk[i + r - 16] ^ t[r]);
    }
    for (i = 0; i < 16; i++)
        s[i] = (uint8_t)(in[i] ^ rk[i]);
    for (r = 1; r <= 10; r++) {
        uint8_t t[16];
        for (i = 0; i < 16; i++)
            t[i] = sbox[s[i]];
        /* ShiftRows: state is column-major */
        for (i = 0; i < 16; i++)
            s[i] = t[(i + 4 * (i % 4)) % 16];
        if (r != 10) {
            for (i = 0; i < 16; i += 4) {
                uint8_t a0 = s[i], a1 = s[i + 1], a2 = s[i + 2], a3 = s[i + 3];
                uint8_t all = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);
                s[i] = (uint8_t)(a0 ^ all ^ xtime((uint8_t)(a0 ^ a1)));
                s[i + 1] = (uint8_t)(a1 ^ all ^ xtime((uint8_t)(a1 ^ a2)));
                s[i + 2] = (uint8_t)(a2 ^ all ^ xtime((uint8_t)(a2 ^ a3)));
                s[i + 3] = (uint8_t)(a3 ^ all ^ xtime((uint8_t)(a3 ^ a0)));
            }
        }
        for (i = 0; i < 16; i++)
            s[i] ^= rk[r * 16 + i];
    }
    memcpy(out, s, 16);
}

static void dbl(uint8_t b[16])
{
    int i, carry = b[0] >> 7;
    for (i = 0; i < 15; i++)
        b[i] = (uint8_t)((b[i] << 1) | (b[i + 1] >> 7));
    b[15] = (uint8_t)(b[15] << 1);
    if (carry)
        b[15] ^= 0x87;
}

void smb_aes_cmac(const uint8_t key[16], const void *data, uint32_t n, uint8_t out[16])
{
    const uint8_t *p = data;
    uint8_t k1[16], k2[16], x[16], last[16];
    uint32_t blocks = (n + 15) / 16, i;
    int j, full;

    memset(k1, 0, 16);
    smb_aes128_encrypt(key, k1, k1);
    dbl(k1);
    memcpy(k2, k1, 16);
    dbl(k2);

    if (blocks == 0) {
        blocks = 1;
        full = 0;
    } else {
        full = (n % 16) == 0;
    }
    memset(x, 0, 16);
    for (i = 0; i + 1 < blocks; i++) {
        for (j = 0; j < 16; j++)
            x[j] ^= p[i * 16 + j];
        smb_aes128_encrypt(key, x, x);
    }
    memset(last, 0, 16);
    if (full) {
        memcpy(last, p + (blocks - 1) * 16, 16);
        for (j = 0; j < 16; j++)
            last[j] ^= k1[j];
    } else {
        uint32_t rem = n - (blocks - 1) * 16;
        if (rem)
            memcpy(last, p + (blocks - 1) * 16, rem);
        last[rem] = 0x80;
        for (j = 0; j < 16; j++)
            last[j] ^= k2[j];
    }
    for (j = 0; j < 16; j++)
        x[j] ^= last[j];
    smb_aes128_encrypt(key, x, out);
}
