/* Live probe: NEGOTIATE (SMB2 up to 3.0.2), two-round NTLMv2 SESSION_SETUP and
 * TREE_CONNECT, printing the status code of each step.
 * usage: probe <host> <share> [user | @credsfile]
 * A credsfile has "user=" and "password=" lines.
 * Without a user the probe tries guest ("guest", empty password). With a user
 * the password is read from the console at run time with echo off; it is never
 * stored, logged or taken from arguments. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <conio.h>
typedef SOCKET sock_t;
#define CLOSESOCK closesocket
#else
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define CLOSESOCK close
#define INVALID_SOCKET (-1)
#endif

#include "../../src/auth/ntlmssp.h"
#include "../../src/smb2/smb2.h"
#include "../../src/smb2/smb2_file.h"
#include "../../include/smb_err.h"

static int send_all(sock_t s, const uint8_t *p, uint32_t n)
{
    while (n) {
        int k = send(s, (const char *)p, (int)n, 0);
        if (k <= 0)
            return -1;
        p += k;
        n -= (uint32_t)k;
    }
    return 0;
}

static int recv_all(sock_t s, uint8_t *p, uint32_t n)
{
    while (n) {
        int k = recv(s, (char *)p, (int)n, 0);
        if (k <= 0)
            return -1;
        p += k;
        n -= (uint32_t)k;
    }
    return 0;
}

/* direct-TCP framing: 0x00 then a 24-bit big endian length */
static int send_msg(sock_t s, const uint8_t *msg, uint32_t len)
{
    uint8_t hdr[4] = {0, (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len};
    return send_all(s, hdr, 4) || send_all(s, msg, len);
}

static int recv_msg(sock_t s, uint8_t *msg, uint32_t cap, uint32_t *len)
{
    uint8_t hdr[4];
    if (recv_all(s, hdr, 4))
        return -1;
    uint32_t n = ((uint32_t)hdr[1] << 16) | ((uint32_t)hdr[2] << 8) | hdr[3];
    if (n > cap)
        return -2;
    if (recv_all(s, msg, n))
        return -1;
    *len = n;
    return 0;
}

static void read_password(char *buf, size_t cap)
{
    size_t n = 0;
    int c;
    fputs("password: ", stderr);
#ifdef _WIN32
    while ((c = _getch()) != '\r' && c != '\n' && c != EOF) {
        if (c == 8) {
            if (n)
                n--;
        } else if (n + 1 < cap) {
            buf[n++] = (char)c;
        }
    }
#else
    system("stty -echo");
    while ((c = getchar()) != '\n' && c != EOF)
        if (n + 1 < cap)
            buf[n++] = (char)c;
    system("stty echo");
#endif
    buf[n] = 0;
    fputs("\n", stderr);
}

static uint64_t now_filetime(void)
{
    return ((uint64_t)time(NULL) + 11644473600ull) * 10000000ull;
}

static uint8_t in[65536];
static sock_t g_sock;
static uint16_t g_dialect;
static uint8_t g_signkey[16];
static int g_signing;
static uint64_t g_mid = 4;
static uint64_t g_session;
static uint32_t g_tree;

static void begin(smb_buf *b, uint8_t *mem, uint32_t cap, uint16_t cmd)
{
    smb2_hdr h;
    memset(&h, 0, sizeof h);
    h.command = cmd;
    h.credits = 1;
    h.message_id = g_mid++;
    h.session_id = g_session;
    h.tree_id = g_tree;
    smb_buf_init(b, mem, cap);
    smb2_put_header(b, &h);
}

/* signs the built request when signing is on, sends it and reads the reply into `in`;
 * a signed reply is verified. */
static int sign_send_recv(smb_buf *req, uint32_t *len)
{
    int rc;
    if (req->err)
        return req->err;
    if (g_signing && (rc = smb2_sign(g_dialect, g_signkey, req->p, req->pos)))
        return rc;
    if (send_msg(g_sock, req->p, req->pos) || recv_msg(g_sock, in, sizeof in, len))
        return SMB_ERR_IO;
    while (smb2_is_interim(in, *len)) {
        printf("  interim pending reply\n");
        if (recv_msg(g_sock, in, sizeof in, len))
            return SMB_ERR_IO;
    }
    if (in[16] & SMB2_FLAGS_SIGNED) {
        rc = smb2_verify(g_dialect, g_signkey, in, *len);
        printf("  reply signature %s\n", rc ? "BAD" : "ok");
        if (rc)
            return rc;
    } else if (g_signing) {
        printf("  reply unsigned\n");
    }
    return 0;
}

static int fail_exchange(const char *what, int rc)
{
    printf("%s exchange failed: %s\n", what, smb_err_str(rc));
    return 1;
}

#define WCHUNK 32768u
#define WTOTAL (3u * WCHUNK + 1234u)

static int xchg(smb_buf *q, smb2_hdr *gh, smb_buf *rr)
{
    uint32_t len;
    int rc = sign_send_recv(q, &len);
    if (rc)
        return rc;
    smb_buf_init(rr, in, len);
    return smb2_get_header(rr, gh);
}

static int open_file(const char *name, uint32_t access, uint32_t disp, uint32_t opts, smb2_create_rsp *cr,
                     uint32_t *status)
{
    static uint8_t rq[1024];
    smb_buf q, rr;
    smb2_hdr gh;
    smb2_create_params cp = {access, 0, SMB2_SHARE_READ | SMB2_SHARE_WRITE | SMB2_SHARE_DELETE, disp, opts};
    int rc;
    begin(&q, rq, sizeof rq, SMB2_CREATE);
    if ((rc = smb2_put_create_req(&q, name, &cp)) || (rc = xchg(&q, &gh, &rr)))
        return rc;
    *status = gh.status;
    return gh.status ? 0 : smb2_get_create_rsp(&rr, cr);
}

static int close_file(const smb2_file_id *id, uint32_t *status)
{
    static uint8_t rq[256];
    smb_buf q, rr;
    smb2_hdr gh;
    int rc;
    begin(&q, rq, sizeof rq, SMB2_CLOSE);
    smb2_put_close_req(&q, id);
    if ((rc = xchg(&q, &gh, &rr)))
        return rc;
    *status = gh.status;
    return 0;
}

/* create, write in chunks, read back and compare, delete-on-close, confirm gone */
static int write_test(void)
{
    static uint8_t rq[WCHUNK + 256], data[WTOTAL];
    static const char *name = "probe_write_test.bin";
    smb_buf q, rr;
    smb2_hdr gh;
    smb2_create_rsp cr;
    smb2_read_rsp rd;
    uint32_t st = 0, off, n, cnt, bad = 0;
    int rc;

    for (off = 0; off < WTOTAL; off++)
        data[off] = (uint8_t)(off * 31u + (off >> 8));

    if ((rc = open_file(name, SMB2_ACCESS_GENERIC_READ | SMB2_ACCESS_GENERIC_WRITE | SMB2_ACCESS_DELETE,
                        SMB2_DISP_OVERWRITE_IF, SMB2_OPT_NON_DIRECTORY, &cr, &st)) || st) {
        printf("write test: create failed (rc %d, status 0x%08x)\n", rc, st);
        return 1;
    }
    printf("write test: created, action %u\n", cr.create_action);
    for (off = 0; off < WTOTAL; off += n) {
        n = WTOTAL - off < WCHUNK ? WTOTAL - off : WCHUNK;
        begin(&q, rq, sizeof rq, SMB2_WRITE);
        smb2_put_write_req(&q, &cr.id, off, data + off, n);
        if ((rc = xchg(&q, &gh, &rr)) || gh.status || (rc = smb2_get_write_rsp(&rr, &cnt)) || cnt != n) {
            printf("write test: write at %u failed (rc %d, status 0x%08x)\n", off, rc, gh.status);
            return 1;
        }
    }
    printf("write test: wrote %u bytes\n", WTOTAL);
    for (off = 0; off < WTOTAL; off += rd.data_len) {
        n = WTOTAL - off < WCHUNK ? WTOTAL - off : WCHUNK;
        begin(&q, rq, sizeof rq, SMB2_READ);
        smb2_put_read_req(&q, &cr.id, off, n);
        if ((rc = xchg(&q, &gh, &rr)) || gh.status || (rc = smb2_get_read_rsp(&rr, in, rr.cap, &rd)) ||
            rd.data_len == 0) {
            printf("write test: read at %u failed (rc %d, status 0x%08x)\n", off, rc, gh.status);
            return 1;
        }
        if (memcmp(rd.data, data + off, rd.data_len))
            bad++;
    }
    printf("write test: read back %u bytes, %s\n", off, bad ? "MISMATCH" : "identical");
    if (close_file(&cr.id, &st) || st) {
        printf("write test: close failed\n");
        return 1;
    }
    if ((rc = open_file(name, SMB2_ACCESS_DELETE | SMB2_ACCESS_READ_ATTR, SMB2_DISP_OPEN,
                        SMB2_OPT_NON_DIRECTORY | 0x1000u, &cr, &st)) || st) {
        printf("write test: delete-open failed (rc %d, status 0x%08x)\n", rc, st);
        return 1;
    }
    printf("write test: size on reopen %llu\n", (unsigned long long)cr.end_of_file);
    close_file(&cr.id, &st);
    rc = open_file(name, SMB2_ACCESS_GENERIC_READ, SMB2_DISP_OPEN, SMB2_OPT_NON_DIRECTORY, &cr, &st);
    printf("write test: reopen after delete status 0x%08x (%s)\n", st,
           st == 0xC0000034u ? "not found, deleted" : "UNEXPECTED");
    return bad || st != 0xC0000034u;
}

int main(int argc, char **argv)
{
    const char *host = argc > 1 ? argv[1] : "truenas.internal";
    const char *share = argc > 2 ? argv[2] : "Shared";
    const char *user = argc > 3 ? argv[3] : "guest";
    const char *port = argc > 4 ? argv[4] : "445";
    char password[256] = "";
    static uint8_t out[1024];
    uint8_t guid[16] = {0};
    uint16_t dialects[] = {SMB2_DIALECT_202, SMB2_DIALECT_210, SMB2_DIALECT_300, SMB2_DIALECT_302};
    struct addrinfo hints, *ai;
    sock_t s;
    smb_buf b, r;
    smb2_hdr h, g;
    uint32_t len;
    int rc;

#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_STREAM;
    if ((rc = getaddrinfo(host, port, &hints, &ai))) {
        printf("resolve %s failed (%d)\n", host, rc);
        return 1;
    }
    s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (s == INVALID_SOCKET || connect(s, ai->ai_addr, (int)ai->ai_addrlen)) {
        printf("connect to %s:%s failed\n", host, port);
        return 1;
    }
    freeaddrinfo(ai);
    g_sock = s;
    printf("connected to %s:%s\n", host, port);

    /* NEGOTIATE */
    memset(&h, 0, sizeof h);
    h.command = SMB2_NEGOTIATE;
    h.credits = 1;
    smb_buf_init(&b, out, sizeof out);
    smb2_put_header(&b, &h);
    {
        const char *only = getenv("PROBE_DIALECT"); /* hex, e.g. 0210: offer just that dialect */
        uint16_t nd = 4;
        if (only) {
            dialects[0] = (uint16_t)strtoul(only, NULL, 16);
            nd = 1;
        }
        smb2_put_negotiate_req(&b, dialects, nd, SMB2_SIGNING_ENABLED, 0, guid);
    }
    if (b.err || send_msg(s, out, b.pos) || recv_msg(s, in, sizeof in, &len)) {
        printf("negotiate exchange failed\n");
        return 1;
    }
    smb_buf_init(&r, in, len);
    if ((rc = smb2_get_header(&r, &g))) {
        printf("bad negotiate response header: %s (first bytes %02x %02x %02x %02x)\n", smb_err_str(rc), in[0], in[1], in[2], in[3]);
        return 1;
    }
    smb2_negotiate_rsp n;
    printf("negotiate status 0x%08x\n", g.status);
    if (g.status || (rc = smb2_get_negotiate_rsp(&r, in, len, &n))) {
        printf("negotiate failed\n");
        return 1;
    }
    printf("dialect 0x%04x, security mode 0x%x (%s), max read %u, max write %u, max transact %u, blob %u bytes\n",
           n.dialect, n.security_mode, (n.security_mode & SMB2_SIGNING_REQUIRED) ? "signing REQUIRED" : "signing optional",
           n.max_read, n.max_write, n.max_transact, n.security_blob_len);

    /* SESSION_SETUP round 1: raw NTLMSSP negotiate in the security buffer */
    uint8_t ntlm[64], auth[1400];
    int nl = smb_ntlm_build_negotiate(ntlm, sizeof ntlm);
    memset(&h, 0, sizeof h);
    h.command = SMB2_SESSION_SETUP;
    h.credits = 1;
    h.message_id = 1;
    smb_buf_init(&b, out, sizeof out);
    smb2_put_header(&b, &h);
    smb2_put_session_setup_req(&b, SMB2_SIGNING_ENABLED, ntlm, (uint16_t)nl);
    if (b.err || send_msg(s, out, b.pos) || recv_msg(s, in, sizeof in, &len)) {
        printf("session setup 1 exchange failed\n");
        return 1;
    }
    smb_buf_init(&r, in, len);
    if ((rc = smb2_get_header(&r, &g))) {
        printf("bad session setup response header: %s\n", smb_err_str(rc));
        return 1;
    }
    printf("session setup 1 status 0x%08x (0xC0000016 = more processing required, expected)\n", g.status);
    if (g.status != 0xC0000016u)
        return 1;
    smb2_session_setup_rsp ss;
    smb_ntlm_challenge ch;
    if ((rc = smb2_get_session_setup_rsp(&r, in, len, &ss)) ||
        (rc = smb_ntlm_parse_challenge(ss.security_blob, ss.security_blob_len, &ch))) {
        printf("cannot parse server challenge: %s\n", smb_err_str(rc));
        return 1;
    }
    printf("NTLM challenge: flags 0x%08x, timestamp %s\n", ch.flags, ch.has_timestamp ? "present" : "absent");
    uint64_t session_id = g.session_id;

    /* SESSION_SETUP round 2: NTLMv2 authenticate */
    if (argc > 3 && argv[3][0] == '@') {
        static char uname[256];
        char line[512];
        FILE *f = fopen(argv[3] + 1, "r");
        if (!f) {
            printf("cannot open credentials file\n");
            return 1;
        }
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (!strncmp(line, "user=", 5))
                snprintf(uname, sizeof uname, "%s", line + 5);
            else if (!strncmp(line, "password=", 9))
                snprintf(password, sizeof password, "%s", line + 9);
        }
        fclose(f);
        memset(line, 0, sizeof line);
        user = uname;
    } else if (argc > 3) {
        read_password(password, sizeof password);
    }
    uint8_t nth[16], v2[16], cc[8], key[16];
    srand((unsigned)time(NULL) ^ (unsigned)GetTickCount());
    for (int i = 0; i < 8; i++)
        cc[i] = (uint8_t)(rand() >> 3);
    if (smb_ntlm_nthash(password, nth) || smb_ntlmv2_hash(nth, user, "", v2)) {
        printf("hash failed\n");
        return 1;
    }
    memset(password, 0, sizeof password);
    int al = smb_ntlm_build_authenticate(auth, sizeof auth, &ch, user, "", "PS2", v2, cc,
                                         ch.has_timestamp ? ch.timestamp : now_filetime(), key);
    if (al < 0) {
        printf("build authenticate failed: %s\n", smb_err_str(al));
        return 1;
    }
    memset(&h, 0, sizeof h);
    h.command = SMB2_SESSION_SETUP;
    h.credits = 1;
    h.message_id = 2;
    h.session_id = session_id;
    smb_buf_init(&b, out, sizeof out);
    smb2_put_header(&b, &h);
    smb2_put_session_setup_req(&b, SMB2_SIGNING_ENABLED, auth, (uint16_t)al);
    if (b.err || send_msg(s, out, b.pos) || recv_msg(s, in, sizeof in, &len)) {
        printf("session setup 2 exchange failed\n");
        return 1;
    }
    smb_buf_init(&r, in, len);
    if ((rc = smb2_get_header(&r, &g))) {
        printf("bad session setup 2 response header: %s\n", smb_err_str(rc));
        return 1;
    }
    printf("session setup 2 status 0x%08x for user \"%s\"", g.status, user);
    if (g.status) {
        printf(" (rejected)\n");
        return 2;
    }
    if ((rc = smb2_get_session_setup_rsp(&r, in, len, &ss))) {
        printf("\nbad session setup 2 body\n");
        return 1;
    }
    printf(" session flags 0x%x (%s)\n", ss.session_flags,
           (ss.session_flags & SMB2_SESSION_FLAG_GUEST) ? "guest" : (ss.session_flags & SMB2_SESSION_FLAG_NULL) ? "null" : "authenticated");

    g_dialect = n.dialect;
    if (!(ss.session_flags & (SMB2_SESSION_FLAG_GUEST | SMB2_SESSION_FLAG_NULL))) {
        rc = smb2_derive_signing_key(g_dialect, key, g_signkey);
        g_signing = rc == 0;
        printf("signing %s (dialect 0x%04x)%s\n", g_signing ? "on" : "off", g_dialect,
               g_signing ? "" : " - unsupported dialect");
    }
    memset(key, 0, sizeof key);

    /* TREE_CONNECT */
    char unc[300];
    snprintf(unc, sizeof unc, "\\\\%s\\%s", host, share);
    memset(&h, 0, sizeof h);
    h.command = SMB2_TREE_CONNECT;
    h.credits = 1;
    h.message_id = 3;
    h.session_id = session_id;
    smb_buf_init(&b, out, sizeof out);
    smb2_put_header(&b, &h);
    if ((rc = smb2_put_tree_connect_req(&b, unc)) || (rc = b.err) || (rc = sign_send_recv(&b, &len)))
        return fail_exchange("tree connect", rc);
    smb_buf_init(&r, in, len);
    if ((rc = smb2_get_header(&r, &g))) {
        printf("bad tree connect response header: %s\n", smb_err_str(rc));
        return 1;
    }
    printf("tree connect %s status 0x%08x", unc, g.status);
    if (g.status) {
        printf(" (rejected)\n");
        return 2;
    }
    smb2_tree_connect_rsp tc;
    if ((rc = smb2_get_tree_connect_rsp(&r, &tc))) {
        printf("\nbad tree connect body\n");
        return 1;
    }
    printf(" tree id %u, share type %u, share flags 0x%x, caps 0x%x, max access 0x%x\n", g.tree_id, tc.share_type,
           tc.share_flags, tc.capabilities, tc.maximal_access);
    uint32_t tree_id = g.tree_id;

    g_session = session_id;
    g_tree = tree_id;

    /* read-only file operations: list the share root, then open and read its first file */
    {
        static uint8_t req[1024];
        smb_buf q, rr;
        smb2_hdr gh;
        smb2_create_params cp = {SMB2_ACCESS_GENERIC_READ, 0, SMB2_SHARE_READ | SMB2_SHARE_WRITE | SMB2_SHARE_DELETE,
                                 SMB2_DISP_OPEN, 0};
        smb2_create_rsp cr;
        smb2_file_id dir, file;
        smb2_query_dir_rsp qd;
        smb2_dir_entry *de = malloc(sizeof *de);
        char first[SMB2_NAME_MAX + 1] = "";
        uint64_t first_size = 0;
        uint32_t pos = 0, files = 0, dirs = 0;
        int e;

        begin(&q, req, sizeof req, SMB2_CREATE);
        cp.create_options = SMB2_OPT_DIRECTORY;
        if ((rc = smb2_put_create_req(&q, "", &cp)) || (rc = sign_send_recv(&q, &len)))
            return fail_exchange("open root", rc);
        smb_buf_init(&rr, in, len);
        if (smb2_get_header(&rr, &gh) || gh.status || smb2_get_create_rsp(&rr, &cr)) {
            printf("open root failed, status 0x%08x\n", gh.status);
            return 1;
        }
        dir = cr.id;
        printf("open root dir: ok, attrs 0x%x\n", cr.file_attributes);

        begin(&q, req, sizeof req, SMB2_QUERY_DIRECTORY);
        if ((rc = smb2_put_query_directory_req(&q, &dir, SMB2_QD_RESTART_SCANS, "*", 65536)) ||
            (rc = sign_send_recv(&q, &len)))
            return fail_exchange("query directory", rc);
        smb_buf_init(&rr, in, len);
        if (smb2_get_header(&rr, &gh) || gh.status || smb2_get_query_directory_rsp(&rr, in, len, &qd)) {
            printf("query directory failed, status 0x%08x\n", gh.status);
            return 1;
        }
        while ((e = smb2_dir_next(&qd, &pos, de)) == 1) {
            if (de->file_attributes & SMB2_ATTR_DIRECTORY) {
                dirs++;
            } else {
                if (!files++) {
                    snprintf(first, sizeof first, "%s", de->name);
                    first_size = de->end_of_file;
                }
            }
        }
        printf("query directory: %u files, %u dirs (first reply batch), parse %s\n", files, dirs, e ? "ERROR" : "ok");

        begin(&q, req, sizeof req, SMB2_CLOSE);
        smb2_put_close_req(&q, &dir);
        if ((rc = sign_send_recv(&q, &len)))
            return fail_exchange("close dir", rc);
        smb_buf_init(&rr, in, len);
        smb2_get_header(&rr, &gh);
        printf("close dir status 0x%08x\n", gh.status);

        if (first[0]) {
            static uint8_t buf[64];
            smb2_read_rsp rd;
            smb2_query_info_rsp qi;
            smb2_file_standard st;
            cp.create_options = SMB2_OPT_NON_DIRECTORY;
            begin(&q, req, sizeof req, SMB2_CREATE);
            if ((rc = smb2_put_create_req(&q, first, &cp)) || (rc = sign_send_recv(&q, &len)))
                return fail_exchange("open file", rc);
            smb_buf_init(&rr, in, len);
            if (smb2_get_header(&rr, &gh) || gh.status || smb2_get_create_rsp(&rr, &cr)) {
                printf("open file failed, status 0x%08x\n", gh.status);
            } else {
                file = cr.id;
                printf("open first file: ok, size %llu\n", (unsigned long long)cr.end_of_file);
                begin(&q, req, sizeof req, SMB2_QUERY_INFO);
                smb2_put_query_info_req(&q, &file, SMB2_FILE_STANDARD_INFO, 64);
                if ((rc = sign_send_recv(&q, &len)))
                    return fail_exchange("query info", rc);
                smb_buf_init(&rr, in, len);
                if (smb2_get_header(&rr, &gh) || gh.status || smb2_get_query_info_rsp(&rr, in, len, &qi) ||
                    smb2_parse_file_standard(&qi, &st))
                    printf("query info failed, status 0x%08x\n", gh.status);
                else
                    printf("query info: end of file %llu (dir flag %u), %s directory listing size\n",
                           (unsigned long long)st.end_of_file, st.directory,
                           st.end_of_file == first_size ? "matches" : "DIFFERS from");
                begin(&q, req, sizeof req, SMB2_READ);
                smb2_put_read_req(&q, &file, 0, sizeof buf);
                if ((rc = sign_send_recv(&q, &len)))
                    return fail_exchange("read", rc);
                smb_buf_init(&rr, in, len);
                if (smb2_get_header(&rr, &gh) || gh.status || smb2_get_read_rsp(&rr, in, len, &rd))
                    printf("read failed, status 0x%08x\n", gh.status);
                else
                    printf("read: %u bytes (requested %u, file is %llu)\n", rd.data_len, (unsigned)sizeof buf,
                           (unsigned long long)first_size);
                begin(&q, req, sizeof req, SMB2_CLOSE);
                smb2_put_close_req(&q, &file);
                if ((rc = sign_send_recv(&q, &len)))
                    return fail_exchange("close file", rc);
                smb_buf_init(&rr, in, len);
                smb2_get_header(&rr, &gh);
                printf("close file status 0x%08x\n", gh.status);
            }
        }
        free(de);
    }

    if (argc > 5 && !strcmp(argv[5], "write") && write_test())
        printf("write test: FAILED\n");

    /* TREE_DISCONNECT */
    memset(&h, 0, sizeof h);
    h.command = SMB2_TREE_DISCONNECT;
    h.credits = 1;
    h.message_id = g_mid++;
    h.session_id = session_id;
    h.tree_id = tree_id;
    smb_buf_init(&b, out, sizeof out);
    smb2_put_header(&b, &h);
    smb2_put_tree_disconnect_req(&b);
    if ((rc = sign_send_recv(&b, &len)))
        return fail_exchange("tree disconnect", rc);
    smb_buf_init(&r, in, len);
    if ((rc = smb2_get_header(&r, &g)) || (!g.status && (rc = smb2_get_empty_rsp(&r)))) {
        printf("bad tree disconnect response: %s\n", smb_err_str(rc));
        return 1;
    }
    printf("tree disconnect status 0x%08x\n", g.status);

    /* LOGOFF */
    memset(&h, 0, sizeof h);
    h.command = SMB2_LOGOFF;
    h.credits = 1;
    h.message_id = g_mid++;
    h.session_id = session_id;
    smb_buf_init(&b, out, sizeof out);
    smb2_put_header(&b, &h);
    smb2_put_logoff_req(&b);
    if ((rc = sign_send_recv(&b, &len)))
        return fail_exchange("logoff", rc);
    smb_buf_init(&r, in, len);
    if ((rc = smb2_get_header(&r, &g)) || (!g.status && (rc = smb2_get_empty_rsp(&r)))) {
        printf("bad logoff response: %s\n", smb_err_str(rc));
        return 1;
    }
    printf("logoff status 0x%08x\n", g.status);
    CLOSESOCK(s);
    return 0;
}
