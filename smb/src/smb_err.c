#include "../include/smb_err.h"

const char *smb_err_str(int err)
{
    switch (err) {
        case SMB_OK: return "ok";
        case SMB_ERR_INVAL: return "invalid argument";
        case SMB_ERR_NOMEM: return "out of memory";
        case SMB_ERR_TIMEOUT: return "timeout";
        case SMB_ERR_IO: return "transport error";
        case SMB_ERR_PROTO: return "protocol error";
        case SMB_ERR_AUTH: return "authentication failed";
        case SMB_ERR_NOTFOUND: return "not found";
        case SMB_ERR_ACCESS: return "access denied";
        case SMB_ERR_UNSUPPORTED: return "unsupported";
        case SMB_ERR_EXISTS: return "already exists";
        case SMB_ERR_NOTEMPTY: return "directory not empty";
        case SMB_ERR_NOTDIR: return "not a directory";
        default: return "unknown error";
    }
}
