/* NTLMv2 authentication, implemented from MS-NLMP. */
#ifndef SMB_NTLMSSP_H
#define SMB_NTLMSSP_H

#include <stdint.h>

#define NTLM_FLAG_UNICODE        0x00000001u
#define NTLM_FLAG_REQUEST_TARGET 0x00000004u
#define NTLM_FLAG_SIGN           0x00000010u
#define NTLM_FLAG_NTLM           0x00000200u
#define NTLM_FLAG_ALWAYS_SIGN    0x00008000u
#define NTLM_FLAG_EXT_SESSEC     0x00080000u
#define NTLM_FLAG_TARGET_INFO    0x00800000u
#define NTLM_FLAG_128            0x20000000u

typedef struct {
    uint8_t server_challenge[8];
    uint32_t flags;
    const uint8_t *target_info; /* points into the parsed message */
    uint32_t target_info_len;
    int has_timestamp;
    uint64_t timestamp; /* FILETIME from the server's MsvAvTimestamp */
} smb_ntlm_challenge;

/* Text is treated as UTF-8 and converted to UTF-16LE (BMP only). Upper-casing
 * for the NTLMv2 user name is ASCII only. Returns 0 or a negative smb_err. */
int smb_ntlm_nthash(const char *password, uint8_t out[16]);
int smb_ntlmv2_hash(const uint8_t nthash[16], const char *user, const char *domain, uint8_t out[16]);

/* Type 1 message. Returns length written or a negative smb_err. */
int smb_ntlm_build_negotiate(uint8_t *out, uint32_t cap);

/* Type 2 message parse; bounds checked, never reads past len. */
int smb_ntlm_parse_challenge(const uint8_t *msg, uint32_t len, smb_ntlm_challenge *out);

/* NTLMv2 proof: computes NTProofStr and the temp blob (the NT response is
 * proof || temp). Also derives the session base key. */
int smb_ntlmv2_response(const uint8_t v2hash[16], const smb_ntlm_challenge *ch,
                        const uint8_t client_challenge[8], uint64_t filetime,
                        uint8_t *nt_resp, uint32_t nt_cap, uint32_t *nt_len,
                        uint8_t session_base_key[16]);

/* Type 3 message. Returns length written or a negative smb_err. */
int smb_ntlm_build_authenticate(uint8_t *out, uint32_t cap, const smb_ntlm_challenge *ch,
                                const char *user, const char *domain, const char *workstation,
                                const uint8_t v2hash[16], const uint8_t client_challenge[8],
                                uint64_t filetime, uint8_t session_base_key[16]);

#endif
