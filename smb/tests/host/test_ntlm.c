/* NTLMv2 tests. Values come from MS-NLMP section 4.2 (User/Domain/Password
 * example) plus structural round-trip checks. */
#include <stdio.h>
#include <string.h>

#include "../../src/auth/ntlmssp.h"
#include "../../include/smb_err.h"
#include "../../src/smb_wire.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void hexs(const uint8_t *d, uint32_t n, char *o)
{
    for (uint32_t i = 0; i < n; i++)
        sprintf(o + i * 2, "%02x", d[i]);
}

/* Target info from the spec example: NbDomainName "Domain", NbComputerName "Server", EOL */
static const uint8_t TI[] = {2, 0, 12, 0, 'D', 0, 'o', 0, 'm', 0, 'a', 0, 'i', 0, 'n', 0,
                             1, 0, 12, 0, 'S', 0, 'e', 0, 'r', 0, 'v', 0, 'e', 0, 'r', 0, 0, 0, 0, 0};

static void test_vectors(void)
{
    uint8_t nt[16], v2[16], resp[256], key[16];
    uint32_t rl;
    char h[128];
    smb_ntlm_challenge ch;
    uint8_t cc[8];
    memset(cc, 0xaa, 8);

    CHECK(smb_ntlm_nthash("Password", nt) == 0);
    hexs(nt, 16, h);
    CHECK(!strcmp(h, "a4f49c406510bdcab6824ee7c30fd852"));

    CHECK(smb_ntlmv2_hash(nt, "User", "Domain", v2) == 0);
    hexs(v2, 16, h);
    CHECK(!strcmp(h, "0c868a403bfd7a93a3001ef22ef02e3f"));

    memset(&ch, 0, sizeof ch);
    memcpy(ch.server_challenge, "\x01\x23\x45\x67\x89\xab\xcd\xef", 8);
    ch.target_info = TI;
    ch.target_info_len = sizeof TI;
    CHECK(smb_ntlmv2_response(v2, &ch, cc, 0, resp, sizeof resp, &rl, key) == 0);
    hexs(resp, 16, h);
    CHECK(!strcmp(h, "68cd0ab851e51c96aabc927bebef6a1c"));
    CHECK(rl == 16 + 28 + sizeof TI + 4);
}

static void test_messages(void)
{
    uint8_t msg[512], out[512], nt[16], v2[16], key[16], cc[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    smb_ntlm_challenge ch, parsed;
    smb_buf b;
    int n;

    n = smb_ntlm_build_negotiate(msg, sizeof msg);
    CHECK(n == 32 && !memcmp(msg, "NTLMSSP\0", 8) && msg[8] == 1);
    CHECK(smb_ntlm_build_negotiate(msg, 16) < 0);

    /* build a type 2 message by hand with a timestamp AV pair */
    uint8_t ti[] = {2, 0, 2, 0, 'D', 0, 7, 0, 8, 0, 9, 9, 9, 9, 9, 9, 9, 9, 0, 0, 0, 0};
    smb_buf_init(&b, msg, sizeof msg);
    smb_put_bytes(&b, "NTLMSSP\0", 8);
    smb_put32(&b, 2);
    smb_put16(&b, 0); smb_put16(&b, 0); smb_put32(&b, 56);
    smb_put32(&b, NTLM_FLAG_UNICODE | NTLM_FLAG_NTLM | NTLM_FLAG_TARGET_INFO | NTLM_FLAG_EXT_SESSEC);
    smb_put_bytes(&b, "\x11\x22\x33\x44\x55\x66\x77\x88", 8);
    smb_put_zero(&b, 8);
    smb_put16(&b, sizeof ti); smb_put16(&b, sizeof ti); smb_put32(&b, 56);
    smb_put_zero(&b, 8); /* version */
    smb_put_bytes(&b, ti, sizeof ti);
    CHECK(b.err == 0 && b.pos == 56 + sizeof ti);

    CHECK(smb_ntlm_parse_challenge(msg, b.pos, &parsed) == 0);
    CHECK(parsed.has_timestamp && parsed.timestamp == 0x0909090909090909ull);
    CHECK(parsed.target_info_len == sizeof ti);
    CHECK(!memcmp(parsed.server_challenge, "\x11\x22\x33\x44\x55\x66\x77\x88", 8));

    smb_ntlm_nthash("pw", nt);
    smb_ntlmv2_hash(nt, "alice", "WORK", v2);
    n = smb_ntlm_build_authenticate(out, sizeof out, &parsed, "alice", "WORK", "PS2", v2, cc, parsed.timestamp, key);
    CHECK(n > 64 && !memcmp(out, "NTLMSSP\0", 8) && out[8] == 3);

    /* every truncation of the type 2 message must fail cleanly */
    for (uint32_t cut = 0; cut < b.pos; cut++)
        CHECK(smb_ntlm_parse_challenge(msg, cut, &ch) < 0);

    /* wrong signature and wrong type */
    msg[0] = 'X';
    CHECK(smb_ntlm_parse_challenge(msg, b.pos, &ch) < 0);
    msg[0] = 'N';
    msg[8] = 3;
    CHECK(smb_ntlm_parse_challenge(msg, b.pos, &ch) < 0);
    msg[8] = 2;

    /* field offset pointing past the end */
    msg[44] = 0xff;
    CHECK(smb_ntlm_parse_challenge(msg, b.pos, &ch) < 0);
}

int main(void)
{
    test_vectors();
    test_messages();
    printf(fails ? "%d FAILED\n" : "ntlm: all passed\n", fails);
    return fails != 0;
}
