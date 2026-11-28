#include "smb2.h"

#include <string.h>

#include "../../include/smb_err.h"

void smb2_put_header(smb_buf *b, const smb2_hdr *h)
{
    smb_put8(b, 0xFE);
    smb_put8(b, 'S');
    smb_put8(b, 'M');
    smb_put8(b, 'B');
    smb_put16(b, SMB2_HDR_SIZE);
    smb_put16(b, h->credit_charge);
    smb_put32(b, h->status);
    smb_put16(b, h->command);
    smb_put16(b, h->credits);
    smb_put32(b, h->flags);
    smb_put32(b, h->next_command);
    smb_put64(b, h->message_id);
    smb_put32(b, 0); /* reserved / async id high */
    smb_put32(b, h->tree_id);
    smb_put64(b, h->session_id);
    smb_put_bytes(b, h->signature, 16);
}

int smb2_get_header(smb_buf *b, smb2_hdr *h)
{
    uint8_t id[4];
    memset(h, 0, sizeof *h);
    smb_get_bytes(b, id, 4);
    if (b->err)
        return b->err;
    if (id[0] != 0xFE || id[1] != 'S' || id[2] != 'M' || id[3] != 'B')
        return SMB_ERR_PROTO;
    if (smb_get16(b) != SMB2_HDR_SIZE)
        return SMB_ERR_PROTO;
    h->credit_charge = smb_get16(b);
    h->status = smb_get32(b);
    h->command = smb_get16(b);
    h->credits = smb_get16(b);
    h->flags = smb_get32(b);
    h->next_command = smb_get32(b);
    h->message_id = smb_get64(b);
    smb_skip(b, 4);
    h->tree_id = smb_get32(b);
    h->session_id = smb_get64(b);
    smb_get_bytes(b, h->signature, 16);
    return b->err;
}

void smb2_put_negotiate_req(smb_buf *b, const uint16_t *dialects, uint16_t ndialects,
                            uint16_t security_mode, uint32_t capabilities, const uint8_t guid[16])
{
    smb_put16(b, 36);
    smb_put16(b, ndialects);
    smb_put16(b, security_mode);
    smb_put16(b, 0);
    smb_put32(b, capabilities);
    smb_put_bytes(b, guid, 16);
    smb_put_zero(b, 8); /* client start time / negotiate contexts: unused below 3.1.1 */
    for (uint16_t i = 0; i < ndialects; i++)
        smb_put16(b, dialects[i]);
}

int smb2_get_negotiate_rsp(smb_buf *b, const uint8_t *msg, uint32_t msglen, smb2_negotiate_rsp *out)
{
    uint16_t sbo, sbl;
    memset(out, 0, sizeof *out);
    if (smb_get16(b) != 65)
        return b->err ? b->err : SMB_ERR_PROTO;
    out->security_mode = smb_get16(b);
    out->dialect = smb_get16(b);
    smb_skip(b, 2); /* negotiate context count */
    smb_get_bytes(b, out->server_guid, 16);
    out->capabilities = smb_get32(b);
    out->max_transact = smb_get32(b);
    out->max_read = smb_get32(b);
    out->max_write = smb_get32(b);
    out->system_time = smb_get64(b);
    smb_skip(b, 8); /* server start time */
    sbo = smb_get16(b);
    sbl = smb_get16(b);
    smb_skip(b, 4);
    if (b->err)
        return b->err;
    if (sbl) {
        /* offset is from the start of the header; it must be past the fixed body */
        if (sbo < SMB2_HDR_SIZE + 64 || sbo > msglen || sbl > msglen - sbo)
            return SMB_ERR_PROTO;
        out->security_blob = msg + sbo;
        out->security_blob_len = sbl;
    }
    return 0;
}

void smb2_put_session_setup_req(smb_buf *b, uint8_t security_mode, const uint8_t *blob, uint16_t blob_len)
{
    smb_put16(b, 25);
    smb_put8(b, 0);
    smb_put8(b, security_mode);
    smb_put32(b, 0);
    smb_put32(b, 0);
    smb_put16(b, SMB2_HDR_SIZE + 24);
    smb_put16(b, blob_len);
    smb_put64(b, 0);
    smb_put_bytes(b, blob, blob_len);
}

int smb2_get_session_setup_rsp(smb_buf *b, const uint8_t *msg, uint32_t msglen, smb2_session_setup_rsp *out)
{
    uint16_t sbo, sbl;
    memset(out, 0, sizeof *out);
    if (smb_get16(b) != 9)
        return b->err ? b->err : SMB_ERR_PROTO;
    out->session_flags = smb_get16(b);
    sbo = smb_get16(b);
    sbl = smb_get16(b);
    if (b->err)
        return b->err;
    if (sbl) {
        if (sbo < SMB2_HDR_SIZE + 8 || sbo > msglen || sbl > msglen - sbo)
            return SMB_ERR_PROTO;
        out->security_blob = msg + sbo;
        out->security_blob_len = sbl;
    }
    return 0;
}

int smb2_utf16_units(const char *s8, uint32_t *units)
{
    const uint8_t *s = (const uint8_t *)s8;
    uint32_t i, n = 0;
    if (!s8)
        return SMB_ERR_INVAL;
    for (i = 0; s[i];) {
        uint32_t c = s[i];
        if (c < 0x80) {
            i += 1;
        } else if ((c & 0xE0) == 0xC0 && c >= 0xC2 && (s[i + 1] & 0xC0) == 0x80) {
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && (s[i + 1] & 0xC0) == 0x80 && (s[i + 2] & 0xC0) == 0x80) {
            uint32_t cp = ((c & 0x0F) << 12) | ((uint32_t)(s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F);
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))
                return SMB_ERR_INVAL;
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && (s[i + 1] & 0xC0) == 0x80 && (s[i + 2] & 0xC0) == 0x80 &&
                   (s[i + 3] & 0xC0) == 0x80) {
            uint32_t cp = ((c & 0x07) << 18) | ((uint32_t)(s[i + 1] & 0x3F) << 12) |
                          ((uint32_t)(s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F);
            if (cp < 0x10000 || cp > 0x10FFFF)
                return SMB_ERR_INVAL;
            i += 4;
            n++;
        } else {
            return SMB_ERR_INVAL;
        }
        n++;
    }
    *units = n;
    return 0;
}

void smb2_put_utf16(smb_buf *b, const char *s8)
{
    const uint8_t *s = (const uint8_t *)s8;
    uint32_t i;
    for (i = 0; s[i];) {
        uint32_t c = s[i];
        if (c < 0x80) {
            i += 1;
        } else if ((c & 0xE0) == 0xC0) {
            c = ((c & 0x1F) << 6) | (s[i + 1] & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0) {
            c = ((c & 0x0F) << 12) | ((uint32_t)(s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F);
            i += 3;
        } else {
            c = ((c & 0x07) << 18) | ((uint32_t)(s[i + 1] & 0x3F) << 12) | ((uint32_t)(s[i + 2] & 0x3F) << 6) |
                (s[i + 3] & 0x3F);
            i += 4;
            c -= 0x10000;
            smb_put16(b, (uint16_t)(0xD800 + (c >> 10)));
            c = 0xDC00 + (c & 0x3FF);
        }
        smb_put16(b, (uint16_t)c);
    }
}

int smb2_utf16_to_utf8(const uint8_t *src, uint32_t bytes, char *dst, uint32_t cap)
{
    uint32_t i, o = 0;
    if (bytes & 1)
        return SMB_ERR_PROTO;
    for (i = 0; i < bytes; i += 2) {
        uint32_t c = src[i] | ((uint32_t)src[i + 1] << 8);
        uint8_t t[4];
        uint32_t k, n;
        if (c >= 0xD800 && c <= 0xDBFF) {
            uint32_t d;
            if (i + 3 >= bytes)
                return SMB_ERR_PROTO;
            d = src[i + 2] | ((uint32_t)src[i + 3] << 8);
            if (d < 0xDC00 || d > 0xDFFF)
                return SMB_ERR_PROTO;
            c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
            i += 2;
        } else if (c >= 0xDC00 && c <= 0xDFFF) {
            return SMB_ERR_PROTO;
        }
        if (c == 0)
            return SMB_ERR_PROTO;
        if (c < 0x80) {
            t[0] = (uint8_t)c;
            n = 1;
        } else if (c < 0x800) {
            t[0] = (uint8_t)(0xC0 | (c >> 6));
            t[1] = (uint8_t)(0x80 | (c & 0x3F));
            n = 2;
        } else if (c < 0x10000) {
            t[0] = (uint8_t)(0xE0 | (c >> 12));
            t[1] = (uint8_t)(0x80 | ((c >> 6) & 0x3F));
            t[2] = (uint8_t)(0x80 | (c & 0x3F));
            n = 3;
        } else {
            t[0] = (uint8_t)(0xF0 | (c >> 18));
            t[1] = (uint8_t)(0x80 | ((c >> 12) & 0x3F));
            t[2] = (uint8_t)(0x80 | ((c >> 6) & 0x3F));
            t[3] = (uint8_t)(0x80 | (c & 0x3F));
            n = 4;
        }
        if (cap == 0 || o + n > cap - 1)
            return SMB_ERR_INVAL;
        for (k = 0; k < n; k++)
            dst[o++] = (char)t[k];
    }
    if (cap == 0)
        return SMB_ERR_INVAL;
    dst[o] = 0;
    return (int)o;
}

int smb2_put_tree_connect_req(smb_buf *b, const char *unc)
{
    uint32_t units;
    int rc = smb2_utf16_units(unc, &units);
    if (rc)
        return rc;
    if (units == 0 || units > 1024)
        return SMB_ERR_INVAL;
    smb_put16(b, 9);
    smb_put16(b, 0);
    smb_put16(b, SMB2_HDR_SIZE + 8);
    smb_put16(b, (uint16_t)(units * 2));
    smb2_put_utf16(b, unc);
    return b->err;
}

int smb2_get_tree_connect_rsp(smb_buf *b, smb2_tree_connect_rsp *out)
{
    memset(out, 0, sizeof *out);
    if (smb_get16(b) != 16)
        return b->err ? b->err : SMB_ERR_PROTO;
    out->share_type = smb_get8(b);
    smb_skip(b, 1);
    out->share_flags = smb_get32(b);
    out->capabilities = smb_get32(b);
    out->maximal_access = smb_get32(b);
    return b->err;
}

#include "../crypto/crypto2.h"

#define SIG_OFF 48u
#define FLAGS_OFF 16u

/* SP800-108 counter-mode KDF, HMAC-SHA256, one 128-bit output block (MS-SMB2 3.1.4.2). */
static void kdf128(const uint8_t key[16], const uint8_t *label, uint32_t llen, const uint8_t *ctx, uint32_t clen,
                   uint8_t out[16])
{
    uint8_t in[4 + 16 + 1 + 16 + 4], full[32];
    uint32_t n = 0;
    in[n++] = 0; in[n++] = 0; in[n++] = 0; in[n++] = 1;
    memcpy(in + n, label, llen);
    n += llen;
    in[n++] = 0;
    memcpy(in + n, ctx, clen);
    n += clen;
    in[n++] = 0; in[n++] = 0; in[n++] = 0; in[n++] = 128;
    smb_hmac_sha256(key, 16, in, n, full);
    memcpy(out, full, 16);
}

int smb2_derive_signing_key(uint16_t dialect, const uint8_t session_key[16], uint8_t out[16])
{
    if (dialect == SMB2_DIALECT_202 || dialect == SMB2_DIALECT_210) {
        memcpy(out, session_key, 16);
        return 0;
    }
    if (dialect == SMB2_DIALECT_300 || dialect == SMB2_DIALECT_302) {
        kdf128(session_key, (const uint8_t *)"SMB2AESCMAC", 12, (const uint8_t *)"SmbSign", 8, out);
        return 0;
    }
    return SMB_ERR_UNSUPPORTED;
}

static void mac(uint16_t dialect, const uint8_t key[16], const uint8_t *msg, uint32_t len, uint8_t out[16])
{
    uint8_t tmp[32];
    if (dialect >= SMB2_DIALECT_300) {
        smb_aes_cmac(key, msg, len, out);
    } else {
        smb_hmac_sha256(key, 16, msg, len, tmp);
        memcpy(out, tmp, 16);
    }
}

static int with_zero_sig(uint16_t dialect, const uint8_t key[16], uint8_t *msg, uint32_t len, uint8_t out[16])
{
    uint8_t saved[16];
    if (len < SMB2_HDR_SIZE)
        return SMB_ERR_INVAL;
    memcpy(saved, msg + SIG_OFF, 16);
    memset(msg + SIG_OFF, 0, 16);
    mac(dialect, key, msg, len, out);
    memcpy(msg + SIG_OFF, saved, 16);
    return 0;
}

int smb2_sign(uint16_t dialect, const uint8_t key[16], uint8_t *msg, uint32_t len)
{
    uint8_t sig[16];
    if (len < SMB2_HDR_SIZE)
        return SMB_ERR_INVAL;
    msg[FLAGS_OFF] |= (uint8_t)SMB2_FLAGS_SIGNED;
    if (with_zero_sig(dialect, key, msg, len, sig))
        return SMB_ERR_INVAL;
    memcpy(msg + SIG_OFF, sig, 16);
    return 0;
}

int smb2_verify(uint16_t dialect, const uint8_t key[16], uint8_t *msg, uint32_t len)
{
    uint8_t sig[16], diff = 0;
    int i;
    if (len < SMB2_HDR_SIZE || !(msg[FLAGS_OFF] & SMB2_FLAGS_SIGNED))
        return SMB_ERR_PROTO;
    with_zero_sig(dialect, key, msg, len, sig);
    for (i = 0; i < 16; i++)
        diff |= (uint8_t)(sig[i] ^ msg[SIG_OFF + i]);
    return diff ? SMB_ERR_AUTH : 0;
}

void smb2_put_logoff_req(smb_buf *b)
{
    smb_put16(b, 4);
    smb_put16(b, 0);
}

void smb2_put_tree_disconnect_req(smb_buf *b)
{
    smb_put16(b, 4);
    smb_put16(b, 0);
}

int smb2_is_interim(const uint8_t *msg, uint32_t len)
{
    uint32_t status, flags;
    if (len < SMB2_HDR_SIZE || memcmp(msg, "\xFE" "SMB", 4))
        return 0;
    status = (uint32_t)msg[8] | ((uint32_t)msg[9] << 8) | ((uint32_t)msg[10] << 16) | ((uint32_t)msg[11] << 24);
    flags = (uint32_t)msg[16] | ((uint32_t)msg[17] << 8) | ((uint32_t)msg[18] << 16) | ((uint32_t)msg[19] << 24);
    return status == SMB2_STATUS_PENDING && (flags & SMB2_FLAGS_ASYNC) && (flags & SMB2_FLAGS_SERVER_TO_REDIR);
}

int smb2_get_empty_rsp(smb_buf *b)
{
    if (smb_get16(b) != 4)
        return b->err ? b->err : SMB_ERR_PROTO;
    smb_skip(b, 2);
    return b->err;
}

int smb2_status_to_err(uint32_t status)
{
    switch (status) {
        case 0x00000000u: return SMB_OK;
        case 0xC0000034u: /* object name not found */
        case 0xC000003Au: /* object path not found */
        case 0xC000000Fu: /* no such file */
        case 0xC00000CCu: /* bad network name */
        case 0xC00000C9u: /* network name deleted */ return SMB_ERR_NOTFOUND;
        case 0xC0000022u: /* access denied */
        case 0xC0000043u: /* sharing violation */
        case 0xC000009Au: /* insufficient resources */
        case 0xC00000A2u: /* media write protected */ return SMB_ERR_ACCESS;
        case 0xC000006Au: /* wrong password */
        case 0xC000006Cu: /* password restriction */
        case 0xC000006Du: /* logon failure */
        case 0xC000006Eu: /* account restriction */
        case 0xC000006Fu: /* invalid logon hours */
        case 0xC0000070u: /* invalid workstation */
        case 0xC0000071u: /* password expired */
        case 0xC0000072u: /* account disabled */
        case 0xC0000193u: /* account expired */
        case 0xC0000224u: /* password must change */
        case 0xC0000234u: /* account locked out */ return SMB_ERR_AUTH;
        case 0xC0000002u: /* not implemented */
        case 0xC00000BBu: /* not supported */ return SMB_ERR_UNSUPPORTED;
        case 0xC000000Du: /* invalid parameter */
        case 0xC0000033u: /* object name invalid */
        case 0xC0000039u: /* object path invalid */
        case 0xC00000BAu: /* is a directory */ return SMB_ERR_INVAL;
        case 0xC0000035u: /* name collision */ return SMB_ERR_EXISTS;
        case 0xC0000101u: /* directory not empty */ return SMB_ERR_NOTEMPTY;
        case 0xC0000103u: /* not a directory */ return SMB_ERR_NOTDIR;
        case 0xC0000203u: /* user session deleted */
        case 0xC000020Cu: /* connection disconnected */
        case 0xC000020Du: /* connection reset */ return SMB_ERR_IO;
        default: return SMB_ERR_IO;
    }
}
