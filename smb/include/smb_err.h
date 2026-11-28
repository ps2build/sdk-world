#ifndef SMB_ERR_H
#define SMB_ERR_H

enum smb_err {
    SMB_OK = 0,
    SMB_ERR_INVAL = -1,
    SMB_ERR_NOMEM = -2,
    SMB_ERR_TIMEOUT = -3,
    SMB_ERR_IO = -4,      /* transport failure or dropped connection */
    SMB_ERR_PROTO = -5,   /* malformed, truncated or unexpected data */
    SMB_ERR_AUTH = -6,
    SMB_ERR_NOTFOUND = -7,
    SMB_ERR_ACCESS = -8,
    SMB_ERR_UNSUPPORTED = -9,
    SMB_ERR_EXISTS = -10,   /* name already exists */
    SMB_ERR_NOTEMPTY = -11, /* directory not empty */
    SMB_ERR_NOTDIR = -12    /* path is not a directory */
};

const char *smb_err_str(int err);

#endif
