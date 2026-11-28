#include "smb_wire.h"

#include <string.h>

#include "../include/smb_err.h"

void smb_buf_init(smb_buf *b, void *mem, uint32_t cap)
{
    b->p = (uint8_t *)mem;
    b->cap = cap;
    b->pos = 0;
    b->err = 0;
}

static int room(smb_buf *b, uint32_t n)
{
    if (b->err)
        return 0;
    if (n > b->cap - b->pos) {
        b->err = SMB_ERR_PROTO;
        return 0;
    }
    return 1;
}

uint32_t smb_remaining(const smb_buf *b) { return b->cap - b->pos; }

void smb_put8(smb_buf *b, uint8_t v)
{
    if (room(b, 1))
        b->p[b->pos++] = v;
}

void smb_put16(smb_buf *b, uint16_t v)
{
    if (room(b, 2)) {
        b->p[b->pos++] = (uint8_t)v;
        b->p[b->pos++] = (uint8_t)(v >> 8);
    }
}

void smb_put32(smb_buf *b, uint32_t v)
{
    smb_put16(b, (uint16_t)v);
    smb_put16(b, (uint16_t)(v >> 16));
}

void smb_put64(smb_buf *b, uint64_t v)
{
    smb_put32(b, (uint32_t)v);
    smb_put32(b, (uint32_t)(v >> 32));
}

void smb_put_bytes(smb_buf *b, const void *src, uint32_t n)
{
    if (n == 0)
        return;
    if (room(b, n)) {
        memcpy(b->p + b->pos, src, n);
        b->pos += n;
    }
}

void smb_put_zero(smb_buf *b, uint32_t n)
{
    if (room(b, n)) {
        memset(b->p + b->pos, 0, n);
        b->pos += n;
    }
}

uint8_t smb_get8(smb_buf *b)
{
    return room(b, 1) ? b->p[b->pos++] : 0;
}

uint16_t smb_get16(smb_buf *b)
{
    uint16_t lo = smb_get8(b);
    uint16_t hi = smb_get8(b);
    return (uint16_t)(lo | (hi << 8));
}

uint32_t smb_get32(smb_buf *b)
{
    uint32_t lo = smb_get16(b);
    uint32_t hi = smb_get16(b);
    return lo | (hi << 16);
}

uint64_t smb_get64(smb_buf *b)
{
    uint64_t lo = smb_get32(b);
    uint64_t hi = smb_get32(b);
    return lo | (hi << 32);
}

void smb_get_bytes(smb_buf *b, void *dst, uint32_t n)
{
    if (room(b, n)) {
        memcpy(dst, b->p + b->pos, n);
        b->pos += n;
    } else {
        memset(dst, 0, n);
    }
}

void smb_skip(smb_buf *b, uint32_t n)
{
    if (room(b, n))
        b->pos += n;
}
