/* Connection, session and file operations over an smb_xport (SMB 2.x / 3.0.x). */
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "auth/ntlmssp.h"
#include "smb_priv.h"

#define IO_MAX SMB_IO_MAX
#define BUF_MIN SMB_BUF_MIN
#define MAX_INTERIM 16u

int smb_left_ms(smb_conn *c, uint32_t start, uint32_t *left)
{
    uint32_t el = c->x.now_ms(c->ctx) - start;
    if (el >= SMB_TIMEOUT_MS)
        return SMB_ERR_TIMEOUT;
    *left = SMB_TIMEOUT_MS - el;
    return 0;
}

int smb_send_all(smb_conn *c, const uint8_t *p, uint32_t n, uint32_t start)
{
    while (n) {
        uint32_t left;
        int rc = smb_left_ms(c, start, &left);
        if (rc)
            return rc;
        rc = c->x.send(c->ctx, p, n, left);
        if (rc == 0)
            return SMB_ERR_TIMEOUT;
        if (rc < 0)
            return rc;
        if ((uint32_t)rc > n)
            return SMB_ERR_IO;
        p += rc;
        n -= (uint32_t)rc;
    }
    return 0;
}

static int recv_all(smb_conn *c, uint8_t *p, uint32_t n, uint32_t start)
{
    while (n) {
        uint32_t left;
        int rc = smb_left_ms(c, start, &left);
        if (rc)
            return rc;
        rc = c->x.recv(c->ctx, p, n, left);
        if (rc == 0)
            return SMB_ERR_TIMEOUT;
        if (rc < 0)
            return rc;
        if ((uint32_t)rc > n)
            return SMB_ERR_IO;
        p += rc;
        n -= (uint32_t)rc;
    }
    return 0;
}

int smb_recv_msg(smb_conn *c, uint32_t start, uint32_t *len)
{
    uint8_t h[4];
    uint32_t n;
    int rc = recv_all(c, h, 4, start);
    if (rc)
        return rc;
    if (h[0] != 0)
        return SMB_ERR_PROTO;
    n = ((uint32_t)h[1] << 16) | ((uint32_t)h[2] << 8) | h[3];
    if (n < (c->v1 ? 35u : SMB2_HDR_SIZE) || n > c->bufcap)
        return SMB_ERR_PROTO;
    rc = recv_all(c, c->rx, n, start);
    if (rc)
        return rc;
    *len = n;
    return 0;
}

/* Request bodies are built in c->tx + 4; xchg frames, signs, sends and reads the
 * matching reply. Any failure here leaves the stream in an unknown state, so the
 * connection is marked dead. `rr` is positioned after the reply header. */
static void begin(smb_conn *c, smb_buf *q, uint16_t cmd, uint16_t charge, uint64_t *mid)
{
    smb2_hdr h;
    memset(&h, 0, sizeof h);
    h.command = cmd;
    h.credit_charge = charge;
    h.credits = 1;
    h.message_id = *mid = c->mid++;
    h.session_id = c->session_id;
    h.tree_id = c->tree_id;
    smb_buf_init(q, c->tx + 4, c->bufcap - 4);
    smb2_put_header(q, &h);
}

static int xchg_inner(smb_conn *c, smb_buf *q, uint16_t cmd, uint64_t mid, smb2_hdr *gh, smb_buf *rr)
{
    uint32_t start = c->x.now_ms(c->ctx), len, interim = 0;
    int rc;

    if (q->err)
        return q->err;
    if (c->signing && (rc = smb2_sign(c->dialect, c->key, q->p, q->pos)))
        return rc;
    c->tx[0] = 0;
    c->tx[1] = (uint8_t)(q->pos >> 16);
    c->tx[2] = (uint8_t)(q->pos >> 8);
    c->tx[3] = (uint8_t)q->pos;
    if ((rc = smb_send_all(c, c->tx, q->pos + 4, start)))
        return rc;
    for (;;) {
        if ((rc = smb_recv_msg(c, start, &len)))
            return rc;
        smb_buf_init(rr, c->rx, len);
        if ((rc = smb2_get_header(rr, gh)))
            return rc;
        if (!(gh->flags & SMB2_FLAGS_SERVER_TO_REDIR))
            return SMB_ERR_PROTO;
        if (smb2_is_interim(c->rx, len) || gh->message_id == ~(uint64_t)0) {
            if (++interim > MAX_INTERIM)
                return SMB_ERR_PROTO;
            start = c->x.now_ms(c->ctx);
            continue;
        }
        break;
    }
    if (gh->message_id != mid || gh->command != cmd)
        return SMB_ERR_PROTO;
    if (c->signing) {
        if (!(gh->flags & SMB2_FLAGS_SIGNED))
            return SMB_ERR_AUTH;
        if ((rc = smb2_verify(c->dialect, c->key, c->rx, len)))
            return rc;
    } else if (c->verify_final && gh->status == 0 && (gh->flags & SMB2_FLAGS_SIGNED)) {
        if ((rc = smb2_verify(c->dialect, c->key, c->rx, len)))
            return rc;
    }
    return 0;
}

static int xchg(smb_conn *c, smb_buf *q, uint16_t cmd, uint64_t mid, smb2_hdr *gh, smb_buf *rr)
{
    int rc;
    if (c->dead)
        return SMB_ERR_IO;
    rc = xchg_inner(c, q, cmd, mid, gh, rr);
    if (rc && !q->err)
        c->dead = 1;
    return rc;
}

int smb_alloc_bufs(smb_conn *c, uint32_t cap)
{
    uint8_t *tx = realloc(c->tx, cap), *rx;
    if (!tx)
        return SMB_ERR_NOMEM;
    c->tx = tx;
    rx = realloc(c->rx, cap);
    if (!rx)
        return SMB_ERR_NOMEM;
    c->rx = rx;
    c->bufcap = cap;
    return 0;
}

int smb_connect(smb_conn **out, const smb_xport *x, void *ctx, enum smb_dialect want)
{
    static const uint16_t all[] = {SMB2_DIALECT_202, SMB2_DIALECT_210, SMB2_DIALECT_300, SMB2_DIALECT_302};
    const uint16_t *list = all;
    uint16_t nlist = 4, i;
    smb_conn *c;
    smb_buf q, rr;
    smb2_hdr gh;
    smb2_negotiate_rsp n;
    uint8_t guid[16];
    uint64_t mid;
    int rc;

    if (!out || !x || !x->send || !x->recv || !x->now_ms || !x->random)
        return SMB_ERR_INVAL;
    *out = NULL;
    switch (want) {
        case SMB_DIALECT_AUTO: break;
        case SMB_DIALECT_2: nlist = 2; break;
        case SMB_DIALECT_3: list = all + 2; nlist = 2; break;
        case SMB_DIALECT_1: break;
        default: return SMB_ERR_UNSUPPORTED;
    }
    c = calloc(1, sizeof *c);
    if (!c)
        return SMB_ERR_NOMEM;
    c->x = *x;
    c->ctx = ctx;
    if ((rc = smb_alloc_bufs(c, BUF_MIN)))
        goto fail;
    if (want == SMB_DIALECT_1) {
        if ((rc = smb1_connect(c)))
            goto fail;
        *out = c;
        return 0;
    }

    c->x.random(ctx, guid, sizeof guid);
    begin(c, &q, SMB2_NEGOTIATE, 0, &mid);
    smb2_put_negotiate_req(&q, list, nlist, SMB2_SIGNING_ENABLED, 0, guid);
    if ((rc = xchg(c, &q, SMB2_NEGOTIATE, mid, &gh, &rr)))
        goto fail;
    if (gh.status) {
        rc = smb2_status_to_err(gh.status);
        goto fail;
    }
    if ((rc = smb2_get_negotiate_rsp(&rr, c->rx, rr.cap, &n)))
        goto fail;
    for (i = 0; i < nlist && list[i] != n.dialect; i++)
        ;
    if (i == nlist || !n.max_read || !n.max_write) {
        rc = SMB_ERR_PROTO;
        goto fail;
    }
    c->dialect = n.dialect;
    c->server_time = n.system_time;
    c->rd_max = n.max_read < IO_MAX ? n.max_read : IO_MAX;
    c->wr_max = n.max_write < IO_MAX ? n.max_write : IO_MAX;
    {
        uint32_t big = c->rd_max > c->wr_max ? c->rd_max : c->wr_max;
        if (big + 512 > c->bufcap && (rc = smb_alloc_bufs(c, big + 512)))
            goto fail;
    }
    *out = c;
    return 0;
fail:
    free(c->tx);
    free(c->rx);
    free(c);
    return rc;
}

int smb_login(smb_conn *c, const char *user, const char *domain, const char *password)
{
    uint8_t ntlm[64], auth[2048], nth[16], v2[16], cc[8], key[16];
    smb_buf q, rr;
    smb2_hdr gh;
    smb2_session_setup_rsp ss;
    smb_ntlm_challenge ch;
    uint64_t mid;
    int rc, al;

    if (!c || !user || !password)
        return SMB_ERR_INVAL;
    if (c->dead)
        return SMB_ERR_IO;
    if (c->have_session)
        return SMB_ERR_INVAL;
    if (!domain)
        domain = "";
    if (c->v1)
        return smb1_login(c, user, domain, password);

    if ((al = smb_ntlm_build_negotiate(ntlm, sizeof ntlm)) < 0)
        return al;
    begin(c, &q, SMB2_SESSION_SETUP, 0, &mid);
    smb2_put_session_setup_req(&q, SMB2_SIGNING_ENABLED, ntlm, (uint16_t)al);
    if ((rc = xchg(c, &q, SMB2_SESSION_SETUP, mid, &gh, &rr)))
        return rc;
    if (gh.status != SMB2_STATUS_MORE_PROCESSING)
        return gh.status ? smb2_status_to_err(gh.status) : SMB_ERR_PROTO;
    if (!gh.session_id)
        return c->dead = 1, SMB_ERR_PROTO;
    if ((rc = smb2_get_session_setup_rsp(&rr, c->rx, rr.cap, &ss)) ||
        (rc = smb_ntlm_parse_challenge(ss.security_blob, ss.security_blob_len, &ch))) {
        c->dead = 1;
        return rc;
    }
    c->session_id = gh.session_id;

    c->x.random(c->ctx, cc, sizeof cc);
    if ((rc = smb_ntlm_nthash(password, nth)) || (rc = smb_ntlmv2_hash(nth, user, domain, v2)))
        goto wipe;
    al = smb_ntlm_build_authenticate(auth, sizeof auth, &ch, user, domain, "PS2", v2, cc,
                                     ch.has_timestamp ? ch.timestamp : c->server_time, key);
    if (al < 0) {
        rc = al;
        goto wipe;
    }
    if ((rc = smb2_derive_signing_key(c->dialect, key, c->key)) == 0)
        c->verify_final = 1;
    begin(c, &q, SMB2_SESSION_SETUP, 0, &mid);
    smb2_put_session_setup_req(&q, SMB2_SIGNING_ENABLED, auth, (uint16_t)al);
    if ((rc = xchg(c, &q, SMB2_SESSION_SETUP, mid, &gh, &rr)))
        goto wipe;
    c->verify_final = 0;
    if (gh.status) {
        rc = smb2_status_to_err(gh.status);
        if (rc == SMB_ERR_IO)
            rc = SMB_ERR_AUTH;
        goto wipe;
    }
    if ((rc = smb2_get_session_setup_rsp(&rr, c->rx, rr.cap, &ss))) {
        c->dead = 1;
        goto wipe;
    }
    c->have_session = 1;
    c->signing = !(ss.session_flags & (SMB2_SESSION_FLAG_GUEST | SMB2_SESSION_FLAG_NULL));
    if (c->signing && smb2_derive_signing_key(c->dialect, key, c->key))
        c->signing = 0;
    rc = 0;
wipe:
    c->verify_final = 0;
    memset(key, 0, sizeof key);
    memset(nth, 0, sizeof nth);
    memset(v2, 0, sizeof v2);
    if (rc)
        memset(c->key, 0, sizeof c->key);
    return rc;
}

static int tree_disconnect(smb_conn *c)
{
    smb_buf q, rr;
    smb2_hdr gh;
    uint64_t mid;
    int rc;
    begin(c, &q, SMB2_TREE_DISCONNECT, 0, &mid);
    smb2_put_tree_disconnect_req(&q);
    rc = xchg(c, &q, SMB2_TREE_DISCONNECT, mid, &gh, &rr);
    c->have_tree = 0;
    c->tree_id = 0;
    return rc;
}

int smb_tree_connect(smb_conn *c, const char *unc)
{
    char buf[512];
    size_t i, n;
    smb_buf q, rr;
    smb2_hdr gh;
    smb2_tree_connect_rsp tc;
    uint64_t mid;
    int rc;

    if (!c || !unc)
        return SMB_ERR_INVAL;
    if (c->dead)
        return SMB_ERR_IO;
    if (!c->have_session || c->have_tree)
        return SMB_ERR_INVAL;
    n = strlen(unc);
    if (n < 5 || n >= sizeof buf)
        return SMB_ERR_INVAL;
    for (i = 0; i < n; i++)
        buf[i] = unc[i] == '/' ? '\\' : unc[i];
    buf[n] = 0;
    if (buf[0] != '\\' || buf[1] != '\\')
        return SMB_ERR_INVAL;
    if (c->v1)
        return smb1_tree_connect(c, buf);

    begin(c, &q, SMB2_TREE_CONNECT, 0, &mid);
    if ((rc = smb2_put_tree_connect_req(&q, buf)))
        return rc;
    if ((rc = xchg(c, &q, SMB2_TREE_CONNECT, mid, &gh, &rr)))
        return rc;
    if (gh.status)
        return smb2_status_to_err(gh.status);
    if ((rc = smb2_get_tree_connect_rsp(&rr, &tc))) {
        c->dead = 1;
        return rc;
    }
    c->tree_id = gh.tree_id;
    c->have_tree = 1;
    if (tc.share_type != SMB2_SHARE_DISK) {
        tree_disconnect(c);
        return SMB_ERR_UNSUPPORTED;
    }
    return 0;
}

int smb_make_name(const char *path, char *out, size_t cap)
{
    size_t n = 0;
    while (*path == '/' || *path == '\\')
        path++;
    for (; *path; path++) {
        if (n + 1 >= cap)
            return SMB_ERR_INVAL;
        out[n++] = *path == '/' ? '\\' : *path;
    }
    while (n && out[n - 1] == '\\')
        n--;
    out[n] = 0;
    return n ? 0 : SMB_ERR_INVAL;
}

static int create_named(smb_conn *c, const char *name, uint32_t access, uint32_t disp, uint32_t opts,
                        smb2_create_rsp *cr)
{
    smb2_create_params p;
    smb_buf q, rr;
    smb2_hdr gh;
    uint64_t mid;
    int rc;

    p.desired_access = access;
    p.file_attributes = 0;
    p.share_access = SMB2_SHARE_READ | SMB2_SHARE_WRITE | SMB2_SHARE_DELETE;
    p.create_disposition = disp;
    p.create_options = opts;
    begin(c, &q, SMB2_CREATE, 0, &mid);
    if ((rc = smb2_put_create_req(&q, name, &p)))
        return rc;
    if ((rc = xchg(c, &q, SMB2_CREATE, mid, &gh, &rr)))
        return rc;
    if (gh.status)
        return smb2_status_to_err(gh.status);
    if ((rc = smb2_get_create_rsp(&rr, cr)))
        c->dead = 1;
    return rc;
}

int smb_is_root(const char *path)
{
    while (*path == '/' || *path == '\\')
        path++;
    return *path == 0;
}

static int create(smb_conn *c, const char *path, uint32_t access, uint32_t disp, uint32_t opts, smb2_create_rsp *cr)
{
    char name[SMB2_NAME_MAX + 1];
    int rc = smb_make_name(path, name, sizeof name);
    return rc ? rc : create_named(c, name, access, disp, opts, cr);
}

static int close_id(smb_conn *c, const smb2_file_id *id)
{
    smb_buf q, rr;
    smb2_hdr gh;
    uint64_t mid;
    smb2_close_rsp cl;
    int rc;
    begin(c, &q, SMB2_CLOSE, 0, &mid);
    smb2_put_close_req(&q, id);
    if ((rc = xchg(c, &q, SMB2_CLOSE, mid, &gh, &rr)))
        return rc;
    if (gh.status)
        return smb2_status_to_err(gh.status);
    if ((rc = smb2_get_close_rsp(&rr, &cl)))
        c->dead = 1;
    return rc;
}

int smb_open(smb_conn *c, smb_file **out, const char *path, int flags)
{
    uint32_t access = SMB2_ACCESS_GENERIC_READ, disp = SMB2_DISP_OPEN;
    smb2_create_rsp cr;
    smb_file *f;
    int rc;

    if (!c || !out || !path || (flags & ~(SMB_OPEN_WRITE | SMB_OPEN_CREATE | SMB_OPEN_TRUNC)))
        return SMB_ERR_INVAL;
    *out = NULL;
    if (c->dead)
        return SMB_ERR_IO;
    if (!c->have_tree)
        return SMB_ERR_INVAL;
    if (flags)
        access |= SMB2_ACCESS_GENERIC_WRITE;
    if (flags & SMB_OPEN_TRUNC)
        disp = (flags & SMB_OPEN_CREATE) ? SMB2_DISP_OVERWRITE_IF : SMB2_DISP_OVERWRITE;
    else if (flags & SMB_OPEN_CREATE)
        disp = SMB2_DISP_OPEN_IF;
    f = calloc(1, sizeof *f);
    if (!f)
        return SMB_ERR_NOMEM;
    f->c = c;
    rc = c->v1 ? smb1_open(c, f, path, flags) : create(c, path, access, disp, SMB2_OPT_NON_DIRECTORY, &cr);
    if (rc) {
        free(f);
        return rc;
    }
    if (!c->v1)
        f->id = cr.id;
    c->open_files++;
    *out = f;
    return 0;
}

int smb_read(smb_file *f, uint64_t offset, void *buf, uint32_t len)
{
    smb_conn *c;
    uint32_t total = 0;

    if (!f || (!buf && len) || len > INT_MAX)
        return SMB_ERR_INVAL;
    c = f->c;
    if (c->v1)
        return smb1_read(f, offset, buf, len);
    while (total < len) {
        uint32_t n = len - total < c->rd_max ? len - total : c->rd_max;
        smb_buf q, rr;
        smb2_hdr gh;
        smb2_read_rsp rd;
        uint64_t mid;
        int rc;

        begin(c, &q, SMB2_READ, c->dialect > SMB2_DIALECT_202 ? 1 : 0, &mid);
        smb2_put_read_req(&q, &f->id, offset + total, n);
        if ((rc = xchg(c, &q, SMB2_READ, mid, &gh, &rr)))
            return rc;
        if (gh.status == SMB2_STATUS_END_OF_FILE)
            break;
        if (gh.status)
            return smb2_status_to_err(gh.status);
        if ((rc = smb2_get_read_rsp(&rr, c->rx, rr.cap, &rd)) || rd.data_len > n) {
            c->dead = 1;
            return rc ? rc : SMB_ERR_PROTO;
        }
        memcpy((uint8_t *)buf + total, rd.data, rd.data_len);
        total += rd.data_len;
        if (rd.data_len < n)
            break;
    }
    return (int)total;
}

int smb_write(smb_file *f, uint64_t offset, const void *buf, uint32_t len)
{
    smb_conn *c;
    uint32_t total = 0;

    if (!f || (!buf && len) || len > INT_MAX)
        return SMB_ERR_INVAL;
    c = f->c;
    if (c->v1)
        return smb1_write(f, offset, buf, len);
    while (total < len) {
        uint32_t n = len - total < c->wr_max ? len - total : c->wr_max, cnt;
        smb_buf q, rr;
        smb2_hdr gh;
        uint64_t mid;
        int rc;

        begin(c, &q, SMB2_WRITE, c->dialect > SMB2_DIALECT_202 ? 1 : 0, &mid);
        smb2_put_write_req(&q, &f->id, offset + total, (const uint8_t *)buf + total, n);
        if ((rc = xchg(c, &q, SMB2_WRITE, mid, &gh, &rr)))
            return rc;
        if (gh.status)
            return smb2_status_to_err(gh.status);
        if ((rc = smb2_get_write_rsp(&rr, &cnt)) || cnt == 0 || cnt > n) {
            c->dead = 1;
            return rc ? rc : SMB_ERR_PROTO;
        }
        total += cnt;
    }
    return (int)total;
}

int smb_flush(smb_file *f)
{
    smb_conn *c;
    smb_buf q, rr;
    smb2_hdr gh;
    uint64_t mid;
    int rc;

    if (!f)
        return SMB_ERR_INVAL;
    c = f->c;
    if (c->v1)
        return smb1_flush(f);
    begin(c, &q, SMB2_FLUSH, 0, &mid);
    smb2_put_flush_req(&q, &f->id);
    if ((rc = xchg(c, &q, SMB2_FLUSH, mid, &gh, &rr)))
        return rc;
    if (gh.status)
        return smb2_status_to_err(gh.status);
    if ((rc = smb2_get_flush_rsp(&rr)))
        c->dead = 1;
    return rc;
}

int smb_size(smb_file *f, uint64_t *size)
{
    smb_conn *c;
    smb_buf q, rr;
    smb2_hdr gh;
    smb2_query_info_rsp qi;
    smb2_file_standard st;
    uint64_t mid;
    int rc;

    if (!f || !size)
        return SMB_ERR_INVAL;
    c = f->c;
    if (c->v1)
        return smb1_size(f, size);
    begin(c, &q, SMB2_QUERY_INFO, 0, &mid);
    smb2_put_query_info_req(&q, &f->id, SMB2_FILE_STANDARD_INFO, 64);
    if ((rc = xchg(c, &q, SMB2_QUERY_INFO, mid, &gh, &rr)))
        return rc;
    if (gh.status)
        return smb2_status_to_err(gh.status);
    if ((rc = smb2_get_query_info_rsp(&rr, c->rx, rr.cap, &qi)) || (rc = smb2_parse_file_standard(&qi, &st))) {
        c->dead = 1;
        return rc;
    }
    *size = st.end_of_file;
    return 0;
}

int smb_close(smb_file *f)
{
    smb_conn *c;
    int rc;

    if (!f)
        return SMB_ERR_INVAL;
    c = f->c;
    rc = c->v1 ? smb1_close(f) : close_id(c, &f->id);
    c->open_files--;
    free(f);
    return rc;
}

int smb_unlink(smb_conn *c, const char *path)
{
    smb2_create_rsp cr;
    int rc;

    if (!c || !path)
        return SMB_ERR_INVAL;
    if (c->dead)
        return SMB_ERR_IO;
    if (!c->have_tree)
        return SMB_ERR_INVAL;
    if (c->v1)
        return smb1_unlink(c, path);
    if ((rc = create(c, path, SMB2_ACCESS_DELETE | SMB2_ACCESS_READ_ATTR, SMB2_DISP_OPEN,
                     SMB2_OPT_NON_DIRECTORY | SMB2_OPT_DELETE_ON_CLOSE, &cr)))
        return rc;
    return close_id(c, &cr.id);
}

int smb_mkdir(smb_conn *c, const char *path)
{
    smb2_create_rsp cr;
    int rc;

    if (!c || !path)
        return SMB_ERR_INVAL;
    if (c->dead)
        return SMB_ERR_IO;
    if (!c->have_tree)
        return SMB_ERR_INVAL;
    if (c->v1)
        return smb1_mkdir(c, path);
    if ((rc = create(c, path, SMB2_ACCESS_GENERIC_READ, SMB2_DISP_CREATE, SMB2_OPT_DIRECTORY, &cr)))
        return rc;
    return close_id(c, &cr.id);
}

int smb_rmdir(smb_conn *c, const char *path)
{
    smb2_create_rsp cr;
    int rc;

    if (!c || !path)
        return SMB_ERR_INVAL;
    if (c->dead)
        return SMB_ERR_IO;
    if (!c->have_tree)
        return SMB_ERR_INVAL;
    if (smb_is_root(path))
        return SMB_ERR_INVAL;
    {
        smb_dir *d;
        smb_dirent e;
        if ((rc = smb_opendir(c, &d, path)))
            return rc;
        rc = smb_readdir(d, &e);
        smb_closedir(d);
        if (rc < 0)
            return rc;
        if (rc == 1)
            return SMB_ERR_NOTEMPTY;
    }
    if (c->v1)
        return smb1_rmdir(c, path);
    if ((rc = create(c, path, SMB2_ACCESS_DELETE | SMB2_ACCESS_READ_ATTR, SMB2_DISP_OPEN,
                     SMB2_OPT_DIRECTORY | SMB2_OPT_DELETE_ON_CLOSE, &cr)))
        return rc;
    return close_id(c, &cr.id);
}

static int dir_more2(smb_dir *d)
{
    smb_conn *c = d->c;
    smb_buf q, rr;
    smb2_hdr gh;
    smb2_query_dir_rsp qr;
    uint64_t mid;
    int rc;

    begin(c, &q, SMB2_QUERY_DIRECTORY, c->dialect > SMB2_DIALECT_202 ? 1 : 0, &mid);
    if ((rc = smb2_put_query_directory_req(&q, &d->id, d->started ? 0 : SMB2_QD_RESTART_SCANS, "*", SMB_DIR_BUF)))
        return rc;
    d->started = 1;
    if ((rc = xchg(c, &q, SMB2_QUERY_DIRECTORY, mid, &gh, &rr)))
        return rc;
    d->len = d->pos = 0;
    if (gh.status == SMB2_STATUS_NO_MORE_FILES) {
        d->done = 1;
        return 0;
    }
    if (gh.status)
        return smb2_status_to_err(gh.status);
    if ((rc = smb2_get_query_directory_rsp(&rr, c->rx, rr.cap, &qr)) || qr.data_len > SMB_DIR_BUF) {
        c->dead = 1;
        return rc ? rc : SMB_ERR_PROTO;
    }
    memcpy(d->buf, qr.data, qr.data_len);
    d->len = qr.data_len;
    return 0;
}

int smb_opendir(smb_conn *c, smb_dir **out, const char *path)
{
    smb2_create_rsp cr;
    smb_dir *d;
    int rc;

    if (!c || !out || !path)
        return SMB_ERR_INVAL;
    *out = NULL;
    if (c->dead)
        return SMB_ERR_IO;
    if (!c->have_tree)
        return SMB_ERR_INVAL;
    d = calloc(1, sizeof *d);
    if (!d)
        return SMB_ERR_NOMEM;
    d->buf = malloc(SMB_DIR_BUF);
    if (!d->buf) {
        free(d);
        return SMB_ERR_NOMEM;
    }
    d->c = c;
    if (c->v1) {
        rc = smb1_dir_open(c, d, path);
    } else {
        char name[SMB2_NAME_MAX + 1];
        name[0] = 0;
        rc = smb_is_root(path) ? 0 : smb_make_name(path, name, sizeof name);
        if (!rc)
            rc = create_named(c, name, SMB2_ACCESS_GENERIC_READ, SMB2_DISP_OPEN, SMB2_OPT_DIRECTORY, &cr);
        if (!rc)
            d->id = cr.id;
    }
    if (rc) {
        free(d->buf);
        free(d);
        return rc;
    }
    c->open_files++;
    *out = d;
    return 0;
}

int smb_readdir(smb_dir *d, smb_dirent *e)
{
    smb_conn *c;

    if (!d || !e)
        return SMB_ERR_INVAL;
    c = d->c;
    for (;;) {
        smb2_query_dir_rsp r;
        smb2_dir_entry de;
        int rc;

        if (c->dead)
            return SMB_ERR_IO;
        if (d->pos >= d->len) {
            if (d->done)
                return 0;
            if ((rc = c->v1 ? smb1_dir_more(d) : dir_more2(d)))
                return rc;
            continue;
        }
        r.data = d->buf;
        r.data_len = d->len;
        rc = smb2_dir_next(&r, &d->pos, &de);
        if (rc < 0) {
            c->dead = 1;
            return rc;
        }
        if (rc == 0) {
            d->pos = d->len;
            continue;
        }
        if (c->v1)
            memcpy(d->last, de.name, strlen(de.name) + 1);
        if (!strcmp(de.name, ".") || !strcmp(de.name, ".."))
            continue;
        memcpy(e->name, de.name, strlen(de.name) + 1);
        e->size = de.end_of_file;
        e->attrs = de.file_attributes;
        e->mtime = de.last_write_time;
        e->ctime = de.creation_time;
        return 1;
    }
}

int smb_closedir(smb_dir *d)
{
    smb_conn *c;
    int rc;

    if (!d)
        return SMB_ERR_INVAL;
    c = d->c;
    rc = c->v1 ? smb1_dir_close(d) : close_id(c, &d->id);
    c->open_files--;
    free(d->buf);
    free(d);
    return rc;
}

void smb_disconnect(smb_conn *c)
{
    if (!c)
        return;
    if (c->v1) {
        smb1_disconnect(c);
        goto done;
    }
    if (!c->dead && c->have_tree)
        tree_disconnect(c);
    if (!c->dead && c->have_session) {
        smb_buf q, rr;
        smb2_hdr gh;
        uint64_t mid;
        begin(c, &q, SMB2_LOGOFF, 0, &mid);
        smb2_put_logoff_req(&q);
        xchg(c, &q, SMB2_LOGOFF, mid, &gh, &rr);
    }
done:
    memset(c->key, 0, sizeof c->key);
    free(c->tx);
    free(c->rx);
    free(c);
}

uint16_t smb_dialect_code(const smb_conn *c)
{
    if (!c)
        return 0;
    return c->v1 ? (uint16_t)SMB_DIALECT_CODE_NT1 : c->dialect;
}
