/* Bounds-checked little-endian reader/writer. Any overrun latches an error,
 * so malformed or truncated input can never read or write out of range. */
#ifndef SMB_WIRE_H
#define SMB_WIRE_H

#include <stdint.h>

typedef struct smb_buf {
    uint8_t *p;
    uint32_t cap;
    uint32_t pos;
    int err; /* 0 or a negative smb_err once any access failed */
} smb_buf;

void smb_buf_init(smb_buf *b, void *mem, uint32_t cap);

void smb_put8(smb_buf *b, uint8_t v);
void smb_put16(smb_buf *b, uint16_t v);
void smb_put32(smb_buf *b, uint32_t v);
void smb_put64(smb_buf *b, uint64_t v);
void smb_put_bytes(smb_buf *b, const void *src, uint32_t n);
void smb_put_zero(smb_buf *b, uint32_t n);

uint8_t smb_get8(smb_buf *b);
uint16_t smb_get16(smb_buf *b);
uint32_t smb_get32(smb_buf *b);
uint64_t smb_get64(smb_buf *b);
void smb_get_bytes(smb_buf *b, void *dst, uint32_t n);
void smb_skip(smb_buf *b, uint32_t n);

/* For reading: bytes remaining before cap. */
uint32_t smb_remaining(const smb_buf *b);

#endif
