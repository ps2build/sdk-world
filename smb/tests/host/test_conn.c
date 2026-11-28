#include <stdio.h>
#include <string.h>

#include "../../include/smb.h"
#include "../../src/smb2/smb2.h"
#include "../../src/smb2/smb2_file.h"

static int fails;
#define CHECK(c)                                                              \
    do {                                                                      \
        if (!(c)) {                                                           \
            printf("FAIL line %d: %s\n", __LINE__, #c);                       \
            fails++;                                                          \
        }                                                                     \
    } while (0)

typedef struct {
    const uint8_t *reply; /* bytes served to recv */
    uint32_t reply_len, pos;
    int send_rc;          /* 0 = accept everything, else returned by send */
    int recv_mode;        /* 0 normal, 1 return 0 (timeout) with clock jump, 2 claim more than asked, 3 error */
    uint32_t clock, sent, recv_calls;
} sx;

static int x_send(void *ctx, const void *buf, uint32_t len, uint32_t t)
{
    sx *s = ctx;
    (void)buf;
    (void)t;
    if (s->send_rc)
        return s->send_rc;
    s->sent += len;
    return (int)len;
}

static int x_recv(void *ctx, void *buf, uint32_t len, uint32_t t)
{
    sx *s = ctx;
    uint32_t n;
    s->recv_calls++;
    switch (s->recv_mode) {
        case 1: s->clock += t; return 0;
        case 2: return (int)len + 1;
        case 3: return SMB_ERR_IO;
        default: break;
    }
    n = s->reply_len - s->pos;
    if (n > len)
        n = len;
    if (!n) {
        s->clock += t;
        return 0;
    }
    memcpy(buf, s->reply + s->pos, n);
    s->pos += n;
    return (int)n;
}

static uint32_t x_now(void *ctx)
{
    return ((sx *)ctx)->clock;
}

static void x_rand(void *ctx, void *buf, uint32_t n)
{
    (void)ctx;
    memset(buf, 0x5a, n);
}

static const smb_xport XP = {x_send, x_recv, x_now, x_rand};

static int connect_with(sx *s)
{
    smb_conn *c = NULL;
    int rc = smb_connect(&c, &XP, s, SMB_DIALECT_AUTO);
    if (rc == 0)
        smb_disconnect(c);
    else
        CHECK(c == NULL);
    return rc;
}

static void test_transport(void)
{
    static const uint8_t bad_type[] = {1, 0, 0, 64};
    static const uint8_t too_short[] = {0, 0, 0, 10, 0, 0, 0, 0, 0, 0};
    static const uint8_t too_long[] = {0, 0xff, 0xff, 0xff};
    static const uint8_t junk_hdr[68] = {0, 0, 0, 64};
    sx s;

    memset(&s, 0, sizeof s);
    CHECK(connect_with(&s) == SMB_ERR_TIMEOUT);
    CHECK(s.sent > 64);
    CHECK(s.clock >= SMB_TIMEOUT_MS && s.clock < 2 * SMB_TIMEOUT_MS);

    memset(&s, 0, sizeof s);
    s.recv_mode = 1;
    CHECK(connect_with(&s) == SMB_ERR_TIMEOUT);

    memset(&s, 0, sizeof s);
    s.recv_mode = 2;
    CHECK(connect_with(&s) == SMB_ERR_IO);

    memset(&s, 0, sizeof s);
    s.recv_mode = 3;
    CHECK(connect_with(&s) == SMB_ERR_IO);

    memset(&s, 0, sizeof s);
    s.send_rc = SMB_ERR_IO;
    CHECK(connect_with(&s) == SMB_ERR_IO);

    memset(&s, 0, sizeof s);
    s.send_rc = 0;
    {
        sx t;
        memset(&t, 0, sizeof t);
        t.reply = bad_type;
        t.reply_len = sizeof bad_type;
        CHECK(connect_with(&t) == SMB_ERR_PROTO);
        t.pos = 0;
        t.reply = too_short;
        t.reply_len = sizeof too_short;
        CHECK(connect_with(&t) == SMB_ERR_PROTO);
        t.pos = 0;
        t.reply = too_long;
        t.reply_len = sizeof too_long;
        CHECK(connect_with(&t) == SMB_ERR_PROTO);
        t.pos = 0;
        t.reply = junk_hdr;
        t.reply_len = sizeof junk_hdr;
        CHECK(connect_with(&t) == SMB_ERR_PROTO);
    }
}

static void test_args(void)
{
    sx s;
    smb_conn *c = (smb_conn *)1;
    smb_xport bad = XP;

    memset(&s, 0, sizeof s);
    CHECK(smb_connect(&c, &XP, &s, SMB_DIALECT_1) == SMB_ERR_TIMEOUT);
    CHECK(c == NULL);
    bad.random = NULL;
    CHECK(smb_connect(&c, &bad, &s, SMB_DIALECT_AUTO) == SMB_ERR_INVAL);
    CHECK(smb_connect(NULL, &XP, &s, SMB_DIALECT_AUTO) == SMB_ERR_INVAL);
    CHECK(smb_dialect_code(NULL) == 0);
    smb_disconnect(NULL);
}

static void test_status(void)
{
    CHECK(smb2_status_to_err(0xC0000034u) == SMB_ERR_NOTFOUND);
    CHECK(smb2_status_to_err(0xC000003Au) == SMB_ERR_NOTFOUND);
    CHECK(smb2_status_to_err(0xC0000022u) == SMB_ERR_ACCESS);
    CHECK(smb2_status_to_err(0xC0000043u) == SMB_ERR_ACCESS);
    CHECK(smb2_status_to_err(0xC000006Du) == SMB_ERR_AUTH);
    CHECK(smb2_status_to_err(0xC000006Au) == SMB_ERR_AUTH);
    CHECK(smb2_status_to_err(0xC0000002u) == SMB_ERR_UNSUPPORTED);
    CHECK(smb2_status_to_err(0xC000000Du) == SMB_ERR_INVAL);
    CHECK(smb2_status_to_err(0xC0000035u) == SMB_ERR_EXISTS);
    CHECK(smb2_status_to_err(0xC0000101u) == SMB_ERR_NOTEMPTY);
    CHECK(smb2_status_to_err(0xC0000103u) == SMB_ERR_NOTDIR);
    CHECK(smb2_status_to_err(0xC0000203u) == SMB_ERR_IO);
    CHECK(smb2_status_to_err(0xC1234567u) == SMB_ERR_IO);
}

static void test_flush(void)
{
    uint8_t mem[64];
    smb_buf b;
    smb2_file_id id;
    memset(&id, 0x11, sizeof id);

    smb_buf_init(&b, mem, sizeof mem);
    smb2_put_flush_req(&b, &id);
    CHECK(b.err == 0 && b.pos == 24);
    CHECK(mem[0] == 24 && mem[1] == 0 && mem[8] == 0x11 && mem[23] == 0x11);

    {
        uint8_t rsp[4] = {4, 0, 0, 0}, bad[4] = {5, 0, 0, 0};
        smb_buf_init(&b, rsp, sizeof rsp);
        CHECK(smb2_get_flush_rsp(&b) == 0);
        smb_buf_init(&b, bad, sizeof bad);
        CHECK(smb2_get_flush_rsp(&b) != 0);
        smb_buf_init(&b, rsp, 2);
        CHECK(smb2_get_flush_rsp(&b) != 0);
    }
}

int main(void)
{
    test_transport();
    test_args();
    test_status();
    test_flush();
    printf(fails ? "test_conn: %d FAILED\n" : "test_conn: all passed\n", fails);
    return fails != 0;
}
