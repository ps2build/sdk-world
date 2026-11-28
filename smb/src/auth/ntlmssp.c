#include "ntlmssp.h"

#include <string.h>

#include "../crypto/crypto.h"
#include "../../include/smb_err.h"
#include "../smb_wire.h"

#define MAX_TEXT 256

static const uint8_t SIG[8] = {'N', 'T', 'L', 'M', 'S', 'S', 'P', 0};

/* UTF-8 to UTF-16LE, BMP only. Optionally upper-cases ASCII. */
static int to_utf16(const char *s, uint8_t *out, uint32_t cap, uint32_t *outlen, int upper)
{
    uint32_t n = 0;
    const uint8_t *p = (const uint8_t *)s;
    while (*p) {
        uint32_t cp;
        if (*p < 0x80) {
            cp = *p++;
        } else if ((*p & 0xe0) == 0xc0 && (p[1] & 0xc0) == 0x80) {
            cp = ((uint32_t)(*p & 0x1f) << 6) | (p[1] & 0x3f);
            p += 2;
        } else if ((*p & 0xf0) == 0xe0 && (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80) {
            cp = ((uint32_t)(*p & 0x0f) << 12) | ((uint32_t)(p[1] & 0x3f) << 6) | (p[2] & 0x3f);
            p += 3;
        } else {
            return SMB_ERR_UNSUPPORTED; /* invalid or non-BMP */
        }
        if (upper && cp >= 'a' && cp <= 'z')
            cp -= 32;
        if (n + 2 > cap)
            return SMB_ERR_INVAL;
        out[n++] = (uint8_t)cp;
        out[n++] = (uint8_t)(cp >> 8);
    }
    *outlen = n;
    return 0;
}

int smb_ntlm_nthash(const char *password, uint8_t out[16])
{
    uint8_t u[MAX_TEXT * 2];
    uint32_t n;
    smb_md_ctx c;
    int r = to_utf16(password, u, sizeof u, &n, 0);
    if (r)
        return r;
    smb_md4_init(&c);
    smb_md4_update(&c, u, n);
    smb_md4_final(&c, out);
    return 0;
}

int smb_ntlmv2_hash(const uint8_t nthash[16], const char *user, const char *domain, uint8_t out[16])
{
    uint8_t buf[MAX_TEXT * 4];
    uint32_t n1, n2;
    int r = to_utf16(user, buf, MAX_TEXT * 2, &n1, 1);
    if (r)
        return r;
    r = to_utf16(domain, buf + n1, sizeof buf - n1, &n2, 0);
    if (r)
        return r;
    smb_hmac_md5(nthash, 16, buf, n1 + n2, out);
    return 0;
}

int smb_ntlm_build_negotiate(uint8_t *out, uint32_t cap)
{
    smb_buf b;
    smb_buf_init(&b, out, cap);
    smb_put_bytes(&b, SIG, 8);
    smb_put32(&b, 1);
    smb_put32(&b, NTLM_FLAG_UNICODE | NTLM_FLAG_REQUEST_TARGET | NTLM_FLAG_SIGN | NTLM_FLAG_NTLM |
                      NTLM_FLAG_ALWAYS_SIGN | NTLM_FLAG_EXT_SESSEC | NTLM_FLAG_TARGET_INFO | NTLM_FLAG_128);
    smb_put_zero(&b, 16); /* empty domain and workstation fields */
    return b.err ? b.err : (int)b.pos;
}

/* Reads a security buffer descriptor and validates it against the message. */
static int get_field(smb_buf *b, uint32_t msglen, uint32_t *off, uint32_t *len)
{
    uint16_t l = smb_get16(b);
    (void)smb_get16(b); /* max length, ignored */
    uint32_t o = smb_get32(b);
    if (b->err)
        return b->err;
    if (o > msglen || l > msglen - o)
        return SMB_ERR_PROTO;
    *off = o;
    *len = l;
    return 0;
}

int smb_ntlm_parse_challenge(const uint8_t *msg, uint32_t len, smb_ntlm_challenge *out)
{
    smb_buf b;
    uint8_t sig[8];
    uint32_t toff, tlen, ioff, ilen;
    int r;

    memset(out, 0, sizeof *out);
    smb_buf_init(&b, (void *)msg, len);
    smb_get_bytes(&b, sig, 8);
    if (b.err || memcmp(sig, SIG, 8) || smb_get32(&b) != 2)
        return SMB_ERR_PROTO;
    if ((r = get_field(&b, len, &toff, &tlen)))
        return r;
    out->flags = smb_get32(&b);
    smb_get_bytes(&b, out->server_challenge, 8);
    smb_skip(&b, 8);
    if (b.err)
        return b.err;
    if (out->flags & NTLM_FLAG_TARGET_INFO) {
        if ((r = get_field(&b, len, &ioff, &ilen)))
            return r;
        out->target_info = msg + ioff;
        out->target_info_len = ilen;
        /* Walk the AV pairs to find MsvAvTimestamp (7); must end with EOL. */
        smb_buf a;
        int eol = 0;
        smb_buf_init(&a, (void *)out->target_info, ilen);
        while (!a.err && smb_remaining(&a) >= 4) {
            uint16_t id = smb_get16(&a), l = smb_get16(&a);
            if (id == 0) {
                eol = 1;
                break;
            }
            if (id == 7 && l == 8) {
                out->timestamp = smb_get64(&a);
                out->has_timestamp = 1;
            } else {
                smb_skip(&a, l);
            }
        }
        if (a.err || !eol)
            return SMB_ERR_PROTO;
    }
    return 0;
}

int smb_ntlmv2_response(const uint8_t v2hash[16], const smb_ntlm_challenge *ch,
                        const uint8_t client_challenge[8], uint64_t filetime,
                        uint8_t *nt_resp, uint32_t nt_cap, uint32_t *nt_len,
                        uint8_t session_base_key[16])
{
    /* temp = 01 01 | 6 zero | time | client challenge | 4 zero | target info | 4 zero */
    uint32_t tlen = 28 + ch->target_info_len + 4;
    smb_buf b;
    uint8_t proof[16];

    if (16 + tlen > nt_cap)
        return SMB_ERR_INVAL;
    smb_buf_init(&b, nt_resp, nt_cap);
    smb_put_zero(&b, 16); /* proof placeholder */
    smb_put8(&b, 1);
    smb_put8(&b, 1);
    smb_put_zero(&b, 6);
    smb_put64(&b, filetime);
    smb_put_bytes(&b, client_challenge, 8);
    smb_put_zero(&b, 4);
    smb_put_bytes(&b, ch->target_info, ch->target_info_len);
    smb_put_zero(&b, 4);
    if (b.err)
        return b.err;

    /* NTProofStr = HMAC_MD5(v2hash, server challenge || temp) */
    {
        uint8_t tmp[8 + 28 + 4 + 1024];
        if (8 + tlen > sizeof tmp)
            return SMB_ERR_INVAL;
        memcpy(tmp, ch->server_challenge, 8);
        memcpy(tmp + 8, nt_resp + 16, tlen);
        smb_hmac_md5(v2hash, 16, tmp, 8 + tlen, proof);
    }
    memcpy(nt_resp, proof, 16);
    smb_hmac_md5(v2hash, 16, proof, 16, session_base_key);
    *nt_len = 16 + tlen;
    return 0;
}

static void put_field(smb_buf *b, uint32_t len, uint32_t off)
{
    smb_put16(b, (uint16_t)len);
    smb_put16(b, (uint16_t)len);
    smb_put32(b, off);
}

int smb_ntlm_build_authenticate(uint8_t *out, uint32_t cap, const smb_ntlm_challenge *ch,
                                const char *user, const char *domain, const char *workstation,
                                const uint8_t v2hash[16], const uint8_t client_challenge[8],
                                uint64_t filetime, uint8_t session_base_key[16])
{
    uint8_t dom[MAX_TEXT * 2], usr[MAX_TEXT * 2], wks[MAX_TEXT * 2];
    uint8_t nt[16 + 28 + 1024 + 4], lm[24], lmin[16];
    uint32_t dl, ul, wl, nl;
    uint8_t tmp[16];
    int r;
    smb_buf b;

    if ((r = to_utf16(domain, dom, sizeof dom, &dl, 0)) || (r = to_utf16(user, usr, sizeof usr, &ul, 0)) ||
        (r = to_utf16(workstation, wks, sizeof wks, &wl, 0)))
        return r;
    if ((r = smb_ntlmv2_response(v2hash, ch, client_challenge, filetime, nt, sizeof nt, &nl, session_base_key)))
        return r;

    /* LMv2 = HMAC_MD5(v2hash, server challenge || client challenge) || client challenge */
    memcpy(lmin, ch->server_challenge, 8);
    memcpy(lmin + 8, client_challenge, 8);
    smb_hmac_md5(v2hash, 16, lmin, 16, tmp);
    memcpy(lm, tmp, 16);
    memcpy(lm + 16, client_challenge, 8);

    uint32_t off = 64;
    uint32_t o_dom = off, o_usr = o_dom + dl, o_wks = o_usr + ul, o_lm = o_wks + wl, o_nt = o_lm + 24,
             o_key = o_nt + nl;

    smb_buf_init(&b, out, cap);
    smb_put_bytes(&b, SIG, 8);
    smb_put32(&b, 3);
    put_field(&b, 24, o_lm);
    put_field(&b, nl, o_nt);
    put_field(&b, dl, o_dom);
    put_field(&b, ul, o_usr);
    put_field(&b, wl, o_wks);
    put_field(&b, 0, o_key);
    smb_put32(&b, ch->flags & (NTLM_FLAG_UNICODE | NTLM_FLAG_SIGN | NTLM_FLAG_NTLM | NTLM_FLAG_ALWAYS_SIGN |
                               NTLM_FLAG_EXT_SESSEC | NTLM_FLAG_TARGET_INFO | NTLM_FLAG_128));
    smb_put_bytes(&b, dom, dl);
    smb_put_bytes(&b, usr, ul);
    smb_put_bytes(&b, wks, wl);
    smb_put_bytes(&b, lm, 24);
    smb_put_bytes(&b, nt, nl);
    return b.err ? b.err : (int)b.pos;
}
