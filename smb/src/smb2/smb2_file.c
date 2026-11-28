#include <string.h>

#include "../../include/smb_err.h"
#include "smb2_file.h"

static int region(const uint8_t *msg, uint32_t msglen, uint32_t off, uint32_t len, uint32_t min_off,
                  const uint8_t **out)
{
    if (len == 0) {
        *out = NULL;
        return 0;
    }
    if (off < min_off || off > msglen || len > msglen - off)
        return SMB_ERR_PROTO;
    *out = msg + off;
    return 0;
}

static void put_id(smb_buf *b, const smb2_file_id *id)
{
    smb_put_bytes(b, id->persistent, 8);
    smb_put_bytes(b, id->volatile_, 8);
}

static uint64_t rd64(const uint8_t *p)
{
    uint64_t v = 0;
    int i;
    for (i = 7; i >= 0; i--)
        v = (v << 8) | p[i];
    return v;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int smb2_put_create_req(smb_buf *b, const char *name, const smb2_create_params *p)
{
    uint32_t units;
    int rc = smb2_utf16_units(name, &units);
    if (rc)
        return rc;
    if (units > SMB2_NAME_MAX)
        return SMB_ERR_INVAL;
    smb_put16(b, 57);
    smb_put8(b, 0);          /* security flags */
    smb_put8(b, 0);          /* no oplock */
    smb_put32(b, 2);         /* impersonation */
    smb_put64(b, 0);         /* create flags */
    smb_put64(b, 0);         /* reserved */
    smb_put32(b, p->desired_access);
    smb_put32(b, p->file_attributes);
    smb_put32(b, p->share_access);
    smb_put32(b, p->create_disposition);
    smb_put32(b, p->create_options);
    smb_put16(b, SMB2_HDR_SIZE + 56);
    smb_put16(b, (uint16_t)(units * 2));
    smb_put32(b, 0);         /* create contexts */
    smb_put32(b, 0);
    if (units)
        smb2_put_utf16(b, name);
    else
        smb_put8(b, 0);
    return b->err;
}

int smb2_get_create_rsp(smb_buf *b, smb2_create_rsp *out)
{
    memset(out, 0, sizeof *out);
    if (smb_get16(b) != 89)
        return b->err ? b->err : SMB_ERR_PROTO;
    smb_skip(b, 2); /* oplock, flags */
    out->create_action = smb_get32(b);
    out->creation_time = smb_get64(b);
    out->last_access_time = smb_get64(b);
    out->last_write_time = smb_get64(b);
    out->change_time = smb_get64(b);
    out->allocation_size = smb_get64(b);
    out->end_of_file = smb_get64(b);
    out->file_attributes = smb_get32(b);
    smb_skip(b, 4);
    smb_get_bytes(b, out->id.persistent, 8);
    smb_get_bytes(b, out->id.volatile_, 8);
    return b->err;
}

void smb2_put_close_req(smb_buf *b, const smb2_file_id *id)
{
    smb_put16(b, 24);
    smb_put16(b, 1); /* return post-close attributes */
    smb_put32(b, 0);
    put_id(b, id);
}

void smb2_put_flush_req(smb_buf *b, const smb2_file_id *id)
{
    smb_put16(b, 24);
    smb_put16(b, 0);
    smb_put32(b, 0);
    put_id(b, id);
}

int smb2_get_flush_rsp(smb_buf *b)
{
    if (smb_get16(b) != 4)
        return b->err ? b->err : SMB_ERR_PROTO;
    smb_skip(b, 2);
    return b->err;
}

int smb2_get_close_rsp(smb_buf *b, smb2_close_rsp *out)
{
    uint16_t flags;
    memset(out, 0, sizeof *out);
    if (smb_get16(b) != 60)
        return b->err ? b->err : SMB_ERR_PROTO;
    flags = smb_get16(b);
    smb_skip(b, 4);
    out->creation_time = smb_get64(b);
    out->last_access_time = smb_get64(b);
    out->last_write_time = smb_get64(b);
    out->change_time = smb_get64(b);
    out->allocation_size = smb_get64(b);
    out->end_of_file = smb_get64(b);
    out->file_attributes = smb_get32(b);
    if (!(flags & 1))
        memset(out, 0, sizeof *out);
    return b->err;
}

void smb2_put_read_req(smb_buf *b, const smb2_file_id *id, uint64_t offset, uint32_t length)
{
    smb_put16(b, 49);
    smb_put8(b, SMB2_HDR_SIZE + 16); /* padding: requested data offset */
    smb_put8(b, 0);
    smb_put32(b, length);
    smb_put64(b, offset);
    put_id(b, id);
    smb_put32(b, 0); /* minimum count */
    smb_put32(b, 0); /* channel */
    smb_put32(b, 0); /* remaining bytes */
    smb_put16(b, 0);
    smb_put16(b, 0);
    smb_put8(b, 0);
}

int smb2_get_read_rsp(smb_buf *b, const uint8_t *msg, uint32_t msglen, smb2_read_rsp *out)
{
    uint8_t off;
    uint32_t len;
    memset(out, 0, sizeof *out);
    if (smb_get16(b) != 17)
        return b->err ? b->err : SMB_ERR_PROTO;
    off = smb_get8(b);
    smb_skip(b, 1);
    len = smb_get32(b);
    smb_skip(b, 8);
    if (b->err)
        return b->err;
    if (region(msg, msglen, off, len, SMB2_HDR_SIZE + 16, &out->data))
        return SMB_ERR_PROTO;
    out->data_len = len;
    return 0;
}

void smb2_put_write_req(smb_buf *b, const smb2_file_id *id, uint64_t offset, const void *data, uint32_t len)
{
    smb_put16(b, 49);
    smb_put16(b, SMB2_HDR_SIZE + 48);
    smb_put32(b, len);
    smb_put64(b, offset);
    put_id(b, id);
    smb_put32(b, 0); /* channel */
    smb_put32(b, 0); /* remaining bytes */
    smb_put16(b, 0);
    smb_put16(b, 0);
    smb_put32(b, 0); /* flags */
    smb_put_bytes(b, data, len);
}

int smb2_get_write_rsp(smb_buf *b, uint32_t *count)
{
    if (smb_get16(b) != 17)
        return b->err ? b->err : SMB_ERR_PROTO;
    smb_skip(b, 2);
    *count = smb_get32(b);
    smb_skip(b, 8);
    return b->err;
}

int smb2_put_query_directory_req(smb_buf *b, const smb2_file_id *id, uint8_t flags, const char *pattern,
                                 uint32_t out_max)
{
    uint32_t units;
    int rc = smb2_utf16_units(pattern, &units);
    if (rc)
        return rc;
    if (units == 0 || units > SMB2_NAME_MAX)
        return SMB_ERR_INVAL;
    smb_put16(b, 33);
    smb_put8(b, SMB2_INFO_CLASS_DIRECTORY);
    smb_put8(b, flags);
    smb_put32(b, 0); /* file index */
    put_id(b, id);
    smb_put16(b, SMB2_HDR_SIZE + 32);
    smb_put16(b, (uint16_t)(units * 2));
    smb_put32(b, out_max);
    smb2_put_utf16(b, pattern);
    return b->err;
}

int smb2_get_query_directory_rsp(smb_buf *b, const uint8_t *msg, uint32_t msglen, smb2_query_dir_rsp *out)
{
    uint16_t off;
    uint32_t len;
    memset(out, 0, sizeof *out);
    if (smb_get16(b) != 9)
        return b->err ? b->err : SMB_ERR_PROTO;
    off = smb_get16(b);
    len = smb_get32(b);
    if (b->err)
        return b->err;
    if (region(msg, msglen, off, len, SMB2_HDR_SIZE + 8, &out->data))
        return SMB_ERR_PROTO;
    out->data_len = len;
    return 0;
}

#define DIR_FIXED 64u

int smb2_dir_next(const smb2_query_dir_rsp *r, uint32_t *pos, smb2_dir_entry *e)
{
    const uint8_t *p;
    uint32_t avail, next, namelen;
    int rc;
    if (*pos == r->data_len)
        return 0;
    if (*pos > r->data_len || r->data_len - *pos < DIR_FIXED)
        return SMB_ERR_PROTO;
    p = r->data + *pos;
    avail = r->data_len - *pos;
    next = rd32(p);
    namelen = rd32(p + 60);
    if (namelen > avail - DIR_FIXED || (next && (next < DIR_FIXED + namelen || next > avail)))
        return SMB_ERR_PROTO;
    e->creation_time = rd64(p + 8);
    e->last_access_time = rd64(p + 16);
    e->last_write_time = rd64(p + 24);
    e->change_time = rd64(p + 32);
    e->end_of_file = rd64(p + 40);
    e->allocation_size = rd64(p + 48);
    e->file_attributes = rd32(p + 56);
    rc = smb2_utf16_to_utf8(p + DIR_FIXED, namelen, e->name, sizeof e->name);
    if (rc < 0)
        return rc == SMB_ERR_INVAL ? SMB_ERR_PROTO : rc;
    *pos = next ? *pos + next : r->data_len;
    return 1;
}

void smb2_put_query_info_req(smb_buf *b, const smb2_file_id *id, uint8_t info_class, uint32_t out_max)
{
    smb_put16(b, 41);
    smb_put8(b, SMB2_INFO_FILE);
    smb_put8(b, info_class);
    smb_put32(b, out_max);
    smb_put16(b, 0); /* input buffer offset */
    smb_put16(b, 0);
    smb_put32(b, 0); /* input buffer length */
    smb_put32(b, 0); /* additional information */
    smb_put32(b, 0); /* flags */
    put_id(b, id);
    smb_put8(b, 0);
}

int smb2_get_query_info_rsp(smb_buf *b, const uint8_t *msg, uint32_t msglen, smb2_query_info_rsp *out)
{
    uint16_t off;
    uint32_t len;
    memset(out, 0, sizeof *out);
    if (smb_get16(b) != 9)
        return b->err ? b->err : SMB_ERR_PROTO;
    off = smb_get16(b);
    len = smb_get32(b);
    if (b->err)
        return b->err;
    if (region(msg, msglen, off, len, SMB2_HDR_SIZE + 8, &out->data))
        return SMB_ERR_PROTO;
    out->data_len = len;
    return 0;
}

int smb2_parse_file_basic(const smb2_query_info_rsp *r, smb2_file_basic *out)
{
    if (r->data_len < 40)
        return SMB_ERR_PROTO;
    out->creation_time = rd64(r->data);
    out->last_access_time = rd64(r->data + 8);
    out->last_write_time = rd64(r->data + 16);
    out->change_time = rd64(r->data + 24);
    out->file_attributes = rd32(r->data + 32);
    return 0;
}

int smb2_parse_file_standard(const smb2_query_info_rsp *r, smb2_file_standard *out)
{
    if (r->data_len < 24)
        return SMB_ERR_PROTO;
    out->allocation_size = rd64(r->data);
    out->end_of_file = rd64(r->data + 8);
    out->number_of_links = rd32(r->data + 16);
    out->delete_pending = r->data[20];
    out->directory = r->data[21];
    return 0;
}
