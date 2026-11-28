/* Spec vectors: FIPS 180-4 / 197, RFC 4231, RFC 4493. */
#include <stdio.h>
#include <string.h>

#include "../../src/crypto/crypto2.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static int unhex(const char *s, uint8_t *o)
{
    int n = 0;
    for (; s[0] && s[1]; s += 2, n++) {
        unsigned v;
        sscanf(s, "%2x", &v);
        o[n] = (uint8_t)v;
    }
    return n;
}

static int eq(const uint8_t *d, const char *want)
{
    uint8_t w[64];
    int n = unhex(want, w);
    return memcmp(d, w, (size_t)n) == 0;
}

int main(void)
{
    smb_sha256_ctx c;
    uint8_t d[32], key[16], in[64], msg[64];
    int n;

    smb_sha256_init(&c);
    smb_sha256_update(&c, "abc", 3);
    smb_sha256_final(&c, d);
    CHECK(eq(d, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    smb_sha256_init(&c);
    smb_sha256_final(&c, d);
    CHECK(eq(d, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));

    /* two-block message, fed in odd pieces */
    smb_sha256_init(&c);
    smb_sha256_update(&c, "abcdbcdecdefdefgefghfghighijhijk", 32);
    smb_sha256_update(&c, "ijkljklmklmnlmnomnopnopq", 24);
    smb_sha256_final(&c, d);
    CHECK(eq(d, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));

    smb_hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, d);
    CHECK(eq(d, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));

    unhex("000102030405060708090a0b0c0d0e0f", key);
    unhex("00112233445566778899aabbccddeeff", in);
    smb_aes128_encrypt(key, in, d);
    CHECK(eq(d, "69c4e0d86a7b0430d8cdb78070b4c55a"));

    unhex("2b7e151628aed2a6abf7158809cf4f3c", key);
    n = unhex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411"
              "e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710",
              msg);
    CHECK(n == 64);
    smb_aes_cmac(key, msg, 0, d);
    CHECK(eq(d, "bb1d6929e95937287fa37d129b756746"));
    smb_aes_cmac(key, msg, 16, d);
    CHECK(eq(d, "070a16b46b4d4144f79bdd9dd04a287c"));
    smb_aes_cmac(key, msg, 40, d);
    CHECK(eq(d, "dfa66747de9ae63030ca32611497c827"));
    smb_aes_cmac(key, msg, 64, d);
    CHECK(eq(d, "51f0bebf7e3b9d92fc49741779363cfe"));

    printf(fails ? "%d FAILED\n" : "crypto2: all passed\n", fails);
    return fails != 0;
}
