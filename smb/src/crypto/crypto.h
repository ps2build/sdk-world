/* Hash primitives needed by NTLM. Written from RFC 1320, 1321 and 2104. */
#ifndef SMB_CRYPTO_H
#define SMB_CRYPTO_H

#include <stdint.h>

typedef struct {
    uint32_t s[4];
    uint64_t len;
    uint8_t buf[64];
    uint32_t used;
} smb_md_ctx;

void smb_md4_init(smb_md_ctx *c);
void smb_md4_update(smb_md_ctx *c, const void *data, uint32_t n);
void smb_md4_final(smb_md_ctx *c, uint8_t out[16]);

void smb_md5_init(smb_md_ctx *c);
void smb_md5_update(smb_md_ctx *c, const void *data, uint32_t n);
void smb_md5_final(smb_md_ctx *c, uint8_t out[16]);

void smb_hmac_md5(const void *key, uint32_t keylen, const void *data, uint32_t n, uint8_t out[16]);

#endif
