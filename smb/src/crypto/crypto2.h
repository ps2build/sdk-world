/* SHA-256, HMAC-SHA256, AES-128 and AES-CMAC for SMB2/3 signing.
 * Written from FIPS 180-4, FIPS 197, RFC 2104 and RFC 4493. */
#ifndef SMB_CRYPTO2_H
#define SMB_CRYPTO2_H

#include <stdint.h>

typedef struct {
    uint32_t s[8];
    uint64_t len;
    uint8_t buf[64];
    uint32_t used;
} smb_sha256_ctx;

void smb_sha256_init(smb_sha256_ctx *c);
void smb_sha256_update(smb_sha256_ctx *c, const void *data, uint32_t n);
void smb_sha256_final(smb_sha256_ctx *c, uint8_t out[32]);
void smb_hmac_sha256(const void *key, uint32_t keylen, const void *data, uint32_t n, uint8_t out[32]);

void smb_aes128_encrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void smb_aes_cmac(const uint8_t key[16], const void *data, uint32_t n, uint8_t out[16]);

#endif
