/* SMB2/3 file operation messages (CREATE, CLOSE, READ, WRITE, QUERY_DIRECTORY,
 * QUERY_INFO), implemented from MS-SMB2 and MS-FSCC. Times are FILETIME values. */
#ifndef SMB2_FILE_H
#define SMB2_FILE_H

#include <stdint.h>

#include "smb2.h"

/* desired access */
#define SMB2_ACCESS_READ_DATA     0x00000001u
#define SMB2_ACCESS_WRITE_DATA    0x00000002u
#define SMB2_ACCESS_APPEND_DATA   0x00000004u
#define SMB2_ACCESS_READ_ATTR     0x00000080u
#define SMB2_ACCESS_WRITE_ATTR    0x00000100u
#define SMB2_ACCESS_DELETE        0x00010000u
#define SMB2_ACCESS_SYNCHRONIZE   0x00100000u
#define SMB2_ACCESS_GENERIC_READ  0x80000000u
#define SMB2_ACCESS_GENERIC_WRITE 0x40000000u

/* share access */
#define SMB2_SHARE_READ   0x1u
#define SMB2_SHARE_WRITE  0x2u
#define SMB2_SHARE_DELETE 0x4u

enum {
    SMB2_DISP_SUPERSEDE = 0,
    SMB2_DISP_OPEN = 1,
    SMB2_DISP_CREATE = 2,
    SMB2_DISP_OPEN_IF = 3,
    SMB2_DISP_OVERWRITE = 4,
    SMB2_DISP_OVERWRITE_IF = 5
};

/* create options */
#define SMB2_OPT_DIRECTORY     0x00000001u
#define SMB2_OPT_NON_DIRECTORY 0x00000040u
#define SMB2_OPT_DELETE_ON_CLOSE 0x00001000u

/* file attributes */
#define SMB2_ATTR_READONLY  0x00000001u
#define SMB2_ATTR_HIDDEN    0x00000002u
#define SMB2_ATTR_SYSTEM    0x00000004u
#define SMB2_ATTR_DIRECTORY 0x00000010u
#define SMB2_ATTR_ARCHIVE   0x00000020u
#define SMB2_ATTR_NORMAL    0x00000080u

typedef struct {
    uint32_t desired_access;
    uint32_t file_attributes;
    uint32_t share_access;
    uint32_t create_disposition;
    uint32_t create_options;
} smb2_create_params;

typedef struct {
    uint8_t persistent[8];
    uint8_t volatile_[8];
} smb2_file_id;

typedef struct {
    uint32_t create_action;
    uint64_t creation_time, last_access_time, last_write_time, change_time;
    uint64_t allocation_size, end_of_file;
    uint32_t file_attributes;
    smb2_file_id id;
} smb2_create_rsp;

/* `name` is UTF-8 relative to the share root, backslash separated, no leading
 * separator; "" opens the share root. Returns 0 or a negative smb_err. */
int smb2_put_create_req(smb_buf *b, const char *name, const smb2_create_params *p);
int smb2_get_create_rsp(smb_buf *b, smb2_create_rsp *out);

typedef struct {
    uint64_t creation_time, last_access_time, last_write_time, change_time;
    uint64_t allocation_size, end_of_file;
    uint32_t file_attributes;
} smb2_close_rsp;

void smb2_put_close_req(smb_buf *b, const smb2_file_id *id);
int smb2_get_close_rsp(smb_buf *b, smb2_close_rsp *out);

void smb2_put_flush_req(smb_buf *b, const smb2_file_id *id);
int smb2_get_flush_rsp(smb_buf *b);

void smb2_put_read_req(smb_buf *b, const smb2_file_id *id, uint64_t offset, uint32_t length);
typedef struct {
    const uint8_t *data; /* points into the parsed message */
    uint32_t data_len;
} smb2_read_rsp;
int smb2_get_read_rsp(smb_buf *b, const uint8_t *msg, uint32_t msglen, smb2_read_rsp *out);

void smb2_put_write_req(smb_buf *b, const smb2_file_id *id, uint64_t offset, const void *data, uint32_t len);
int smb2_get_write_rsp(smb_buf *b, uint32_t *count);

enum { SMB2_INFO_CLASS_DIRECTORY = 1 };
#define SMB2_QD_RESTART_SCANS 0x01u
#define SMB2_QD_SINGLE_ENTRY  0x02u

/* `pattern` is a UTF-8 wildcard such as "*". */
int smb2_put_query_directory_req(smb_buf *b, const smb2_file_id *id, uint8_t flags, const char *pattern,
                                 uint32_t out_max);
typedef struct {
    const uint8_t *data; /* FileDirectoryInformation entries, points into the message */
    uint32_t data_len;
} smb2_query_dir_rsp;
int smb2_get_query_directory_rsp(smb_buf *b, const uint8_t *msg, uint32_t msglen, smb2_query_dir_rsp *out);

#define SMB2_NAME_MAX 1024u
typedef struct {
    uint64_t creation_time, last_access_time, last_write_time, change_time;
    uint64_t end_of_file, allocation_size;
    uint32_t file_attributes;
    char name[SMB2_NAME_MAX + 1]; /* UTF-8 */
} smb2_dir_entry;

/* Reads the entry at *pos and advances *pos. Returns 1 for an entry, 0 at the
 * end of the list, or a negative smb_err for a malformed list. */
int smb2_dir_next(const smb2_query_dir_rsp *r, uint32_t *pos, smb2_dir_entry *e);

enum { SMB2_INFO_FILE = 1 };
enum { SMB2_FILE_BASIC_INFO = 4, SMB2_FILE_STANDARD_INFO = 5 };

void smb2_put_query_info_req(smb_buf *b, const smb2_file_id *id, uint8_t info_class, uint32_t out_max);
typedef struct {
    const uint8_t *data;
    uint32_t data_len;
} smb2_query_info_rsp;
int smb2_get_query_info_rsp(smb_buf *b, const uint8_t *msg, uint32_t msglen, smb2_query_info_rsp *out);

typedef struct {
    uint64_t creation_time, last_access_time, last_write_time, change_time;
    uint32_t file_attributes;
} smb2_file_basic;
int smb2_parse_file_basic(const smb2_query_info_rsp *r, smb2_file_basic *out);

typedef struct {
    uint64_t allocation_size, end_of_file;
    uint32_t number_of_links;
    uint8_t delete_pending, directory;
} smb2_file_standard;
int smb2_parse_file_standard(const smb2_query_info_rsp *r, smb2_file_standard *out);

#endif
