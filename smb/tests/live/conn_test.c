/* Live test of the smb_conn API against a real server, with fault injection in
 * the transport.
 * usage: conn_test <host> <share> @credsfile [port]
 * A credsfile has "user=" and "password=" lines; nothing from it is printed. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define CLOSESOCK closesocket
#else
#include <netdb.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
typedef int sock_t;
#define CLOSESOCK close
#define INVALID_SOCKET (-1)
#endif

#include "../../include/smb.h"

enum { F_NONE, F_DROP, F_TRUNC, F_FLIP, F_RESET, F_DELAY, F_SLOW_RECV, F_SHORT_SEND };

typedef struct {
    sock_t s;
    uint32_t skew;   /* virtual time added to the real clock */
    int mode;
    uint32_t arg;
    uint32_t seen;   /* reply bytes seen since arming */
    int armed, delayed;
} xp;

static uint32_t real_ms(void)
{
#ifdef _WIN32
    return (uint32_t)GetTickCount64();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000u + t.tv_nsec / 1000000u);
#endif
}

static uint32_t x_now(void *ctx)
{
    return real_ms() + ((xp *)ctx)->skew;
}

static void x_random(void *ctx, void *buf, uint32_t n)
{
    uint8_t *p = buf;
    (void)ctx;
    while (n--)
        *p++ = (uint8_t)(rand() >> 4);
}

static int x_send(void *ctx, const void *buf, uint32_t len, uint32_t timeout_ms)
{
    xp *x = ctx;
    int k;
    (void)timeout_ms;
    if (x->armed && x->mode == F_SHORT_SEND && len > 7)
        len = 7;
    k = send(x->s, (const char *)buf, (int)len, 0);
    return k > 0 ? k : SMB_ERR_IO;
}

static int x_recv(void *ctx, void *buf, uint32_t len, uint32_t timeout_ms)
{
    xp *x = ctx;
    fd_set fds;
    struct timeval tv;
    int k;

    if (x->armed) {
        switch (x->mode) {
            case F_DROP:
                x->skew += timeout_ms;
                return 0;
            case F_TRUNC:
                if (x->seen >= x->arg) {
                    x->skew += timeout_ms;
                    return 0;
                }
                if (len > x->arg - x->seen)
                    len = x->arg - x->seen;
                break;
            case F_RESET:
                return SMB_ERR_IO;
            case F_DELAY:
                if (!x->delayed) {
                    x->delayed = 1;
                    x->skew += x->arg;
                }
                break;
            case F_SLOW_RECV:
                len = 1;
                break;
            default: break;
        }
    }
    FD_ZERO(&fds);
    FD_SET(x->s, &fds);
    tv.tv_sec = (long)(timeout_ms / 1000u);
    tv.tv_usec = (long)((timeout_ms % 1000u) * 1000u);
    if (select((int)x->s + 1, &fds, NULL, NULL, &tv) <= 0)
        return 0;
    k = recv(x->s, (char *)buf, (int)len, 0);
    if (k <= 0)
        return SMB_ERR_IO;
    if (x->armed && x->mode == F_FLIP && x->seen <= x->arg && x->arg < x->seen + (uint32_t)k)
        ((uint8_t *)buf)[x->arg - x->seen] ^= 0x01;
    x->seen += (uint32_t)k;
    return k;
}

static int dial(xp *x, const char *host, const char *port)
{
    struct addrinfo hints, *ai;
    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &ai))
        return -1;
    memset(x, 0, sizeof *x);
    x->s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (x->s == INVALID_SOCKET || connect(x->s, ai->ai_addr, (int)ai->ai_addrlen)) {
        freeaddrinfo(ai);
        return -1;
    }
    freeaddrinfo(ai);
    return 0;
}

static const smb_xport XPORT = {x_send, x_recv, x_now, x_random};
static char g_user[256], g_pass[256], g_host[256], g_unc[512];
static const char *g_port = "445";
static enum smb_dialect g_want = SMB_DIALECT_AUTO;
static int fails;

#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            printf("  FAIL line %d: %s\n", __LINE__, #c);                \
            fails++;                                                     \
        }                                                                \
    } while (0)

static int session(xp *x, smb_conn **c)
{
    int rc;
    if (dial(x, g_host, g_port))
        return -100;
    if ((rc = smb_connect(c, &XPORT, x, g_want)))
        return rc;
    if ((rc = smb_login(*c, g_user, "", g_pass)))
        return rc;
    return smb_tree_connect(*c, g_unc);
}

#define FILE_LEN 150000u
static uint8_t pat[FILE_LEN], back[FILE_LEN];

static void test_roundtrip(void)
{
    xp x;
    smb_conn *c;
    smb_file *f;
    uint64_t sz = 0;
    int rc;

    printf("roundtrip\n");
    CHECK((rc = session(&x, &c)) == 0);
    if (rc)
        return;
    printf("  dialect 0x%04x\n", smb_dialect_code(c));
    CHECK(smb_open(c, &f, "conn_test.bin", SMB_OPEN_CREATE | SMB_OPEN_TRUNC) == 0);
    CHECK(smb_write(f, 0, pat, FILE_LEN) == (int)FILE_LEN);
    CHECK(smb_flush(f) == 0);
    CHECK(smb_size(f, &sz) == 0 && sz == FILE_LEN);
    CHECK(smb_close(f) == 0);
    CHECK(smb_open(c, &f, "/conn_test.bin", SMB_OPEN_READ) == 0);
    CHECK(smb_read(f, 0, back, FILE_LEN) == (int)FILE_LEN && !memcmp(back, pat, FILE_LEN));
    CHECK(smb_read(f, FILE_LEN - 10, back, 100) == 10 && !memcmp(back, pat + FILE_LEN - 10, 10));
    CHECK(smb_read(f, FILE_LEN, back, 100) == 0);
    CHECK(smb_close(f) == 0);
    CHECK(smb_unlink(c, "conn_test.bin") == 0);
    CHECK(smb_open(c, &f, "conn_test.bin", SMB_OPEN_READ) == SMB_ERR_NOTFOUND);
    CHECK(smb_unlink(c, "conn_test.bin") == SMB_ERR_NOTFOUND);
    smb_disconnect(c);
    CLOSESOCK(x.s);
}

static int list_has(smb_conn *c, const char *dir, const char *want, int *count)
{
    smb_dir *d;
    smb_dirent e;
    int rc, found = 0, n = 0;

    if ((rc = smb_opendir(c, &d, dir)))
        return rc;
    while ((rc = smb_readdir(d, &e)) == 1) {
        n++;
        if (!strcmp(e.name, ".") || !strcmp(e.name, ".."))
            found = -1000;
        if (want && !strcmp(e.name, want))
            found++;
    }
    if (count)
        *count = n;
    smb_closedir(d);
    return rc < 0 ? rc : found;
}

static void test_dirs(void)
{
    xp x;
    smb_conn *c;
    smb_file *f;
    smb_dir *d;
    smb_dirent e;
    char nm[64];
    int rc, n, i, k;

    printf("dirs\n");
    CHECK((rc = session(&x, &c)) == 0);
    if (rc)
        return;
    smb_unlink(c, "ct_dir/a.txt");
    smb_rmdir(c, "ct_dir/sub");
    smb_rmdir(c, "ct_dir");
    rc = smb_mkdir(c, "ct_dir");
    if (rc)
        printf("  mkdir rc=%d (%s)\n", rc, smb_err_str(rc));
    CHECK(rc == 0);
    CHECK(smb_mkdir(c, "ct_dir") == SMB_ERR_EXISTS);
    CHECK(smb_mkdir(c, "ct_nope/child") == SMB_ERR_NOTFOUND);
    CHECK(smb_mkdir(c, "ct_dir/sub") == 0);
    CHECK(smb_open(c, &f, "ct_dir/a.txt", SMB_OPEN_CREATE | SMB_OPEN_TRUNC) == 0);
    CHECK(smb_write(f, 0, "hello", 5) == 5);
    CHECK(smb_close(f) == 0);

    CHECK(list_has(c, "", "ct_dir", &n) == 1 && n >= 1);
    CHECK(list_has(c, "/", "ct_dir", NULL) == 1);
    CHECK(list_has(c, "ct_dir", "a.txt", &n) == 1 && n == 2);
    CHECK(list_has(c, "ct_dir/sub", NULL, &n) == 0 && n == 0);
    CHECK(smb_opendir(c, &d, "ct_missing") == SMB_ERR_NOTFOUND);

    CHECK(smb_opendir(c, &d, "ct_dir") == 0);
    k = 0;
    while ((rc = smb_readdir(d, &e)) == 1) {
        if (!strcmp(e.name, "a.txt"))
            CHECK(e.size == 5 && !(e.attrs & SMB_ATTR_DIRECTORY) && e.mtime != 0);
        if (!strcmp(e.name, "sub"))
            CHECK((e.attrs & SMB_ATTR_DIRECTORY) != 0);
        k++;
    }
    CHECK(rc == 0 && k == 2);
    CHECK(smb_readdir(d, &e) == 0);
    CHECK(smb_closedir(d) == 0);

    rc = smb_rmdir(c, "ct_dir");
    printf("  rmdir non-empty rc=%d (%s)\n", rc, smb_err_str(rc));
    CHECK(rc == SMB_ERR_NOTEMPTY || rc == SMB_ERR_ACCESS);
    CHECK(smb_unlink(c, "ct_dir/a.txt") == 0);
    CHECK(smb_rmdir(c, "ct_dir/sub") == 0);

    for (i = 0; i < 300; i++) {
        snprintf(nm, sizeof nm, "ct_dir/file_with_a_long_name_%04d.dat", i);
        if (smb_open(c, &f, nm, SMB_OPEN_CREATE) || smb_close(f)) {
            CHECK(0);
            break;
        }
    }
    CHECK(list_has(c, "ct_dir", "file_with_a_long_name_0299.dat", &n) == 1 && n == 300);
    for (i = 0; i < 300; i++) {
        snprintf(nm, sizeof nm, "ct_dir/file_with_a_long_name_%04d.dat", i);
        if (smb_unlink(c, nm)) {
            CHECK(0);
            break;
        }
    }
    CHECK(list_has(c, "ct_dir", NULL, &n) == 0 && n == 0);
    CHECK(smb_rmdir(c, "ct_dir") == 0);
    CHECK(smb_rmdir(c, "ct_dir") == SMB_ERR_NOTFOUND);
    CHECK(list_has(c, "", "ct_dir", NULL) == 0);
    smb_disconnect(c);
    CLOSESOCK(x.s);
}

static void test_auth(void)
{
    xp x;
    smb_conn *c;
    int rc;

    printf("bad password\n");
    if (dial(&x, g_host, g_port)) {
        CHECK(0);
        return;
    }
    CHECK(smb_connect(&c, &XPORT, &x, g_want) == 0);
    rc = smb_login(c, g_user, "", "definitely-not-the-password");
    CHECK(rc == SMB_ERR_AUTH);
    CHECK(smb_tree_connect(c, g_unc) == SMB_ERR_INVAL);
    smb_disconnect(c);
    CLOSESOCK(x.s);

    printf("bad share\n");
    CHECK(session(&x, &c) == 0);
    smb_disconnect(c);
    CLOSESOCK(x.s);
    CHECK(dial(&x, g_host, g_port) == 0);
    CHECK(smb_connect(&c, &XPORT, &x, g_want) == 0);
    CHECK(smb_login(c, g_user, "", g_pass) == 0);
    {
        char bad[600];
        snprintf(bad, sizeof bad, "\\\\%s\\NoSuchShare", g_host);
        CHECK(smb_tree_connect(c, bad) == SMB_ERR_NOTFOUND);
        CHECK(smb_tree_connect(c, g_unc) == 0);
    }
    smb_disconnect(c);
    CLOSESOCK(x.s);
}

/* Prepares a file, arms `mode` and runs one read of 70000 bytes. */
static int fault_read(int mode, uint32_t arg, int *dead_after, int expect_ok_data)
{
    xp x;
    smb_conn *c;
    smb_file *f;
    int rc, rc2;
    static uint8_t buf[70000];

    if ((rc = session(&x, &c)))
        return rc;
    if ((rc = smb_open(c, &f, "conn_test_fault.bin", SMB_OPEN_CREATE | SMB_OPEN_TRUNC)) ||
        (rc = smb_write(f, 0, pat, 70000)) < 0)
        return rc;
    x.mode = mode;
    x.arg = arg;
    x.seen = 0;
    x.armed = 1;
    rc = smb_read(f, 0, buf, sizeof buf);
    if (expect_ok_data && rc == 70000 && memcmp(buf, pat, 70000))
        rc = -99;
    x.armed = 0;
    rc2 = smb_flush(f);
    *dead_after = rc2 == SMB_ERR_IO;
    if (!*dead_after) {
        smb_close(f);
        smb_unlink(c, "conn_test_fault.bin");
    }
    smb_disconnect(c);
    CLOSESOCK(x.s);
    if (*dead_after) {
        /* clean up the leftover file on a fresh connection */
        if (!session(&x, &c)) {
            smb_unlink(c, "conn_test_fault.bin");
            smb_disconnect(c);
            CLOSESOCK(x.s);
        }
    }
    return rc;
}

static void test_faults(void)
{
    int dead, rc;

    printf("fault: reply dropped\n");
    rc = fault_read(F_DROP, 0, &dead, 0);
    printf("  -> %s\n", smb_err_str(rc));
    CHECK(rc == SMB_ERR_TIMEOUT && dead);

    printf("fault: reply truncated mid-header\n");
    rc = fault_read(F_TRUNC, 30, &dead, 0);
    printf("  -> %s\n", smb_err_str(rc));
    CHECK(rc == SMB_ERR_TIMEOUT && dead);

    printf("fault: reply truncated mid-body\n");
    rc = fault_read(F_TRUNC, 40000, &dead, 0);
    printf("  -> %s\n", smb_err_str(rc));
    CHECK(rc == SMB_ERR_TIMEOUT && dead);

    printf("fault: connection reset\n");
    rc = fault_read(F_RESET, 0, &dead, 0);
    printf("  -> %s\n", smb_err_str(rc));
    CHECK(rc == SMB_ERR_IO && dead);

    printf("fault: signature bit flipped\n");
    rc = fault_read(F_FLIP, 52, &dead, 0);
    printf("  -> %s\n", smb_err_str(rc));
    CHECK(rc == SMB_ERR_AUTH && dead);

    printf("fault: body bit flipped\n");
    rc = fault_read(F_FLIP, 70, &dead, 0);
    printf("  rc=%d\n", rc);
    printf("  -> %s\n", smb_err_str(rc));
    CHECK(rc == SMB_ERR_AUTH && dead);

    printf("fault: message id flipped\n");
    rc = fault_read(F_FLIP, 28, &dead, 0);
    printf("  -> %s\n", smb_err_str(rc));
    CHECK((rc == SMB_ERR_PROTO || (g_want == SMB_DIALECT_1 && rc == SMB_ERR_AUTH)) && dead);

    printf("fault: frame type byte flipped\n");
    rc = fault_read(F_FLIP, 0, &dead, 0);
    printf("  -> %s\n", smb_err_str(rc));
    CHECK(rc == SMB_ERR_PROTO && dead);

    printf("fault: reply delayed by 5 s (inside the timeout)\n");
    rc = fault_read(F_DELAY, 5000, &dead, 1);
    printf("  -> %d\n", rc);
    CHECK(rc == 70000 && !dead);

    printf("fault: reply delivered one byte per recv\n");
    rc = fault_read(F_SLOW_RECV, 0, &dead, 1);
    printf("  -> %d\n", rc);
    CHECK(rc == 70000 && !dead);

    printf("fault: requests sent seven bytes per send\n");
    rc = fault_read(F_SHORT_SEND, 0, &dead, 1);
    printf("  -> %d\n", rc);
    CHECK(rc == 70000 && !dead);
}

int main(int argc, char **argv)
{
    uint32_t i;
    char line[512];
    FILE *f;

    if (argc < 4 || argv[3][0] != '@') {
        printf("usage: conn_test <host> <share> @credsfile [port]\n");
        return 2;
    }
    if (argc > 4)
        g_port = argv[4];
    if (argc > 5)
        g_want = (enum smb_dialect)(argv[5][0] - '0');
#ifdef _WIN32
    {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
    }
#endif
    snprintf(g_host, sizeof g_host, "%s", argv[1]);
    snprintf(g_unc, sizeof g_unc, "\\\\%s\\%s", argv[1], argv[2]);
    f = fopen(argv[3] + 1, "r");
    if (!f) {
        printf("cannot open credentials file\n");
        return 2;
    }
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "user=", 5))
            snprintf(g_user, sizeof g_user, "%s", line + 5);
        else if (!strncmp(line, "password=", 9))
            snprintf(g_pass, sizeof g_pass, "%s", line + 9);
    }
    fclose(f);
    memset(line, 0, sizeof line);
    for (i = 0; i < FILE_LEN; i++)
        pat[i] = (uint8_t)(i * 31u + (i >> 8));

    test_roundtrip();
    test_dirs();
    test_auth();
    test_faults();
    printf(fails ? "%d FAILED\n" : "conn_test: all passed\n", fails);
    return fails != 0;
}
