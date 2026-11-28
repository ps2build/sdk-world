/* Transport interface. Protocol code only talks to the network through this,
 * so it builds on the host and tests can inject faults. */
#ifndef SMB_XPORT_H
#define SMB_XPORT_H

#include <stdint.h>

typedef struct smb_xport {
    /* Return bytes moved (>0), 0 on timeout, or a negative smb_err. */
    int (*send)(void *ctx, const void *buf, uint32_t len, uint32_t timeout_ms);
    int (*recv)(void *ctx, void *buf, uint32_t len, uint32_t timeout_ms);
    uint32_t (*now_ms)(void *ctx);
    /* Fills buf with unpredictable bytes (client challenge, GUID). */
    void (*random)(void *ctx, void *buf, uint32_t len);
} smb_xport;

#endif
