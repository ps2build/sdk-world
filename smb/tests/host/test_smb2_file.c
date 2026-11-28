#include <stdio.h>
#include <string.h>

#include "../../src/smb2/smb2_file.h"
#include "../../include/smb_err.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static uint32_t le32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static smb2_file_id fid(void)
{
    smb2_file_id id;
    int i;
    for (i = 0; i < 8; i++) {
        id.persistent[i] = (uint8_t)(0x10 + i);
        id.volatile_[i] = (uint8_t)(0x20 + i);
    }
    return id;
}

static void test_create(void)
{
    uint8_t mem[512];
    smb_buf b, r;
    smb2_create_params p = {SMB2_ACCESS_GENERIC_READ, 0, SMB2_SHARE_READ, SMB2_DISP_OPEN, SMB2_OPT_NON_DIRECTORY};
    smb2_create_rsp rsp;
    uint8_t body[89];
    int i;

    smb_buf_init(&b, mem, sizeof mem);
    CHECK(smb2_put_create_req(&b, "a\\b.txt", &p) == 0);
    CHECK(b.pos == 56 + 14);
    CHECK(le16(mem) == 57);
    CHECK(le32(mem + 4) == 2);
    CHECK(le32(mem + 24) == SMB2_ACCESS_GENERIC_READ);
    CHECK(le32(mem + 32) == SMB2_SHARE_READ && le32(mem + 36) == SMB2_DISP_OPEN);
    CHECK(le32(mem + 40) == SMB2_OPT_NON_DIRECTORY);
    CHECK(le16(mem + 44) == 120 && le16(mem + 46) == 14);
    CHECK(mem[56] == 'a' && mem[57] == 0 && mem[58] == '\\' && mem[68] == 't');

    smb_buf_init(&b, mem, sizeof mem);
    CHECK(smb2_put_create_req(&b, "", &p) == 0);
    CHECK(b.pos == 57 && le16(mem + 46) == 0);

    smb_buf_init(&b, mem, sizeof mem);
    CHECK(smb2_put_create_req(&b, "\xF0\x9F\x98\x80", &p) == 0); /* U+1F600 */
    CHECK(le16(mem + 46) == 4 && mem[56] == 0x3D && mem[57] == 0xD8 && mem[58] == 0x00 && mem[59] == 0xDE);

    smb_buf_init(&b, mem, sizeof mem);
    CHECK(smb2_put_create_req(&b, "\xC0\x80", &p) < 0);  /* overlong */
    CHECK(smb2_put_create_req(&b, "\xED\xA0\x80", &p) < 0); /* surrogate */
    CHECK(smb2_put_create_req(&b, NULL, &p) < 0);

    memset(body, 0, sizeof body);
    body[0] = 89;
    body[4] = 1; /* opened */
    body[8] = 0xAA;
    body[48] = 0x34; body[49] = 0x12; /* end of file */
    body[56] = 0x20;                   /* attrs */
    for (i = 0; i < 8; i++) {
        body[64 + i] = (uint8_t)(0x10 + i);
        body[72 + i] = (uint8_t)(0x20 + i);
    }
    smb_buf_init(&r, body, sizeof body);
    CHECK(smb2_get_create_rsp(&r, &rsp) == 0);
    CHECK(rsp.create_action == 1 && rsp.creation_time == 0xAA && rsp.end_of_file == 0x1234);
    CHECK(rsp.file_attributes == 0x20 && rsp.id.persistent[0] == 0x10 && rsp.id.volatile_[7] == 0x27);
    for (i = 0; i < 80; i++) {
        smb_buf_init(&r, body, (uint32_t)i);
        CHECK(smb2_get_create_rsp(&r, &rsp) < 0);
    }
    body[0] = 88;
    smb_buf_init(&r, body, sizeof body);
    CHECK(smb2_get_create_rsp(&r, &rsp) < 0);
}

static void test_close(void)
{
    uint8_t mem[64], body[60];
    smb_buf b, r;
    smb2_file_id id = fid();
    smb2_close_rsp rsp;
    int i;

    smb_buf_init(&b, mem, sizeof mem);
    smb2_put_close_req(&b, &id);
    CHECK(b.pos == 24 && le16(mem) == 24 && le16(mem + 2) == 1 && mem[8] == 0x10 && mem[23] == 0x27);

    memset(body, 0, sizeof body);
    body[0] = 60;
    body[2] = 1;
    body[48] = 7;
    body[56] = 0x10;
    smb_buf_init(&r, body, sizeof body);
    CHECK(smb2_get_close_rsp(&r, &rsp) == 0 && rsp.end_of_file == 7 && rsp.file_attributes == 0x10);
    body[2] = 0;
    smb_buf_init(&r, body, sizeof body);
    CHECK(smb2_get_close_rsp(&r, &rsp) == 0 && rsp.end_of_file == 0);
    for (i = 0; i < 60; i++) {
        smb_buf_init(&r, body, (uint32_t)i);
        CHECK(smb2_get_close_rsp(&r, &rsp) < 0);
    }
}

static void test_read_write(void)
{
    uint8_t mem[256], msg[128];
    smb_buf b, r;
    smb2_file_id id = fid();
    smb2_read_rsp rr;
    uint32_t n = 0;
    int i;

    smb_buf_init(&b, mem, sizeof mem);
    smb2_put_read_req(&b, &id, 0x1122334455ull, 4096);
    CHECK(b.pos == 49 && le16(mem) == 49 && le32(mem + 4) == 4096 && mem[8] == 0x55 && mem[9] == 0x44);
    CHECK(mem[16] == 0x10);

    smb_buf_init(&b, mem, sizeof mem);
    smb2_put_write_req(&b, &id, 9, "hello", 5);
    CHECK(b.pos == 48 + 5 && le16(mem) == 49 && le16(mem + 2) == 112 && le32(mem + 4) == 5 && mem[8] == 9);
    CHECK(!memcmp(mem + 48, "hello", 5));

    /* read response: 64 byte header placeholder + 16 byte body + data */
    memset(msg, 0, sizeof msg);
    msg[64] = 17;
    msg[66] = 80;
    msg[68] = 3;
    memcpy(msg + 80, "xyz", 3);
    smb_buf_init(&r, msg, 83);
    smb_skip(&r, 64);
    CHECK(smb2_get_read_rsp(&r, msg, 83, &rr) == 0 && rr.data_len == 3 && !memcmp(rr.data, "xyz", 3));
    smb_buf_init(&r, msg, 82); /* data truncated */
    smb_skip(&r, 64);
    CHECK(smb2_get_read_rsp(&r, msg, 82, &rr) < 0);
    msg[66] = 70; /* data offset inside the fixed body */
    smb_buf_init(&r, msg, 83);
    smb_skip(&r, 64);
    CHECK(smb2_get_read_rsp(&r, msg, 83, &rr) < 0);
    msg[66] = 80;
    msg[68] = 0; /* zero length read (EOF) */
    smb_buf_init(&r, msg, 81);
    smb_skip(&r, 64);
    CHECK(smb2_get_read_rsp(&r, msg, 81, &rr) == 0 && rr.data_len == 0);
    msg[68] = 3;
    for (i = 64; i < 80; i++) {
        smb_buf_init(&r, msg, (uint32_t)i);
        smb_skip(&r, 64);
        CHECK(smb2_get_read_rsp(&r, msg, (uint32_t)i, &rr) < 0);
    }

    memset(msg, 0, sizeof msg);
    msg[0] = 17;
    msg[4] = 0x00; msg[5] = 0x10;
    smb_buf_init(&r, msg, 17);
    CHECK(smb2_get_write_rsp(&r, &n) == 0 && n == 0x1000);
    smb_buf_init(&r, msg, 15);
    CHECK(smb2_get_write_rsp(&r, &n) < 0);
}

static void put_entry(uint8_t *p, uint32_t next, const char *name16, uint32_t namebytes, uint64_t eof, uint32_t attrs)
{
    memset(p, 0, 64);
    p[0] = (uint8_t)next;
    p[1] = (uint8_t)(next >> 8);
    p[40] = (uint8_t)eof;
    p[41] = (uint8_t)(eof >> 8);
    p[56] = (uint8_t)attrs;
    p[60] = (uint8_t)namebytes;
    memcpy(p + 64, name16, namebytes);
}

static void test_directory(void)
{
    uint8_t mem[256], msg[512];
    smb_buf b, r;
    smb2_file_id id = fid();
    smb2_query_dir_rsp qr;
    smb2_dir_entry e;
    uint32_t pos = 0, tot;
    int i;

    smb_buf_init(&b, mem, sizeof mem);
    CHECK(smb2_put_query_directory_req(&b, &id, SMB2_QD_RESTART_SCANS, "*", 65536) == 0);
    CHECK(b.pos == 32 + 2 && le16(mem) == 33 && mem[2] == 1 && mem[3] == 1 && mem[8] == 0x10);
    CHECK(le16(mem + 24) == 96 && le16(mem + 26) == 2 && le32(mem + 28) == 65536 && mem[32] == '*');
    smb_buf_init(&b, mem, sizeof mem);
    CHECK(smb2_put_query_directory_req(&b, &id, 0, "", 10) < 0);

    /* response: entries "a" (next=68) then "b\xe9" (last) */
    memset(msg, 0, sizeof msg);
    msg[64] = 9;
    msg[66] = 72;
    put_entry(msg + 72, 72 + 0, "a\0", 2, 5, 0x20);
    msg[72] = 66; /* next offset: 64 + 2 name bytes */
    msg[73] = 0;
    put_entry(msg + 72 + 66, 0, "b\0\xe9\0", 4, 0x300, 0x10);
    tot = 66 + 68;
    msg[68] = (uint8_t)tot;
    smb_buf_init(&r, msg, 72 + tot);
    smb_skip(&r, 64);
    CHECK(smb2_get_query_directory_rsp(&r, msg, 72 + tot, &qr) == 0 && qr.data_len == tot);
    CHECK(smb2_dir_next(&qr, &pos, &e) == 1 && !strcmp(e.name, "a") && e.end_of_file == 5 && e.file_attributes == 0x20);
    CHECK(smb2_dir_next(&qr, &pos, &e) == 1 && !strcmp(e.name, "b\xC3\xA9") && e.end_of_file == 0x300 &&
          (e.file_attributes & SMB2_ATTR_DIRECTORY));
    CHECK(smb2_dir_next(&qr, &pos, &e) == 0);

    /* every truncation of the entry list must be rejected or end cleanly, never overrun */
    for (i = 0; i < (int)tot; i++) {
        smb2_query_dir_rsp t = qr;
        uint32_t p2 = 0;
        int rc, n = 0;
        t.data_len = (uint32_t)i;
        while ((rc = smb2_dir_next(&t, &p2, &e)) == 1 && n < 5)
            n++;
        CHECK(rc <= 0);
    }

    /* next offset pointing past the data, and a name longer than the entry */
    qr.data = msg + 72;
    qr.data_len = tot;
    msg[72] = 0xFF;
    msg[73] = 0x7F;
    pos = 0;
    CHECK(smb2_dir_next(&qr, &pos, &e) < 0);
    msg[72] = 66;
    msg[73] = 0;
    msg[72 + 60] = 0xFF;
    pos = 0;
    CHECK(smb2_dir_next(&qr, &pos, &e) < 0);
    msg[72 + 60] = 2;
    msg[72 + 64] = 0;
    msg[72 + 65] = 0; /* embedded NUL */
    pos = 0;
    CHECK(smb2_dir_next(&qr, &pos, &e) < 0);
    msg[72 + 60] = 3; /* odd name length */
    pos = 0;
    CHECK(smb2_dir_next(&qr, &pos, &e) < 0);
}

static void test_query_info(void)
{
    uint8_t mem[64], msg[128];
    smb_buf b, r;
    smb2_file_id id = fid();
    smb2_query_info_rsp q;
    smb2_file_basic fb;
    smb2_file_standard fs;

    smb_buf_init(&b, mem, sizeof mem);
    smb2_put_query_info_req(&b, &id, SMB2_FILE_STANDARD_INFO, 1024);
    CHECK(b.pos == 41 && le16(mem) == 41 && mem[2] == 1 && mem[3] == 5 && le32(mem + 4) == 1024 && mem[24] == 0x10);

    memset(msg, 0, sizeof msg);
    msg[64] = 9;
    msg[66] = 72;
    msg[68] = 24;
    msg[72] = 0x00; msg[73] = 0x10;  /* allocation 4096 */
    msg[80] = 0x34; msg[81] = 0x12;  /* eof */
    msg[88] = 1;                     /* links */
    msg[93] = 1;                     /* directory */
    smb_buf_init(&r, msg, 96);
    smb_skip(&r, 64);
    CHECK(smb2_get_query_info_rsp(&r, msg, 96, &q) == 0);
    CHECK(smb2_parse_file_standard(&q, &fs) == 0 && fs.allocation_size == 4096 && fs.end_of_file == 0x1234 &&
          fs.number_of_links == 1 && fs.directory == 1 && fs.delete_pending == 0);
    q.data_len = 23;
    CHECK(smb2_parse_file_standard(&q, &fs) < 0);

    msg[68] = 40;
    memset(msg + 72, 0, 40);
    msg[72] = 1;
    msg[104] = 0x21;
    smb_buf_init(&r, msg, 112);
    smb_skip(&r, 64);
    CHECK(smb2_get_query_info_rsp(&r, msg, 112, &q) == 0);
    CHECK(smb2_parse_file_basic(&q, &fb) == 0 && fb.creation_time == 1 && fb.file_attributes == 0x21);
    q.data_len = 39;
    CHECK(smb2_parse_file_basic(&q, &fb) < 0);
    smb_buf_init(&r, msg, 100);
    smb_skip(&r, 64);
    CHECK(smb2_get_query_info_rsp(&r, msg, 100, &q) < 0);
}

static void test_utf(void)
{
    char out[8];
    uint8_t u[] = {'h', 0, 0xE9, 0, 0x3D, 0xD8, 0x00, 0xDE};
    CHECK(smb2_utf16_to_utf8(u, 8, out, sizeof out) == 7 && !strcmp(out, "h\xC3\xA9\xF0\x9F\x98\x80"));
    CHECK(smb2_utf16_to_utf8(u, 8, out, 7) < 0);  /* no room for the NUL */
    CHECK(smb2_utf16_to_utf8(u, 7, out, sizeof out) < 0);
    CHECK(smb2_utf16_to_utf8(u + 4, 2, out, sizeof out) < 0); /* lone high surrogate */
    CHECK(smb2_utf16_to_utf8(u + 6, 2, out, sizeof out) < 0); /* lone low surrogate */
    CHECK(smb2_utf16_to_utf8(u, 0, out, sizeof out) == 0 && out[0] == 0);
}

int main(void)
{
    test_create();
    test_close();
    test_read_write();
    test_directory();
    test_query_info();
    test_utf();
    printf(fails ? "%d FAILED\n" : "smb2_file: all passed\n", fails);
    return fails != 0;
}
