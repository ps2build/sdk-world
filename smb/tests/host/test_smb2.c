#include <stdio.h>
#include <string.h>

#include "../../src/smb2/smb2.h"
#include "../../include/smb_err.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void test_header(void)
{
    uint8_t mem[64];
    smb_buf b;
    smb2_hdr h, g;
    memset(&h, 0, sizeof h);
    h.command = SMB2_READ;
    h.credit_charge = 3;
    h.credits = 31;
    h.flags = SMB2_FLAGS_SIGNED;
    h.message_id = 0x1122334455667788ull;
    h.tree_id = 7;
    h.session_id = 0xaabbccddeeff0011ull;
    memset(h.signature, 0x5a, 16);

    smb_buf_init(&b, mem, sizeof mem);
    smb2_put_header(&b, &h);
    CHECK(b.err == 0 && b.pos == SMB2_HDR_SIZE);
    /* fixed byte layout from MS-SMB2 2.2.1.2 */
    CHECK(mem[0] == 0xFE && mem[1] == 'S' && mem[4] == 64 && mem[5] == 0);
    CHECK(mem[12] == SMB2_READ);
    CHECK(mem[24] == 0x88 && mem[31] == 0x11); /* MessageId at 24 */
    CHECK(mem[36] == 7);                        /* TreeId at 36 */
    CHECK(mem[40] == 0x11 && mem[47] == 0xaa);  /* SessionId at 40 */
    CHECK(mem[48] == 0x5a);                     /* Signature at 48 */

    smb_buf_init(&b, mem, sizeof mem);
    CHECK(smb2_get_header(&b, &g) == 0);
    CHECK(g.command == SMB2_READ && g.message_id == h.message_id && g.session_id == h.session_id);
    CHECK(g.credit_charge == 3 && g.credits == 31 && g.tree_id == 7 && !memcmp(g.signature, h.signature, 16));

    for (uint32_t cut = 0; cut < 64; cut++) {
        smb_buf_init(&b, mem, cut);
        CHECK(smb2_get_header(&b, &g) < 0);
    }
    mem[0] = 0xFF; /* SMB1 id */
    smb_buf_init(&b, mem, sizeof mem);
    CHECK(smb2_get_header(&b, &g) < 0);
    mem[0] = 0xFE;
    mem[4] = 65;
    smb_buf_init(&b, mem, sizeof mem);
    CHECK(smb2_get_header(&b, &g) < 0);
}

static void test_negotiate(void)
{
    uint8_t mem[256], guid[16] = {0};
    uint16_t d[] = {SMB2_DIALECT_202, SMB2_DIALECT_210, SMB2_DIALECT_300, SMB2_DIALECT_302};
    smb_buf b;
    smb2_negotiate_rsp r;

    smb_buf_init(&b, mem, sizeof mem);
    smb2_put_negotiate_req(&b, d, 4, SMB2_SIGNING_ENABLED, 0, guid);
    CHECK(b.err == 0 && b.pos == 36 + 8);
    CHECK(mem[0] == 36 && mem[2] == 4 && mem[4] == SMB2_SIGNING_ENABLED);
    CHECK(mem[36] == 0x02 && mem[37] == 0x02); /* 0x0202 little endian */

    /* hand-built response with a 5 byte security blob right after the fixed body */
    uint8_t msg[256];
    smb_buf w;
    smb2_hdr h;
    memset(&h, 0, sizeof h);
    h.command = SMB2_NEGOTIATE;
    h.flags = SMB2_FLAGS_SERVER_TO_REDIR;
    smb_buf_init(&w, msg, sizeof msg);
    smb2_put_header(&w, &h);
    smb_put16(&w, 65);
    smb_put16(&w, SMB2_SIGNING_ENABLED);
    smb_put16(&w, SMB2_DIALECT_210);
    smb_put16(&w, 0);
    smb_put_zero(&w, 16);
    smb_put32(&w, 0x7);
    smb_put32(&w, 65536);
    smb_put32(&w, 1048576);
    smb_put32(&w, 2097152);
    smb_put64(&w, 0x01d0000000000000ull);
    smb_put64(&w, 0);
    smb_put16(&w, 128);
    smb_put16(&w, 5);
    smb_put32(&w, 0);
    smb_put_bytes(&w, "\x60\x03\x06\x01\x05", 5);
    CHECK(w.err == 0 && w.pos == 64 + 64 + 5);

    smb_buf rb;
    smb2_hdr g;
    smb_buf_init(&rb, msg, w.pos);
    CHECK(smb2_get_header(&rb, &g) == 0);
    CHECK(smb2_get_negotiate_rsp(&rb, msg, w.pos, &r) == 0);
    CHECK(r.dialect == SMB2_DIALECT_210 && r.max_read == 1048576 && r.max_write == 2097152);
    CHECK(r.security_blob_len == 5 && r.security_blob == msg + 128 && r.security_blob[0] == 0x60);

    /* truncations after the header must fail, never read out of range */
    for (uint32_t cut = 64; cut < w.pos; cut++) {
        smb_buf t;
        smb_buf_init(&t, msg, cut);
        smb2_get_header(&t, &g);
        CHECK(smb2_get_negotiate_rsp(&t, msg, cut, &r) < 0);
    }
    /* blob offset inside the fixed body is rejected */
    msg[64 + 56] = 100;
    smb_buf_init(&rb, msg, w.pos);
    smb2_get_header(&rb, &g);
    CHECK(smb2_get_negotiate_rsp(&rb, msg, w.pos, &r) < 0);
}

static void test_session_tree(void)
{
    uint8_t mem[256];
    smb_buf b, r;
    smb2_session_setup_rsp s;
    smb2_tree_connect_rsp tc;

    smb_buf_init(&b, mem, sizeof mem);
    smb2_put_session_setup_req(&b, SMB2_SIGNING_ENABLED, (const uint8_t *)"NTLMSSP", 7);
    CHECK(b.err == 0 && b.pos == 24 + 7);
    CHECK(mem[0] == 25 && mem[3] == SMB2_SIGNING_ENABLED);
    CHECK(mem[12] == 88 && mem[14] == 7); /* offset 64+24, length 7 */
    CHECK(!memcmp(mem + 24, "NTLMSSP", 7));

    /* response: 2 byte flags, blob right after the 8 byte fixed part */
    uint8_t msg[128];
    smb_buf w;
    smb2_hdr h;
    memset(&h, 0, sizeof h);
    smb_buf_init(&w, msg, sizeof msg);
    smb2_put_header(&w, &h);
    smb_put16(&w, 9);
    smb_put16(&w, SMB2_SESSION_FLAG_GUEST);
    smb_put16(&w, 72);
    smb_put16(&w, 3);
    smb_put_bytes(&w, "abc", 3);
    smb_buf_init(&r, msg, w.pos);
    CHECK(smb2_get_header(&r, &h) == 0);
    CHECK(smb2_get_session_setup_rsp(&r, msg, w.pos, &s) == 0);
    CHECK(s.session_flags == SMB2_SESSION_FLAG_GUEST && s.security_blob == msg + 72 && s.security_blob_len == 3);
    for (uint32_t cut = 64; cut < w.pos; cut++) {
        smb_buf_init(&r, msg, cut);
        smb2_get_header(&r, &h);
        CHECK(smb2_get_session_setup_rsp(&r, msg, cut, &s) < 0);
    }
    smb_buf_init(&b, mem, sizeof mem);
    CHECK(smb2_put_tree_connect_req(&b, "\\\\nas\\Shared") == 0);
    CHECK(mem[0] == 9 && mem[4] == 72 && mem[6] == 24); /* 12 chars */
    CHECK(mem[8] == '\\' && mem[9] == 0 && mem[10] == '\\' && mem[12] == 'n' && b.pos == 8 + 24);
    smb_buf_init(&b, mem, sizeof mem);
    CHECK(smb2_put_tree_connect_req(&b, "\\\\h\xc3\xa9") == 0); /* U+00E9 */
    CHECK(mem[6] == 8 && mem[14] == 0xe9 && mem[15] == 0);
    smb_buf_init(&b, mem, sizeof mem);
    CHECK(smb2_put_tree_connect_req(&b, "") < 0);
    CHECK(smb2_put_tree_connect_req(&b, "\xc3") < 0);
    smb_buf_init(&b, mem, 12);
    CHECK(smb2_put_tree_connect_req(&b, "\\\\nas\\Shared") < 0);

    smb_buf_init(&w, msg, sizeof msg);
    smb_put16(&w, 16);
    smb_put8(&w, SMB2_SHARE_DISK);
    smb_put8(&w, 0);
    smb_put32(&w, 0x30);
    smb_put32(&w, 0x8);
    smb_put32(&w, 0x1f01ff);
    smb_buf_init(&r, msg, w.pos);
    CHECK(smb2_get_tree_connect_rsp(&r, &tc) == 0);
    CHECK(tc.share_type == SMB2_SHARE_DISK && tc.share_flags == 0x30 && tc.maximal_access == 0x1f01ff);
    for (uint32_t cut = 0; cut < w.pos; cut++) {
        smb_buf_init(&r, msg, cut);
        CHECK(smb2_get_tree_connect_rsp(&r, &tc) < 0);
    }
    msg[0] = 15;
    smb_buf_init(&r, msg, w.pos);
    CHECK(smb2_get_tree_connect_rsp(&r, &tc) < 0);
}

static void test_signing(void)
{
    uint8_t sk[16], k3[16], k2[16], m[100], orig[100];
    smb_buf b;
    smb2_hdr h;
    uint16_t dialects[] = {SMB2_DIALECT_210, SMB2_DIALECT_302};
    int d;

    memset(sk, 0x11, 16);
    CHECK(smb2_derive_signing_key(SMB2_DIALECT_210, sk, k2) == 0 && !memcmp(k2, sk, 16));
    CHECK(smb2_derive_signing_key(SMB2_DIALECT_302, sk, k3) == 0 && memcmp(k3, sk, 16));
    CHECK(smb2_derive_signing_key(SMB2_DIALECT_311, sk, k3) < 0);

    memset(&h, 0, sizeof h);
    h.command = SMB2_TREE_CONNECT;
    h.message_id = 5;
    smb_buf_init(&b, m, sizeof m);
    smb2_put_header(&b, &h);
    smb_put_bytes(&b, "0123456789012345678901234567890123", 35);
    memcpy(orig, m, b.pos);

    for (d = 0; d < 2; d++) {
        uint8_t key[16];
        uint32_t len = b.pos, i;
        smb2_derive_signing_key(dialects[d], sk, key);
        memcpy(m, orig, len);
        CHECK(smb2_verify(dialects[d], key, m, len) < 0); /* unsigned */
        CHECK(smb2_sign(dialects[d], key, m, len) == 0);
        CHECK(m[16] & SMB2_FLAGS_SIGNED);
        CHECK(smb2_verify(dialects[d], key, m, len) == 0);
        for (i = 0; i < len; i++) {
            uint8_t save = m[i];
            m[i] ^= 0x01;
            if (i == 16)
                m[i] |= SMB2_FLAGS_SIGNED;
            CHECK(smb2_verify(dialects[d], key, m, len) != 0 || i == 16);
            m[i] = save;
        }
        key[0] ^= 1;
        CHECK(smb2_verify(dialects[d], key, m, len) < 0);
    }
    CHECK(smb2_sign(SMB2_DIALECT_210, sk, m, 10) < 0);
}

static void test_interim(void)
{
    uint8_t m[SMB2_HDR_SIZE];
    smb2_hdr h;
    smb_buf b;

    memset(&h, 0, sizeof h);
    h.command = SMB2_WRITE;
    h.status = SMB2_STATUS_PENDING;
    h.flags = SMB2_FLAGS_SERVER_TO_REDIR | SMB2_FLAGS_ASYNC;
    smb_buf_init(&b, m, sizeof m);
    smb2_put_header(&b, &h);
    CHECK(smb2_is_interim(m, sizeof m));
    CHECK(!smb2_is_interim(m, sizeof m - 1));
    m[16] &= (uint8_t)~SMB2_FLAGS_ASYNC;
    CHECK(!smb2_is_interim(m, sizeof m));
    m[16] |= SMB2_FLAGS_ASYNC;
    m[8] = 0;
    CHECK(!smb2_is_interim(m, sizeof m));
    m[8] = 3;
    m[0] = 0;
    CHECK(!smb2_is_interim(m, sizeof m));
}

int main(void)
{
    test_interim();
    test_header();
    test_negotiate();
    test_session_tree();
    test_signing();
    printf(fails ? "%d FAILED\n" : "smb2: all passed\n", fails);
    return fails != 0;
}
