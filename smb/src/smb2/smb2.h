/* SMB2/3 message encoding, implemented from MS-SMB2. */
#ifndef SMB2_H
#define SMB2_H

#include <stdint.h>

#include "../smb_wire.h"

#define SMB2_HDR_SIZE 64u

enum smb2_cmd {
    SMB2_NEGOTIATE = 0,
    SMB2_SESSION_SETUP = 1,
    SMB2_LOGOFF = 2,
    SMB2_TREE_CONNECT = 3,
    SMB2_TREE_DISCONNECT = 4,
    SMB2_CREATE = 5,
    SMB2_CLOSE = 6,
    SMB2_FLUSH = 7,
    SMB2_READ = 8,
    SMB2_WRITE = 9,
    SMB2_QUERY_DIRECTORY = 14,
    SMB2_QUERY_INFO = 16
};

#define SMB2_FLAGS_SERVER_TO_REDIR 0x00000001u
#define SMB2_FLAGS_ASYNC           0x00000002u
#define SMB2_FLAGS_SIGNED          0x00000008u
#define SMB2_STATUS_PENDING        0x00000103u

#define SMB2_DIALECT_202 0x0202u
#define SMB2_DIALECT_210 0x0210u
#define SMB2_DIALECT_300 0x0300u
#define SMB2_DIALECT_302 0x0302u
#define SMB2_DIALECT_311 0x0311u
#define SMB2_DIALECT_WILDCARD 0x02FFu

#define SMB2_SIGNING_ENABLED  0x0001u
#define SMB2_SIGNING_REQUIRED 0x0002u

typedef struct {
    uint16_t credit_charge;
    uint32_t status;
    uint16_t command;
    uint16_t credits; /* requested (request) or granted (response) */
    uint32_t flags;
    uint32_t next_command;
    uint64_t message_id;
    uint32_t tree_id;
    uint64_t session_id;
    uint8_t signature[16];
} smb2_hdr;

void smb2_put_header(smb_buf *b, const smb2_hdr *h);
/* Returns 0 or a negative smb_err (bad protocol id, bad structure size, truncated). */
int smb2_get_header(smb_buf *b, smb2_hdr *h);

/* NEGOTIATE request body (after the header). `dialects` is a list of 16-bit
 * dialect codes. */
void smb2_put_negotiate_req(smb_buf *b, const uint16_t *dialects, uint16_t ndialects,
                            uint16_t security_mode, uint32_t capabilities, const uint8_t guid[16]);

typedef struct {
    uint16_t security_mode;
    uint16_t dialect;
    uint8_t server_guid[16];
    uint32_t capabilities;
    uint32_t max_transact;
    uint32_t max_read;
    uint32_t max_write;
    uint64_t system_time;
    const uint8_t *security_blob; /* points into the parsed buffer */
    uint16_t security_blob_len;
} smb2_negotiate_rsp;

/* `msg` is the whole message starting at the header; b is positioned after
 * the header. Validates the security buffer against the message. */
int smb2_get_negotiate_rsp(smb_buf *b, const uint8_t *msg, uint32_t msglen, smb2_negotiate_rsp *out);

#define SMB2_SESSION_FLAG_GUEST 0x0001u
#define SMB2_SESSION_FLAG_NULL  0x0002u

/* SESSION_SETUP request body carrying `blob` (raw NTLMSSP) as the security buffer. */
void smb2_put_session_setup_req(smb_buf *b, uint8_t security_mode, const uint8_t *blob, uint16_t blob_len);

typedef struct {
    uint16_t session_flags;
    const uint8_t *security_blob; /* points into the parsed buffer */
    uint16_t security_blob_len;
} smb2_session_setup_rsp;

int smb2_get_session_setup_rsp(smb_buf *b, const uint8_t *msg, uint32_t msglen, smb2_session_setup_rsp *out);

/* UTF-8 <-> UTF-16LE. smb2_utf16_units validates the UTF-8 and counts 16-bit units
 * (surrogate pairs count 2). smb2_utf16_to_utf8 decodes to a NUL-terminated string
 * and returns its length, or a negative smb_err (odd length, lone surrogate,
 * embedded NUL, or `cap` too small). */
int smb2_utf16_units(const char *s8, uint32_t *units);
void smb2_put_utf16(smb_buf *b, const char *s8);
int smb2_utf16_to_utf8(const uint8_t *src, uint32_t bytes, char *dst, uint32_t cap);

/* TREE_CONNECT request body. `unc` is UTF-8, e.g. "\\host\share" (BMP only).
 * Returns 0 or a negative smb_err. */
int smb2_put_tree_connect_req(smb_buf *b, const char *unc);

enum { SMB2_SHARE_DISK = 1, SMB2_SHARE_PIPE = 2, SMB2_SHARE_PRINT = 3 };

typedef struct {
    uint8_t share_type;
    uint32_t share_flags;
    uint32_t capabilities;
    uint32_t maximal_access;
} smb2_tree_connect_rsp;

int smb2_get_tree_connect_rsp(smb_buf *b, smb2_tree_connect_rsp *out);

/* Signing. The session key is the NTLM session base key. 2.0.2/2.1 sign with
 * HMAC-SHA256; 3.0/3.0.2 derive a key with the SP800-108 KDF and sign with
 * AES-128-CMAC. 3.1.1 is not supported. `msg` is the whole message starting at
 * the header; smb2_sign sets the signed flag and fills the signature. */
int smb2_derive_signing_key(uint16_t dialect, const uint8_t session_key[16], uint8_t out[16]);
int smb2_sign(uint16_t dialect, const uint8_t key[16], uint8_t *msg, uint32_t len);
/* Returns 0, SMB_ERR_PROTO if the message is not marked signed, SMB_ERR_AUTH on mismatch. */
int smb2_verify(uint16_t dialect, const uint8_t key[16], uint8_t *msg, uint32_t len);

/* LOGOFF and TREE_DISCONNECT share a 4 byte body; so do their responses. */
void smb2_put_logoff_req(smb_buf *b);
void smb2_put_tree_disconnect_req(smb_buf *b);
int smb2_get_empty_rsp(smb_buf *b);

/* Returns 1 when `msg` is an interim STATUS_PENDING reply, after which the final
 * reply for the same request is still to come. It is not signed and carries no result. */
int smb2_is_interim(const uint8_t *msg, uint32_t len);

#define SMB2_STATUS_MORE_PROCESSING 0xC0000016u
#define SMB2_STATUS_END_OF_FILE     0xC0000011u
#define SMB2_STATUS_NO_MORE_FILES   0x80000006u

/* Maps an NT status to an smb_err (0 for success). Unlisted failures map to SMB_ERR_IO. */
int smb2_status_to_err(uint32_t status);

#endif
