#include <string.h>

#include "crypto.h"

void smb_hmac_md5(const void *key, uint32_t keylen, const void *data, uint32_t n, uint8_t out[16])
{
    uint8_t k[64], pad[64], inner[16];
    smb_md_ctx c;
    memset(k, 0, sizeof k);
    if (keylen > 64) {
        smb_md5_init(&c);
        smb_md5_update(&c, key, keylen);
        smb_md5_final(&c, k);
    } else {
        memcpy(k, key, keylen);
    }
    for (int i = 0; i < 64; i++)
        pad[i] = k[i] ^ 0x36;
    smb_md5_init(&c);
    smb_md5_update(&c, pad, 64);
    smb_md5_update(&c, data, n);
    smb_md5_final(&c, inner);
    for (int i = 0; i < 64; i++)
        pad[i] = k[i] ^ 0x5c;
    smb_md5_init(&c);
    smb_md5_update(&c, pad, 64);
    smb_md5_update(&c, inner, 16);
    smb_md5_final(&c, out);
}
