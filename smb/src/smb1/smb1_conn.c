/* SMB1 (NT LM 0.12) backend, implemented from MS-SMB and MS-CIFS. Extended
 * security (raw NTLMSSP) only; signing uses MD5 over the NTLM session base key. */
#include <stdlib.h>
#include <string.h>

#include "../auth/ntlmssp.h"
#include "../crypto/crypto.h"
#include "../smb_priv.h"

#define C_CLOSE 0x04
#define C_FLUSH 0x05
#define C_TREE_DISCONNECT 0x71
#define C_NEGOTIATE 0x72
#define C_SESSION_SETUP 0x73
#define C_LOGOFF 0x74
#define C_TREE_CONNECT 0x75
#define C_TRANS2 0x32
#define C_FIND_CLOSE2 0x34
#define C_READ 0x2E
#define C_WRITE 0x2F
#define C_NT_CREATE 0xA2

#define F2_LONG_NAMES 0x0001u
#define F2_SIGNATURE 0x0004u
#define F2_EXT_SEC 0x0800u
#define F2_NT_STATUS 0x4000u
#define F2_UNICODE 0x8000u

#define CAP_UNICODE 0x00000004u
#define CAP_LARGE_FILES 0x00000008u
#define CAP_NT_SMBS 0x00000010u
#define CAP_STATUS32 0x00000040u
#define CAP_LARGE_READX 0x00004000u
#define CAP_LARGE_WRITEX 0x00008000u
#define CAP_EXT_SEC 0x80000000u

#define SIG_OFF 14u
#define HDR_LEN 32u
#define PID 0x5053u
#define IO_V1 61440u
#define MAX_SKIP 16u
#define STATUS_MORE_PROCESSING 0xC0000016u
#define STATUS_END_OF_FILE 0xC0000011u
#define STATUS_NO_MORE_FILES 0x80000006u
#define STATUS_NO_SUCH_FILE 0xC000000Fu

static void put_hdr(smb_conn *c, smb_buf *q, uint8_t cmd, uint16_t *mid)
{
    uint16_t f2 = F2_LONG_NAMES | F2_EXT_SEC | F2_NT_STATUS | F2_UNICODE;
    if (c->sign_offered1 || cmd == C_NEGOTIATE)
        f2 |= F2_SIGNATURE;
    smb_buf_init(q, c->tx + 4, c->bufcap - 4);
    smb_put8(q, 0xFF);
    smb_put8(q, 'S');
    smb_put8(q, 'M');
    smb_put8(q, 'B');
    smb_put8(q, cmd);
    smb_put32(q, 0);
    smb_put8(q, 0x18);
    smb_put16(q, f2);
    smb_put16(q, 0);
    smb_put_zero(q, 8);
    smb_put16(q, 0);
    smb_put16(q, c->tid1);
    smb_put16(q, PID);
    smb_put16(q, c->uid);
    *mid = c->mid1++;
    if (c->mid1 == 0xFFFFu)
        c->mid1 = 1;
    smb_put16(q, *mid);
}

static void put_andx(smb_buf *q)
{
    smb_put8(q, 0xFF);
    smb_put8(q, 0);
    smb_put16(q, 0);
}

static uint32_t bc_begin(smb_buf *q)
{
    uint32_t at = q->pos;
    smb_put16(q, 0);
    return at;
}

static void bc_end(smb_buf *q, uint32_t at)
{
    uint32_t n;
    if (q->err)
        return;
    n = q->pos - at - 2;
    if (n > 0xFFFFu) {
        q->err = SMB_ERR_INVAL;
        return;
    }
    q->p[at] = (uint8_t)n;
    q->p[at + 1] = (uint8_t)(n >> 8);
}

static int put_ustr(smb_buf *q, const char *s)
{
    uint32_t u;
    int rc = smb2_utf16_units(s, &u);
    if (rc)
        return rc;
    if (q->pos & 1)
        smb_put8(q, 0);
    smb2_put_utf16(q, s);
    smb_put16(q, 0);
    return 0;
}

static void mac(const uint8_t key[16], uint8_t *msg, uint32_t len, uint32_t seq, uint8_t out[8])
{
    smb_md_ctx m;
    uint8_t d[16];
    memset(msg + SIG_OFF, 0, 8);
    msg[SIG_OFF] = (uint8_t)seq;
    msg[SIG_OFF + 1] = (uint8_t)(seq >> 8);
    msg[SIG_OFF + 2] = (uint8_t)(seq >> 16);
    msg[SIG_OFF + 3] = (uint8_t)(seq >> 24);
    smb_md5_init(&m);
    smb_md5_update(&m, key, 16);
    smb_md5_update(&m, msg, len);
    smb_md5_final(&m, d);
    memcpy(out, d, 8);
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int xchg1_inner(smb_conn *c, smb_buf *q, uint8_t cmd, uint16_t mid, uint32_t *status, smb_buf *rr)
{
    uint32_t start = c->x.now_ms(c->ctx), len, seq = 0, skipped = 0;
    uint8_t got[8], calc[8];
    int rc;

    if (q->err)
        return q->err;
    if (c->signing) {
        seq = c->seq1;
        c->seq1 += 2;
        mac(c->key, q->p, q->pos, seq, q->p + SIG_OFF);
    }
    c->tx[0] = 0;
    c->tx[1] = (uint8_t)(q->pos >> 16);
    c->tx[2] = (uint8_t)(q->pos >> 8);
    c->tx[3] = (uint8_t)q->pos;
    if ((rc = smb_send_all(c, c->tx, q->pos + 4, start)))
        return rc;
    for (;;) {
        if ((rc = smb_recv_msg(c, start, &len)))
            return rc;
        if (c->rx[0] != 0xFF || c->rx[1] != 'S' || c->rx[2] != 'M' || c->rx[3] != 'B')
            return SMB_ERR_PROTO;
        if (rd16(c->rx + 30) == 0xFFFFu) {
            if (++skipped > MAX_SKIP)
                return SMB_ERR_PROTO;
            start = c->x.now_ms(c->ctx);
            continue;
        }
        break;
    }
    if (c->rx[4] != cmd || !(c->rx[9] & 0x80) || rd16(c->rx + 30) != mid)
        return SMB_ERR_PROTO;
    if (!(rd16(c->rx + 10) & F2_NT_STATUS))
        return SMB_ERR_PROTO;
    *status = rd32(c->rx + 5);
    if (c->signing) {
        if (!(rd16(c->rx + 10) & F2_SIGNATURE))
            return SMB_ERR_AUTH;
        memcpy(got, c->rx + SIG_OFF, 8);
        mac(c->key, c->rx, len, seq + 1, calc);
        if (memcmp(got, calc, 8))
            return SMB_ERR_AUTH;
    }
    smb_buf_init(rr, c->rx, len);
    smb_skip(rr, HDR_LEN);
    return 0;
}

static int xchg1(smb_conn *c, smb_buf *q, uint8_t cmd, uint16_t mid, uint32_t *status, smb_buf *rr)
{
    int rc;
    if (c->dead)
        return SMB_ERR_IO;
    rc = xchg1_inner(c, q, cmd, mid, status, rr);
    if (rc && !q->err)
        c->dead = 1;
    return rc;
}

static int bad_rsp(smb_conn *c)
{
    c->dead = 1;
    return SMB_ERR_PROTO;
}

/* Command with no parameters in the reply. */
static int simple(smb_conn *c, smb_buf *q, uint8_t cmd, uint16_t mid)
{
    smb_buf rr;
    uint32_t st;
    int rc = xchg1(c, q, cmd, mid, &st, &rr);
    if (rc)
        return rc;
    if (st)
        return smb2_status_to_err(st);
    if (smb_get8(&rr) != 0 || rr.err)
        return bad_rsp(c);
    return 0;
}

int smb1_connect(smb_conn *c)
{
    static const char dialect[] = "NT LM 0.12";
    smb_buf q, rr;
    uint16_t mid, idx;
    uint32_t st, bc, mode, caps, rd, big;
    int rc;

    c->v1 = 1;
    c->mid1 = 1;
    put_hdr(c, &q, C_NEGOTIATE, &mid);
    smb_put8(&q, 0);
    bc = bc_begin(&q);
    smb_put8(&q, 2);
    smb_put_bytes(&q, dialect, sizeof dialect);
    bc_end(&q, bc);
    if ((rc = xchg1(c, &q, C_NEGOTIATE, mid, &st, &rr)))
        return rc;
    if (st)
        return smb2_status_to_err(st);
    if (smb_get8(&rr) != 17) {
        if (rr.err == 0 && c->rx[HDR_LEN] == 1 && rd16(c->rx + HDR_LEN + 1) == 0xFFFFu)
            return SMB_ERR_UNSUPPORTED;
        return bad_rsp(c);
    }
    idx = smb_get16(&rr);
    mode = smb_get8(&rr);
    smb_skip(&rr, 2 + 2);
    c->max_buf1 = smb_get32(&rr);
    smb_skip(&rr, 4);
    c->skey1 = smb_get32(&rr);
    caps = smb_get32(&rr);
    c->server_time = smb_get64(&rr);
    smb_skip(&rr, 2 + 1);
    if (rr.err || idx != 0)
        return bad_rsp(c);
    c->caps1 = caps;
    if ((caps & (CAP_UNICODE | CAP_LARGE_FILES | CAP_NT_SMBS | CAP_STATUS32 | CAP_EXT_SEC)) !=
            (CAP_UNICODE | CAP_LARGE_FILES | CAP_NT_SMBS | CAP_STATUS32 | CAP_EXT_SEC) ||
        !(mode & 0x01u))
        return SMB_ERR_UNSUPPORTED;
    c->sign_offered1 = (mode & 0x0Cu) != 0;
    if (c->max_buf1 <= 256)
        return bad_rsp(c);
    rd = c->max_buf1 - 128;
    if (rd > IO_V1)
        rd = IO_V1;
    c->rd_max = (caps & CAP_LARGE_READX) ? IO_V1 : rd;
    c->wr_max = (caps & CAP_LARGE_WRITEX) ? IO_V1 : rd;
    big = c->rd_max > c->wr_max ? c->rd_max : c->wr_max;
    if (big + 512 > c->bufcap && (rc = smb_alloc_bufs(c, big + 512)))
        return rc;
    return 0;
}

static int session_setup(smb_conn *c, const uint8_t *blob, uint16_t bloblen, uint32_t *st, smb_buf *rr,
                         uint16_t *action, const uint8_t **rblob, uint16_t *rbloblen)
{
    smb_buf q;
    uint16_t mid, bl;
    uint32_t bc, caps;
    int rc;

    caps = CAP_UNICODE | CAP_NT_SMBS | CAP_STATUS32 | CAP_EXT_SEC | CAP_LARGE_FILES |
           (c->caps1 & (CAP_LARGE_READX | CAP_LARGE_WRITEX));
    put_hdr(c, &q, C_SESSION_SETUP, &mid);
    smb_put8(&q, 12);
    put_andx(&q);
    smb_put16(&q, (uint16_t)(c->bufcap - 4 > 0xFFFFu ? 0xFFFFu : c->bufcap - 4));
    smb_put16(&q, 2);
    smb_put16(&q, 1);
    smb_put32(&q, c->skey1);
    smb_put16(&q, bloblen);
    smb_put32(&q, 0);
    smb_put32(&q, caps);
    bc = bc_begin(&q);
    smb_put_bytes(&q, blob, bloblen);
    if ((rc = put_ustr(&q, "PS2")) || (rc = put_ustr(&q, "PS2")))
        return rc;
    bc_end(&q, bc);
    if ((rc = xchg1(c, &q, C_SESSION_SETUP, mid, st, rr)))
        return rc;
    if (rd16(c->rx + 28))
        c->uid = rd16(c->rx + 28);
    if (*st && *st != STATUS_MORE_PROCESSING)
        return 0;
    if (smb_get8(rr) != 4)
        return bad_rsp(c);
    smb_skip(rr, 4);
    *action = smb_get16(rr);
    bl = smb_get16(rr);
    smb_skip(rr, 2);
    if (rr->err || bl > smb_remaining(rr))
        return bad_rsp(c);
    *rblob = rr->p + rr->pos;
    *rbloblen = bl;
    return 0;
}

int smb1_login(smb_conn *c, const char *user, const char *domain, const char *password)
{
    uint8_t ntlm[64], auth[2048], nth[16], v2[16], cc[8], key[16];
    const uint8_t *blob = NULL;
    uint16_t action = 0, bl = 0;
    smb_buf rr;
    smb_ntlm_challenge ch;
    uint32_t st;
    int rc, al;

    if (c->dead)
        return SMB_ERR_IO;
    if (c->have_session)
        return SMB_ERR_INVAL;
    if ((al = smb_ntlm_build_negotiate(ntlm, sizeof ntlm)) < 0)
        return al;
    if ((rc = session_setup(c, ntlm, (uint16_t)al, &st, &rr, &action, &blob, &bl)))
        return rc;
    if (st != STATUS_MORE_PROCESSING)
        return st ? smb2_status_to_err(st) : SMB_ERR_PROTO;
    if (!c->uid || (rc = smb_ntlm_parse_challenge(blob, bl, &ch))) {
        c->dead = 1;
        return c->uid ? rc : SMB_ERR_PROTO;
    }

    c->x.random(c->ctx, cc, sizeof cc);
    if ((rc = smb_ntlm_nthash(password, nth)) || (rc = smb_ntlmv2_hash(nth, user, domain, v2)))
        goto wipe;
    al = smb_ntlm_build_authenticate(auth, sizeof auth, &ch, user, domain, "PS2", v2, cc,
                                     ch.has_timestamp ? ch.timestamp : c->server_time, key);
    if (al < 0) {
        rc = al;
        goto wipe;
    }
    if ((rc = session_setup(c, auth, (uint16_t)al, &st, &rr, &action, &blob, &bl)))
        goto wipe;
    if (st) {
        rc = smb2_status_to_err(st);
        if (rc == SMB_ERR_IO)
            rc = SMB_ERR_AUTH;
        goto wipe;
    }
    c->have_session = 1;
    c->signing = c->sign_offered1 && !(action & 1u);
    if (c->signing) {
        memcpy(c->key, key, sizeof c->key);
        c->seq1 = 2;
    }
    rc = 0;
wipe:
    memset(key, 0, sizeof key);
    memset(nth, 0, sizeof nth);
    memset(v2, 0, sizeof v2);
    return rc;
}

int smb1_tree_connect(smb_conn *c, const char *unc)
{
    smb_buf q, rr;
    uint16_t mid;
    uint32_t st, bc;
    uint8_t svc[2];
    int rc;

    put_hdr(c, &q, C_TREE_CONNECT, &mid);
    smb_put8(&q, 4);
    put_andx(&q);
    smb_put16(&q, 0);
    smb_put16(&q, 1);
    bc = bc_begin(&q);
    smb_put8(&q, 0);
    if ((rc = put_ustr(&q, unc)))
        return rc;
    smb_put_bytes(&q, "?????", 6);
    bc_end(&q, bc);
    if ((rc = xchg1(c, &q, C_TREE_CONNECT, mid, &st, &rr)))
        return rc;
    if (st)
        return smb2_status_to_err(st);
    if (smb_get8(&rr) != 3)
        return bad_rsp(c);
    smb_skip(&rr, 4 + 2);
    smb_skip(&rr, 2);
    smb_get_bytes(&rr, svc, 2);
    if (rr.err || !rd16(c->rx + 24))
        return bad_rsp(c);
    c->tid1 = rd16(c->rx + 24);
    c->have_tree = 1;
    if (svc[0] != 'A' || svc[1] != ':') {
        smb_buf q2;
        uint16_t m2;
        put_hdr(c, &q2, C_TREE_DISCONNECT, &m2);
        smb_put8(&q2, 0);
        bc = bc_begin(&q2);
        bc_end(&q2, bc);
        simple(c, &q2, C_TREE_DISCONNECT, m2);
        c->have_tree = 0;
        c->tid1 = 0;
        return SMB_ERR_UNSUPPORTED;
    }
    return 0;
}

static int nt_create(smb_conn *c, const char *path, uint32_t access, uint32_t disp, uint32_t opts, uint16_t *fid)
{
    char name[SMB2_NAME_MAX + 2];
    smb_buf q, rr;
    uint16_t mid;
    uint32_t st, bc, u;
    uint8_t dir;
    int rc;

    name[0] = '\\';
    if ((rc = smb_make_name(path, name + 1, sizeof name - 1)))
        return rc;
    if ((rc = smb2_utf16_units(name, &u)))
        return rc;
    put_hdr(c, &q, C_NT_CREATE, &mid);
    smb_put8(&q, 24);
    put_andx(&q);
    smb_put8(&q, 0);
    smb_put16(&q, (uint16_t)(u * 2));
    smb_put32(&q, 0);
    smb_put32(&q, 0);
    smb_put32(&q, access);
    smb_put64(&q, 0);
    smb_put32(&q, 0);
    smb_put32(&q, SMB2_SHARE_READ | SMB2_SHARE_WRITE | SMB2_SHARE_DELETE);
    smb_put32(&q, disp);
    smb_put32(&q, opts);
    smb_put32(&q, 2);
    smb_put8(&q, 0);
    bc = bc_begin(&q);
    if ((rc = put_ustr(&q, name)))
        return rc;
    bc_end(&q, bc);
    if ((rc = xchg1(c, &q, C_NT_CREATE, mid, &st, &rr)))
        return rc;
    if (st)
        return smb2_status_to_err(st);
    if (smb_get8(&rr) != 34)
        return bad_rsp(c);
    smb_skip(&rr, 4 + 1);
    *fid = smb_get16(&rr);
    smb_skip(&rr, 4 + 32 + 4 + 16 + 4);
    dir = smb_get8(&rr);
    if (rr.err)
        return bad_rsp(c);
    (void)dir;
    return 0;
}

static int close_fid(smb_conn *c, uint16_t fid)
{
    smb_buf q;
    uint16_t mid;
    uint32_t bc;
    put_hdr(c, &q, C_CLOSE, &mid);
    smb_put8(&q, 3);
    smb_put16(&q, fid);
    smb_put32(&q, 0xFFFFFFFFu);
    bc = bc_begin(&q);
    bc_end(&q, bc);
    return simple(c, &q, C_CLOSE, mid);
}

int smb1_open(smb_conn *c, smb_file *f, const char *path, int flags)
{
    uint32_t access = SMB2_ACCESS_GENERIC_READ, disp = SMB2_DISP_OPEN;
    if (flags)
        access |= SMB2_ACCESS_GENERIC_WRITE;
    if (flags & SMB_OPEN_TRUNC)
        disp = (flags & SMB_OPEN_CREATE) ? SMB2_DISP_OVERWRITE_IF : SMB2_DISP_OVERWRITE;
    else if (flags & SMB_OPEN_CREATE)
        disp = SMB2_DISP_OPEN_IF;
    return nt_create(c, path, access, disp, SMB2_OPT_NON_DIRECTORY, &f->fid1);
}

int smb1_read(smb_file *f, uint64_t offset, void *buf, uint32_t len)
{
    smb_conn *c = f->c;
    uint32_t total = 0;

    while (total < len) {
        uint32_t n = len - total < c->rd_max ? len - total : c->rd_max;
        uint64_t off = offset + total;
        smb_buf q, rr;
        uint16_t mid;
        uint32_t st, bc, dlen, doff, avail;
        int rc;

        put_hdr(c, &q, C_READ, &mid);
        smb_put8(&q, 12);
        put_andx(&q);
        smb_put16(&q, f->fid1);
        smb_put32(&q, (uint32_t)off);
        smb_put16(&q, (uint16_t)n);
        smb_put16(&q, 0);
        smb_put32(&q, 0);
        smb_put16(&q, 0);
        smb_put32(&q, (uint32_t)(off >> 32));
        bc = bc_begin(&q);
        bc_end(&q, bc);
        if ((rc = xchg1(c, &q, C_READ, mid, &st, &rr)))
            return rc;
        if (st == STATUS_END_OF_FILE)
            break;
        if (st)
            return smb2_status_to_err(st);
        if (smb_get8(&rr) != 12)
            return bad_rsp(c);
        smb_skip(&rr, 4 + 6);
        dlen = smb_get16(&rr);
        doff = smb_get16(&rr);
        if (c->caps1 & CAP_LARGE_READX)
            dlen |= (uint32_t)smb_get16(&rr) << 16;
        else
            smb_skip(&rr, 2);
        smb_skip(&rr, 8);
        avail = rr.cap;
        if (rr.err || dlen > n || doff > avail || dlen > avail - doff)
            return bad_rsp(c);
        if (dlen == 0)
            break;
        memcpy((uint8_t *)buf + total, c->rx + doff, dlen);
        total += dlen;
        if (dlen < n)
            break;
    }
    return (int)total;
}

int smb1_write(smb_file *f, uint64_t offset, const void *buf, uint32_t len)
{
    smb_conn *c = f->c;
    uint32_t total = 0;

    while (total < len) {
        uint32_t n = len - total < c->wr_max ? len - total : c->wr_max;
        uint64_t off = offset + total;
        smb_buf q, rr;
        uint16_t mid;
        uint32_t st, bc, cnt;
        int rc;

        put_hdr(c, &q, C_WRITE, &mid);
        smb_put8(&q, 14);
        put_andx(&q);
        smb_put16(&q, f->fid1);
        smb_put32(&q, (uint32_t)off);
        smb_put32(&q, 0);
        smb_put16(&q, 0);
        smb_put16(&q, 0);
        smb_put16(&q, 0);
        smb_put16(&q, (uint16_t)n);
        smb_put16(&q, 64);
        smb_put32(&q, (uint32_t)(off >> 32));
        bc = bc_begin(&q);
        smb_put8(&q, 0);
        smb_put_bytes(&q, (const uint8_t *)buf + total, n);
        bc_end(&q, bc);
        if ((rc = xchg1(c, &q, C_WRITE, mid, &st, &rr)))
            return rc;
        if (st)
            return smb2_status_to_err(st);
        if (smb_get8(&rr) != 6)
            return bad_rsp(c);
        smb_skip(&rr, 4);
        cnt = smb_get16(&rr);
        smb_skip(&rr, 2);
        cnt |= (uint32_t)smb_get16(&rr) << 16;
        if (rr.err || cnt == 0 || cnt > n)
            return bad_rsp(c);
        total += cnt;
    }
    return (int)total;
}

int smb1_flush(smb_file *f)
{
    smb_conn *c = f->c;
    smb_buf q;
    uint16_t mid;
    uint32_t bc;
    put_hdr(c, &q, C_FLUSH, &mid);
    smb_put8(&q, 1);
    smb_put16(&q, f->fid1);
    bc = bc_begin(&q);
    bc_end(&q, bc);
    return simple(c, &q, C_FLUSH, mid);
}

int smb1_size(smb_file *f, uint64_t *size)
{
    smb_conn *c = f->c;
    smb_buf q, rr, d;
    uint16_t mid, tdc, dc, doff;
    uint32_t st, bc;
    int rc;

    put_hdr(c, &q, C_TRANS2, &mid);
    smb_put8(&q, 15);
    smb_put16(&q, 4);
    smb_put16(&q, 0);
    smb_put16(&q, 2);
    smb_put16(&q, 32);
    smb_put8(&q, 0);
    smb_put8(&q, 0);
    smb_put16(&q, 0);
    smb_put32(&q, 0);
    smb_put16(&q, 0);
    smb_put16(&q, 4);
    smb_put16(&q, 66);
    smb_put16(&q, 0);
    smb_put16(&q, 70);
    smb_put8(&q, 1);
    smb_put8(&q, 0);
    smb_put16(&q, 7);
    bc = bc_begin(&q);
    smb_put8(&q, 0);
    smb_put16(&q, f->fid1);
    smb_put16(&q, 0x0102);
    bc_end(&q, bc);
    if ((rc = xchg1(c, &q, C_TRANS2, mid, &st, &rr)))
        return rc;
    if (st)
        return smb2_status_to_err(st);
    if (smb_get8(&rr) != 10)
        return bad_rsp(c);
    smb_skip(&rr, 2);
    tdc = smb_get16(&rr);
    smb_skip(&rr, 2 + 2 + 2 + 2);
    dc = smb_get16(&rr);
    doff = smb_get16(&rr);
    if (rr.err || dc != tdc || dc < 16 || doff > rr.cap || dc > rr.cap - doff)
        return bad_rsp(c);
    smb_buf_init(&d, c->rx + doff, dc);
    smb_skip(&d, 8);
    *size = smb_get64(&d);
    if (d.err)
        return bad_rsp(c);
    return 0;
}

int smb1_close(smb_file *f)
{
    return close_fid(f->c, f->fid1);
}

int smb1_unlink(smb_conn *c, const char *path)
{
    uint16_t fid;
    int rc = nt_create(c, path, SMB2_ACCESS_DELETE | SMB2_ACCESS_READ_ATTR, SMB2_DISP_OPEN,
                       SMB2_OPT_NON_DIRECTORY | SMB2_OPT_DELETE_ON_CLOSE, &fid);
    if (rc)
        return rc;
    return close_fid(c, fid);
}

int smb1_mkdir(smb_conn *c, const char *path)
{
    uint16_t fid;
    int rc = nt_create(c, path, SMB2_ACCESS_GENERIC_READ, SMB2_DISP_CREATE, SMB2_OPT_DIRECTORY, &fid);
    return rc ? rc : close_fid(c, fid);
}

int smb1_rmdir(smb_conn *c, const char *path)
{
    uint16_t fid;
    int rc = nt_create(c, path, SMB2_ACCESS_DELETE | SMB2_ACCESS_READ_ATTR, SMB2_DISP_OPEN,
                       SMB2_OPT_DIRECTORY | SMB2_OPT_DELETE_ON_CLOSE, &fid);
    return rc ? rc : close_fid(c, fid);
}

static uint32_t t2_begin(smb_conn *c, smb_buf *q, uint16_t *mid, uint16_t sub, uint16_t plen, uint16_t max_param,
                         uint16_t max_data)
{
    uint32_t bc;
    put_hdr(c, q, C_TRANS2, mid);
    smb_put8(q, 15);
    smb_put16(q, plen);
    smb_put16(q, 0);
    smb_put16(q, max_param);
    smb_put16(q, max_data);
    smb_put8(q, 0);
    smb_put8(q, 0);
    smb_put16(q, 0);
    smb_put32(q, 0);
    smb_put16(q, 0);
    smb_put16(q, plen);
    smb_put16(q, 66);
    smb_put16(q, 0);
    smb_put16(q, (uint16_t)(66 + plen));
    smb_put8(q, 1);
    smb_put8(q, 0);
    smb_put16(q, sub);
    bc = bc_begin(q);
    smb_put8(q, 0);
    return bc;
}

static int t2_parse(smb_conn *c, smb_buf *rr, const uint8_t **par, uint16_t *pc, const uint8_t **dat, uint16_t *dc)
{
    uint16_t tpc, tdc, poff, doff;
    if (smb_get8(rr) != 10)
        return bad_rsp(c);
    tpc = smb_get16(rr);
    tdc = smb_get16(rr);
    smb_skip(rr, 2);
    *pc = smb_get16(rr);
    poff = smb_get16(rr);
    smb_skip(rr, 2);
    *dc = smb_get16(rr);
    doff = smb_get16(rr);
    if (rr->err || tpc != *pc || tdc != *dc || poff > rr->cap || *pc > rr->cap - poff || doff > rr->cap ||
        *dc > rr->cap - doff)
        return bad_rsp(c);
    *par = c->rx + poff;
    *dat = c->rx + doff;
    return 0;
}

#define FIND_LEVEL_DIRECTORY_INFO 0x0101u
#define FIND_CLOSE_AT_END 0x0002u
#define FIND_CONTINUE 0x0008u

int smb1_dir_open(smb_conn *c, smb_dir *d, const char *path)
{
    char rel[SMB2_NAME_MAX + 1], name[SMB2_NAME_MAX + 4];
    smb_buf q, rr;
    uint16_t mid, pc, dc;
    uint32_t st, bc, u, n = 0, plen;
    const uint8_t *par, *dat;
    int rc;

    rel[0] = 0;
    if (!smb_is_root(path) && (rc = smb_make_name(path, rel, sizeof rel)))
        return rc;
    name[n++] = '\\';
    if (rel[0]) {
        size_t k = strlen(rel);
        memcpy(name + n, rel, k);
        n += (uint32_t)k;
        name[n++] = '\\';
    }
    name[n++] = '*';
    name[n] = 0;
    if ((rc = smb2_utf16_units(name, &u)))
        return rc;
    plen = 12 + 2 * (u + 1);
    bc = t2_begin(c, &q, &mid, 1, (uint16_t)plen, 10, SMB_DIR_BUF);
    smb_put16(&q, 0x0016);
    smb_put16(&q, 0xFFFF);
    smb_put16(&q, FIND_CLOSE_AT_END);
    smb_put16(&q, FIND_LEVEL_DIRECTORY_INFO);
    smb_put32(&q, 0);
    if ((rc = put_ustr(&q, name)))
        return rc;
    bc_end(&q, bc);
    if ((rc = xchg1(c, &q, C_TRANS2, mid, &st, &rr)))
        return rc;
    if (st == STATUS_NO_SUCH_FILE) {
        d->done = 1;
        return 0;
    }
    if (st)
        return smb2_status_to_err(st);
    if ((rc = t2_parse(c, &rr, &par, &pc, &dat, &dc)))
        return rc;
    if (pc < 10 || dc > SMB_DIR_BUF)
        return bad_rsp(c);
    memcpy(d->buf, dat, dc);
    d->len = dc;
    d->pos = 0;
    d->sid1 = rd16(par);
    d->search_open = !rd16(par + 4);
    d->done = !d->search_open || rd16(par + 2) == 0;
    return 0;
}

int smb1_dir_more(smb_dir *d)
{
    smb_conn *c = d->c;
    smb_buf q, rr;
    uint16_t mid, pc, dc;
    uint32_t st, bc, u, plen;
    const uint8_t *par, *dat;
    int rc;

    if ((rc = smb2_utf16_units(d->last, &u)))
        return rc;
    plen = 12 + 2 * (u + 1);
    bc = t2_begin(c, &q, &mid, 2, (uint16_t)plen, 8, SMB_DIR_BUF);
    smb_put16(&q, d->sid1);
    smb_put16(&q, 0xFFFF);
    smb_put16(&q, FIND_LEVEL_DIRECTORY_INFO);
    smb_put32(&q, 0);
    smb_put16(&q, FIND_CLOSE_AT_END | FIND_CONTINUE);
    if ((rc = put_ustr(&q, d->last)))
        return rc;
    bc_end(&q, bc);
    if ((rc = xchg1(c, &q, C_TRANS2, mid, &st, &rr)))
        return rc;
    d->len = d->pos = 0;
    if (st == STATUS_NO_MORE_FILES) {
        d->done = 1;
        d->search_open = 0;
        return 0;
    }
    if (st)
        return smb2_status_to_err(st);
    if ((rc = t2_parse(c, &rr, &par, &pc, &dat, &dc)))
        return rc;
    if (pc < 8 || dc > SMB_DIR_BUF)
        return bad_rsp(c);
    memcpy(d->buf, dat, dc);
    d->len = dc;
    d->search_open = !rd16(par + 2);
    d->done = !d->search_open || rd16(par) == 0;
    return 0;
}

int smb1_dir_close(smb_dir *d)
{
    smb_conn *c = d->c;
    smb_buf q;
    uint16_t mid;
    uint32_t bc;

    if (!d->search_open)
        return 0;
    put_hdr(c, &q, C_FIND_CLOSE2, &mid);
    smb_put8(&q, 1);
    smb_put16(&q, d->sid1);
    bc = bc_begin(&q);
    bc_end(&q, bc);
    return simple(c, &q, C_FIND_CLOSE2, mid);
}

void smb1_disconnect(smb_conn *c)
{
    smb_buf q;
    uint16_t mid;
    uint32_t bc;

    if (!c->dead && c->have_tree) {
        put_hdr(c, &q, C_TREE_DISCONNECT, &mid);
        smb_put8(&q, 0);
        bc = bc_begin(&q);
        bc_end(&q, bc);
        simple(c, &q, C_TREE_DISCONNECT, mid);
    }
    if (!c->dead && c->have_session) {
        put_hdr(c, &q, C_LOGOFF, &mid);
        smb_put8(&q, 2);
        put_andx(&q);
        bc = bc_begin(&q);
        bc_end(&q, bc);
        simple(c, &q, C_LOGOFF, mid);
    }
}
