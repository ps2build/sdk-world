/* Shared internals of the SMB2/3 and SMB1 backends. */
#ifndef SMB_PRIV_H
#define SMB_PRIV_H

#include "../include/smb.h"
#include "smb2/smb2.h"
#include "smb2/smb2_file.h"

#define SMB_IO_MAX 65536u
#define SMB_BUF_MIN 8192u
#define SMB_DIALECT_CODE_NT1 0x0001u

struct smb_conn {
    smb_xport x;
    void *ctx;
    uint16_t dialect;
    uint64_t mid, session_id, server_time;
    uint32_t tree_id, rd_max, wr_max, bufcap;
    uint8_t key[16];
    int signing, verify_final, dead, have_session, have_tree;
    uint8_t *tx, *rx;
    uint32_t open_files;
    int v1;
    uint16_t uid, tid1, mid1;
    uint32_t seq1, caps1;
    uint32_t max_buf1;
    int sign_offered1;
    uint32_t skey1;
};

struct smb_file {
    smb_conn *c;
    smb2_file_id id;
    uint16_t fid1;
};

#define SMB_DIR_BUF 4096u

struct smb_dir {
    smb_conn *c;
    smb2_file_id id;
    uint16_t sid1;
    uint8_t *buf;
    uint32_t len, pos;
    int started, done, search_open;
    char last[SMB2_NAME_MAX + 1];
};

int smb_alloc_bufs(smb_conn *c, uint32_t cap);
int smb_left_ms(smb_conn *c, uint32_t start, uint32_t *left);
int smb_send_all(smb_conn *c, const uint8_t *p, uint32_t n, uint32_t start);
int smb_recv_msg(smb_conn *c, uint32_t start, uint32_t *len);
int smb_is_root(const char *path);
int smb_make_name(const char *path, char *out, size_t cap);

int smb1_connect(smb_conn *c);
int smb1_login(smb_conn *c, const char *user, const char *domain, const char *password);
int smb1_tree_connect(smb_conn *c, const char *unc);
int smb1_open(smb_conn *c, smb_file *f, const char *path, int flags);
int smb1_read(smb_file *f, uint64_t offset, void *buf, uint32_t len);
int smb1_write(smb_file *f, uint64_t offset, const void *buf, uint32_t len);
int smb1_flush(smb_file *f);
int smb1_size(smb_file *f, uint64_t *size);
int smb1_close(smb_file *f);
int smb1_unlink(smb_conn *c, const char *path);
int smb1_mkdir(smb_conn *c, const char *path);
int smb1_rmdir(smb_conn *c, const char *path);
int smb1_dir_open(smb_conn *c, smb_dir *d, const char *path);
int smb1_dir_more(smb_dir *d);
int smb1_dir_close(smb_dir *d);
void smb1_disconnect(smb_conn *c);

#endif
