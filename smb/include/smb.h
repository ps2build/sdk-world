/* Public backing API for the smb module (PS2-206). No filesystem layer lives
 * here; callers map these onto whatever file interface they need. */
#ifndef SMB_H
#define SMB_H

#include <stdint.h>

#include "smb_err.h"
#include "smb_xport.h"

enum smb_dialect { SMB_DIALECT_AUTO = 0, SMB_DIALECT_1, SMB_DIALECT_2, SMB_DIALECT_3 };

typedef struct smb_conn smb_conn;
typedef struct smb_file smb_file;
typedef struct smb_dir smb_dir;

/* smb_open flags */
#define SMB_OPEN_READ   0 /* existing file, read only */
#define SMB_OPEN_WRITE  1 /* existing file, read and write */
#define SMB_OPEN_CREATE 2 /* create when missing; implies WRITE */
#define SMB_OPEN_TRUNC  4 /* truncate to zero (creating when missing with CREATE); implies WRITE */

/* All functions return 0 or a positive byte count on success, a negative
 * smb_err on failure. Every network wait is bounded by SMB_TIMEOUT_MS. After a
 * timeout, transport failure or protocol violation the connection is dead:
 * further calls return SMB_ERR_IO and the caller should smb_disconnect it. */
#define SMB_TIMEOUT_MS 10000u

/* SMB_DIALECT_AUTO negotiates SMB 2.0.2 to 3.0.2; SMB_DIALECT_1 selects the
 * SMB1 (NT LM 0.12) backend and is never chosen automatically. The
 * transport must provide send, recv, now_ms and random. */
int smb_connect(smb_conn **out, const smb_xport *xport, void *xport_ctx, enum smb_dialect want);
int smb_login(smb_conn *c, const char *user, const char *domain, const char *password);
/* `unc` is the share path, "\\\\server\\share" ('/' is accepted for '\\'). One share per connection. */
int smb_tree_connect(smb_conn *c, const char *unc);
/* Paths are relative to the share root with '/' or '\\' separators. */
int smb_open(smb_conn *c, smb_file **out, const char *path, int flags);
/* May return fewer bytes than asked only at end of file (0 at or past it). */
int smb_read(smb_file *f, uint64_t offset, void *buf, uint32_t len);
/* Writes all `len` bytes or fails. */
int smb_write(smb_file *f, uint64_t offset, const void *buf, uint32_t len);
int smb_flush(smb_file *f);
int smb_size(smb_file *f, uint64_t *size);
/* Frees `f` whatever the outcome. */
int smb_close(smb_file *f);
int smb_unlink(smb_conn *c, const char *path);

/* Fails with SMB_ERR_EXISTS when `path` exists. Missing parents give SMB_ERR_NOTFOUND. */
int smb_mkdir(smb_conn *c, const char *path);
/* Fails with SMB_ERR_NOTEMPTY (or SMB_ERR_ACCESS on servers that report it so) for a non-empty directory. */
int smb_rmdir(smb_conn *c, const char *path);

#define SMB_NAME_MAX 1024u
#define SMB_ATTR_READONLY  0x01u
#define SMB_ATTR_HIDDEN    0x02u
#define SMB_ATTR_SYSTEM    0x04u
#define SMB_ATTR_DIRECTORY 0x10u
#define SMB_ATTR_ARCHIVE   0x20u

typedef struct {
    char name[SMB_NAME_MAX + 1]; /* UTF-8, final path component */
    uint64_t size;
    uint32_t attrs;              /* SMB_ATTR_* */
    uint64_t mtime;              /* last write, Windows FILETIME (100 ns since 1601-01-01 UTC) */
    uint64_t ctime;              /* creation, FILETIME */
} smb_dirent;

/* `path` "" or "/" lists the share root. "." and ".." are never returned. */
int smb_opendir(smb_conn *c, smb_dir **out, const char *path);
/* Returns 1 and fills `e`, 0 at the end of the directory, or a negative smb_err. */
int smb_readdir(smb_dir *d, smb_dirent *e);
/* Frees `d` whatever the outcome. */
int smb_closedir(smb_dir *d);
/* Closes files first; any smb_file still open is invalid afterwards. */
void smb_disconnect(smb_conn *c);
/* Negotiated dialect code, e.g. 0x0210 for SMB 2.1 or 0x0302 for SMB 3.0.2. */
uint16_t smb_dialect_code(const smb_conn *c);

#endif
