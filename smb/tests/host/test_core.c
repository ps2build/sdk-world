/* Host tests for the wire layer and crypto. Spec vectors are a stopgap until
 * ps2build has a test feature (PS2-207). */
#include <stdio.h>
#include <string.h>

#include "../../src/crypto/crypto.h"
#include "../../include/smb_err.h"
#include "../../src/smb_wire.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void hex(const uint8_t *d, char *o)
{
    for (int i = 0; i < 16; i++)
        sprintf(o + i * 2, "%02x", d[i]);
}

static void md(void (*init)(smb_md_ctx *), void (*upd)(smb_md_ctx *, const void *, uint32_t),
               void (*fin)(smb_md_ctx *, uint8_t *), const char *in, const char *want)
{
    smb_md_ctx c;
    uint8_t d[16];
    char h[33];
    init(&c);
    upd(&c, in, (uint32_t)strlen(in));
    fin(&c, d);
    hex(d, h);
    if (strcmp(h, want)) {
        printf("FAIL digest of \"%s\": got %s want %s\n", in, h, want);
        fails++;
    }
}

static void test_hashes(void)
{
    /* RFC 1320 / RFC 1321 appendix vectors */
    md(smb_md4_init, smb_md4_update, smb_md4_final, "", "31d6cfe0d16ae931b73c59d7e0c089c0");
    md(smb_md4_init, smb_md4_update, smb_md4_final, "abc", "a448017aaf21d8525fc10ae87aa6729d");
    md(smb_md4_init, smb_md4_update, smb_md4_final, "message digest", "d9130a8164549fe818874806e1c7014b");
    md(smb_md4_init, smb_md4_update, smb_md4_final,
       "12345678901234567890123456789012345678901234567890123456789012345678901234567890",
       "e33b4ddc9c38f2199c3e7b164fcc0536");
    md(smb_md5_init, smb_md5_update, smb_md5_final, "", "d41d8cd98f00b204e9800998ecf8427e");
    md(smb_md5_init, smb_md5_update, smb_md5_final, "abc", "900150983cd24fb0d6963f7d28e17f72");
    md(smb_md5_init, smb_md5_update, smb_md5_final, "message digest", "f96b697d7cb7938d525a2f31aaf161d0");
    md(smb_md5_init, smb_md5_update, smb_md5_final,
       "12345678901234567890123456789012345678901234567890123456789012345678901234567890",
       "57edf4a22be3c955ac49da2e2107b67a");

    /* RFC 2202 test cases 1 and 2 */
    uint8_t key[16], d[16];
    char h[33];
    memset(key, 0x0b, 16);
    smb_hmac_md5(key, 16, "Hi There", 8, d);
    hex(d, h);
    CHECK(!strcmp(h, "9294727a3638bb1c13f48ef8158bfc9d"));
    smb_hmac_md5("Jefe", 4, "what do ya want for nothing?", 28, d);
    hex(d, h);
    CHECK(!strcmp(h, "750c783e6ab0b503eaa86e310a5db738"));
}

static void test_wire(void)
{
    uint8_t mem[32];
    smb_buf b;
    smb_buf_init(&b, mem, sizeof mem);
    smb_put8(&b, 0xfe);
    smb_put16(&b, 0x1234);
    smb_put32(&b, 0xdeadbeef);
    smb_put64(&b, 0x0102030405060708ull);
    CHECK(b.err == 0 && b.pos == 15);
    CHECK(mem[1] == 0x34 && mem[2] == 0x12); /* little endian */
    CHECK(mem[3] == 0xef && mem[6] == 0xde);

    smb_buf r;
    smb_buf_init(&r, mem, b.pos);
    CHECK(smb_get8(&r) == 0xfe);
    CHECK(smb_get16(&r) == 0x1234);
    CHECK(smb_get32(&r) == 0xdeadbeef);
    CHECK(smb_get64(&r) == 0x0102030405060708ull);
    CHECK(r.err == 0 && smb_remaining(&r) == 0);

    /* truncated read latches an error and returns zeros */
    CHECK(smb_get32(&r) == 0);
    CHECK(r.err == SMB_ERR_PROTO);

    /* write overrun latches an error and writes nothing past cap */
    uint8_t small[3] = {0xaa, 0xaa, 0xaa};
    smb_buf w;
    smb_buf_init(&w, small, 3);
    smb_put32(&w, 0x01020304);
    CHECK(w.err == SMB_ERR_PROTO);
    CHECK(small[2] == 0xaa || small[2] == 0x03);
}

int main(void)
{
    test_hashes();
    test_wire();
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
