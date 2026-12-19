//--------------------------------------------------------------
// Native HTTPS transport for the Launchstation updater.
// Original implementation against public HTTPS/TLS interfaces.
//--------------------------------------------------------------
#include "launchelf.h"
#include "https_client.h"
#include <stdarg.h>

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/random.h>
#include <ps2ips.h>
#include <timer.h>
#include <unistd.h>
#include <time.h>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/platform_time.h>
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#define HTTPS_HEADER_MAX 12288
#define HTTPS_IO 16384
#define HTTPS_IO_TIMEOUT_MS 15000
#define HTTPS_IPPROTO_TCP 6
#define HTTPS_IOCPARM_MASK 0x7fU
#define HTTPS_IOC_IN 0x80000000UL
#define HTTPS_FIONBIO (HTTPS_IOC_IN | ((((long)sizeof(unsigned long)) & HTTPS_IOCPARM_MASK) << 16) | ('f' << 8) | 126)

/* Use libps2ips' RPC entry points directly. ps2build does not install the
 * internal ps2ipc.h header, so keep the small public ABI surface declared here.
 * The IPv4 sockaddr and hostent views match the PS2IP RPC wire layout. */
struct hostent;
extern int ps2ipc_disconnect(int s);
extern int ps2ipc_connect(int s, const struct sockaddr *name, int namelen);
extern int ps2ipc_recv(int s, void *mem, int len, unsigned int flags);
extern int ps2ipc_send(int s, const void *dataptr, int size, unsigned int flags);
extern int ps2ipc_socket(int domain, int type, int protocol);
extern int ps2ipc_select(int maxfdp1, fd_set *readset, fd_set *writeset,
                         fd_set *exceptset, struct timeval *timeout);
extern int ps2ipc_ioctl(int s, long cmd, void *argp);
extern int ps2ipc_getpeername(int s, struct sockaddr *name, int *namelen);
extern struct hostent *ps2ipc_gethostbyname(const char *name);

typedef struct {
    char *h_name;
    char **h_aliases;
    int h_addrtype;
    int h_length;
    char **h_addr_list;
} HttpsHostEnt;

typedef struct {
    u8 sin_len;
    u8 sin_family;
    u16 sin_port;
    u32 sin_addr;
    char sin_zero[8];
} HttpsSockaddrIn;

static u16 https_htons(u16 value)
{
    return (u16)((value << 8) | (value >> 8));
}


typedef struct {
    int sock;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt ca;
    mbedtls_ctr_drbg_context ctr;
    mbedtls_entropy_context entropy;
    u64 wait_started;
    int waiting;
} HttpsTls;

static HttpsStatusCallback https_status_callback;
static int https_retryable;
int httpsFailureRetryable(void) { return https_retryable; }
static int tlsTransportError(int result)
{
    return result == 0 || result == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY ||
           result == MBEDTLS_ERR_SSL_CONN_EOF || result == MBEDTLS_ERR_SSL_TIMEOUT;
}
static void *https_status_arg;
static HttpsStatusCallback https_trace_callback;
static void *https_trace_arg;
void httpsSetTraceCallback(HttpsStatusCallback callback, void *arg)
{ https_trace_callback = callback; https_trace_arg = arg; }
static void httpsTrace(const char *format, ...)
{
    char text[512];
    va_list args;
    if (!https_trace_callback) return;
    va_start(args, format); vsnprintf(text, sizeof(text), format, args); va_end(args);
    https_trace_callback(text, https_trace_arg);
}

void httpsSetStatusCallback(HttpsStatusCallback callback, void *arg)
{
    https_status_callback = callback;
    https_status_arg = arg;
}

static void httpsStatus(const char *status)
{
    if (https_status_callback != NULL)
        https_status_callback(status, https_status_arg);
}

mbedtls_ms_time_t mbedtls_ms_time(void)
{
    clock_t ticks = clock();
    if (ticks == (clock_t)-1 || CLOCKS_PER_SEC <= 0)
        return 0;
    return (mbedtls_ms_time_t)(((u64)ticks * 1000ULL) / (u64)CLOCKS_PER_SEC);
}

static u64 https_entropy_counter;
static u32 https_entropy_network_ticks;

typedef struct {
    unsigned char sdk_random[32];
    u32 cpu_ticks_sample[32];
    clock_t clock_sample[8];
    sceCdCLOCK rtc;
    u64 timer_ms;
    u64 counter;
    u32 network_ticks;
} HttpsEntropyMaterial;

int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen)
{
    size_t produced = 0;
    (void)data;

    if (olen == NULL || output == NULL)
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    *olen = 0;

    /* PS2SDK's getrandom() ultimately depends on a weak _getentropy()
     * implementation, so never present it to TLS as the sole source. Fold it
     * together with full-width COP0 Count samples, RTC state, user/action
     * timing carried by Timer(), a monotonic local counter, and DNS/TCP timing,
     * then condition each block through SHA-256. This is defense-in-depth for
     * hardware without a documented TRNG, not a claim that cpu_ticks is one. */
    while (produced < len) {
        HttpsEntropyMaterial material;
        unsigned char digest[32];
        ssize_t got;
        size_t take;
        int i;

        memset(&material, 0, sizeof(material));
        got = getrandom(material.sdk_random, sizeof(material.sdk_random), 0);
        if (got < 0)
            memset(material.sdk_random, 0, sizeof(material.sdk_random));

        for (i = 0; i < 32; i++) {
            material.cpu_ticks_sample[i] = cpu_ticks();
            if ((i & 3) == 0)
                material.clock_sample[i >> 2] = clock();
        }
        memset(&material.rtc, 0, sizeof(material.rtc));
        sceCdReadClock(&material.rtc);
        material.timer_ms = Timer();
        material.counter = ++https_entropy_counter;
        material.network_ticks = https_entropy_network_ticks ^ cpu_ticks();

        if (mbedtls_sha256((const unsigned char *)&material, sizeof(material),
                           digest, 0) != 0)
            return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;

        take = len - produced;
        if (take > sizeof(digest))
            take = sizeof(digest);
        memcpy(output + produced, digest, take);
        produced += take;
    }

    *olen = produced;
    return 0;
}

static int ps2_tls_send(void *ctx, const unsigned char *buf, size_t len)
{
    HttpsTls *tls = ctx;
    int sock = tls->sock;
    int r;

    if (len > INT_MAX)
        len = INT_MAX;
    r = ps2ipc_send(sock, buf, (int)len, 0);
    if (r > 0) tls->waiting = 0;
    return r < 0 ? MBEDTLS_ERR_SSL_WANT_WRITE : r;
}

static int ps2_tls_recv(void *ctx, unsigned char *buf, size_t len)
{
    HttpsTls *tls = ctx;
    int sock = tls->sock;
    int r;

    if (len > INT_MAX)
        len = INT_MAX;
    r = ps2ipc_recv(sock, buf, (int)len, 0);
    if (r > 0) tls->waiting = 0;
    return r < 0 ? MBEDTLS_ERR_SSL_WANT_READ : r;
}

static int socket_wait(int sock, int want_write, int timeout_ms)
{
    fd_set readfds, writefds, exceptfds;
    struct timeval tv;
    int r;

    FD_ZERO(&readfds);
    FD_ZERO(&writefds);
    FD_ZERO(&exceptfds);
    if (want_write)
        FD_SET(sock, &writefds);
    else
        FD_SET(sock, &readfds);
    FD_SET(sock, &exceptfds);

    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    r = ps2ipc_select(sock + 1,
                      want_write ? NULL : &readfds,
                      want_write ? &writefds : NULL,
                      &exceptfds, &tv);
    if (r <= 0)
        return r;
    if (FD_ISSET(sock, &exceptfds))
        return -1;
    return FD_ISSET(sock, want_write ? &writefds : &readfds) ? 1 : 0;
}

static int wait_tls_io(HttpsTls *tls, int result)
{
    int want_write = result == MBEDTLS_ERR_SSL_WANT_WRITE;
    u64 now = Timer(), elapsed;
    if (!tls->waiting) { tls->wait_started = now; tls->waiting = 1; }
    elapsed = now - tls->wait_started;
    /* Some socket failures keep select() ready while recv/send still fail.
     * Bound the whole no-progress retry sequence, not each select() alone.
     * BIO callbacks reset the budget only when actual bytes move. */
    if (elapsed >= HTTPS_IO_TIMEOUT_MS) return -1;
    return socket_wait(tls->sock, want_write, HTTPS_IO_TIMEOUT_MS - (int)elapsed) > 0 ? 0 : -1;
}

static int ps2_tcp_connect(int *sock, const char *host)
{
    HttpsHostEnt *entry;
    HttpsSockaddrIn addr, peer;
    u32 nonblock = 1;
    int peer_len;
    int r;

    if (sock == NULL || host == NULL)
        return -1;
    httpsTrace("DNS begin host=%s", host);
    httpsStatus("Resolving server address");
    entry = (HttpsHostEnt *)(void *)ps2ipc_gethostbyname(host);
    if (entry == NULL || entry->h_addr_list == NULL || entry->h_addr_list[0] == NULL) {
        httpsTrace("DNS FAILED host=%s", host); return -1;
    }
    { const unsigned char *ip = (const unsigned char *)entry->h_addr_list[0];
      httpsTrace("DNS result %s -> %u.%u.%u.%u", host, ip[0], ip[1], ip[2], ip[3]); }

    *sock = ps2ipc_socket(AF_INET, SOCK_STREAM, HTTPS_IPPROTO_TCP);
    httpsTrace("TCP socket result=%d", *sock);
    if (*sock < 0)
        return -1;
    if (ps2ipc_ioctl(*sock, HTTPS_FIONBIO, &nonblock) < 0) {
        ps2ipc_disconnect(*sock);
        *sock = -1;
        return -1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_len = sizeof(addr);
    addr.sin_family = AF_INET;
    addr.sin_port = https_htons(443);
    memcpy(&addr.sin_addr, entry->h_addr_list[0], sizeof(addr.sin_addr));

    httpsStatus("Connecting to server");
    httpsTrace("TCP connect host=%s port=443 socket=%d", host, *sock);
    r = ps2ipc_connect(*sock, (struct sockaddr *)&addr, sizeof(addr));
    httpsTrace("TCP connect returned %d", r);
    if (r < 0) {
        r = socket_wait(*sock, 1, HTTPS_IO_TIMEOUT_MS);
        httpsTrace("TCP ready wait returned %d (timeout=%d ms)", r, HTTPS_IO_TIMEOUT_MS);
        if (r <= 0) {
            ps2ipc_disconnect(*sock);
            *sock = -1;
            return -1;
        }
        memset(&peer, 0, sizeof(peer));
        peer_len = sizeof(peer);
        r = ps2ipc_getpeername(*sock, (struct sockaddr *)&peer, &peer_len);
        httpsTrace("TCP getpeername rc=%d", r);
        if (r < 0) {
            ps2ipc_disconnect(*sock);
            *sock = -1;
            return -1;
        }
    }
    return 0;
}

static void set_error(char *error, int error_size, const char *where, int code)
{
    char detail[128];
    if (error == NULL || error_size <= 0)
        return;
    if (code != 0) {
        mbedtls_strerror(code, detail, sizeof(detail));
        snprintf(error, error_size, "%s: %s (%d)", where, detail, code);
    } else
        snprintf(error, error_size, "%s", where);
}

/* Keep the PEM as a tracked compiler dependency so bundle changes rebuild
 * the native HTTPS client. The final byte terminates it for Mbed TLS. */
static const unsigned char embedded_ca[] = {
#embed "../res/LAUNCHSTATION-CA.PEM" suffix(, 0)
};
_Static_assert(sizeof(embedded_ca) > 1 && sizeof(embedded_ca) <= 256 * 1024 + 1,
               "Invalid embedded HTTPS CA bundle size");

unsigned char *httpsLoadCaBundle(const char *path, unsigned *size)
{
    unsigned char *buf;
    s64 len;
    int fd, done = 0;

    *size = 0;
    if (!path[0]) {
        buf = malloc(sizeof(embedded_ca));
        if (buf) {
            memcpy(buf, embedded_ca, sizeof(embedded_ca));
            *size = sizeof(embedded_ca) - 1;
        }
        return buf;
    }
    fd = genOpen(path, FIO_O_RDONLY);
    if (fd < 0)
        return NULL;
    len = genLseek(fd, 0, SEEK_END);
    if (len <= 0 || len > 256 * 1024 || genLseek(fd, 0, SEEK_SET) != 0) {
        genClose(fd);
        return NULL;
    }
    buf = malloc((size_t)len + 1);
    if (buf == NULL) {
        genClose(fd);
        return NULL;
    }
    while (done < len) {
        int r = genRead(fd, buf + done, (int)(len - done));
        if (r <= 0 || r > len - done) {
            free(buf);
            genClose(fd);
            return NULL;
        }
        done += r;
    }
    if (genClose(fd) < 0) {
        free(buf);
        return NULL;
    }
    buf[len] = 0;
    *size = (unsigned)len;
    return buf;
}

static void tls_free(HttpsTls *tls)
{
    if (tls == NULL)
        return;
    /* This also handles fatal TLS errors and incomplete handshakes. Close the
     * transport without sending another TLS record from a failed session. */
    if (tls->sock >= 0) {
        ps2ipc_disconnect(tls->sock);
        tls->sock = -1;
    }
    mbedtls_ssl_free(&tls->ssl);
    mbedtls_ssl_config_free(&tls->conf);
    mbedtls_x509_crt_free(&tls->ca);
    mbedtls_ctr_drbg_free(&tls->ctr);
    mbedtls_entropy_free(&tls->entropy);
}

static void tls_verify_error(HttpsTls *tls, const char *host,
                             char *error, int error_size, int result)
{
    uint32_t flags = mbedtls_ssl_get_verify_result(&tls->ssl);

    if (error == NULL || error_size <= 0)
        return;
    /* An aborted handshake can have no verification result yet. Do not
     * interpret the unavailable sentinel as every certificate error. */
    if (flags == 0 || flags == (uint32_t)-1) {
        set_error(error, error_size, "TLS certificate verification failed", result);
        return;
    }
    if (flags & (MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE)) {
        snprintf(error, error_size,
                 "TLS certificate date check failed for %.80s; verify the PS2 date and time", host);
        return;
    }
    if (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH) {
        snprintf(error, error_size, "TLS certificate hostname check failed for %.80s", host);
        return;
    }
    if (flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED) {
        snprintf(error, error_size,
                 "TLS certificate is not trusted for %.80s. Update Launchstation or check your LAUNCHSTATION-CA.PEM override.", host);
        return;
    }
#if !defined(MBEDTLS_X509_REMOVE_INFO)
    {
        char info[192];
        if (mbedtls_x509_crt_verify_info(info, sizeof(info), "", flags) >= 0) {
            snprintf(error, error_size, "TLS certificate verification for %.60s: %.100s", host, info);
            return;
        }
    }
#endif
    set_error(error, error_size, "TLS certificate verification failed", result);
}

static const unsigned char *https_ca_bundle;
static unsigned https_ca_size;
void httpsSetCaBundle(const unsigned char *data, unsigned size)
{
    https_ca_bundle = data;
    https_ca_size = size;
}
static int tls_open(HttpsTls *tls, const char *host, const char *ca_path,
                    char *error, int error_size)
{
    static const unsigned char personal[] = "Launchstation HTTPS";
    unsigned char *ca_data = NULL;
    unsigned ca_len = 0;
    u32 network_start;
    int r;

    memset(tls, 0, sizeof(*tls));
    tls->sock = -1;
    mbedtls_ssl_init(&tls->ssl);
    mbedtls_ssl_config_init(&tls->conf);
    mbedtls_x509_crt_init(&tls->ca);
    mbedtls_ctr_drbg_init(&tls->ctr);
    mbedtls_entropy_init(&tls->entropy);

    if (ca_path == NULL) {
        set_error(error, error_size, "HTTPS CA bundle is required", 0);
        goto fail;
    }
    httpsTrace("TLS begin host=%s CA=%s", host, *ca_path ? ca_path : "embedded");
    httpsStatus("Loading trusted certificates");
    if (https_ca_bundle && https_ca_size && https_ca_size <= 256 * 1024) {
        ca_len = https_ca_size;
        ca_data = malloc(ca_len + 1);
        if (ca_data) { memcpy(ca_data, https_ca_bundle, ca_len); ca_data[ca_len] = 0; }
    } else ca_data = httpsLoadCaBundle(ca_path, &ca_len);
    if (ca_data == NULL) {
        set_error(error, error_size, "Could not read HTTPS CA bundle", 0);
        goto fail;
    }
    httpsTrace("CA loaded: %u bytes", ca_len);
    r = mbedtls_x509_crt_parse(&tls->ca, ca_data, (size_t)ca_len + 1);
    httpsTrace("CA parse rc=%d", r);
    free(ca_data);
    ca_data = NULL;
    if (r < 0) {
        set_error(error, error_size, "Could not parse HTTPS CA bundle", r);
        goto fail;
    }

    /* Establish TCP first so DNS/connect timing contributes to the entropy
     * conditioner. No TLS data is sent before the DRBG is
     * successfully seeded and the authenticated handshake completes. */
    network_start = cpu_ticks();
    r = ps2_tcp_connect(&tls->sock, host);
    https_entropy_network_ticks ^= (cpu_ticks() - network_start) ^ cpu_ticks();
    if (r != 0) {
        https_retryable = 1;
        set_error(error, error_size, "TCP connection", 0);
        goto fail;
    }
    httpsTrace("TCP connected; seeding TLS entropy");
    httpsStatus("Preparing secure connection");
    r = mbedtls_ctr_drbg_seed(&tls->ctr, mbedtls_entropy_func, &tls->entropy,
                              personal, sizeof(personal) - 1);
    if (r != 0) {
        set_error(error, error_size, "TLS random generator", r);
        goto fail;
    }
    r = mbedtls_ssl_config_defaults(&tls->conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT);
    if (r != 0) {
        set_error(error, error_size, "TLS configuration", r);
        goto fail;
    }
    mbedtls_ssl_conf_authmode(&tls->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&tls->conf, &tls->ca, NULL);
    mbedtls_ssl_conf_rng(&tls->conf, mbedtls_ctr_drbg_random, &tls->ctr);
    r = mbedtls_ssl_setup(&tls->ssl, &tls->conf);
    if (r != 0) {
        set_error(error, error_size, "TLS setup", r);
        goto fail;
    }
    r = mbedtls_ssl_set_hostname(&tls->ssl, host);
    if (r != 0) {
        set_error(error, error_size, "TLS hostname", r);
        goto fail;
    }
    mbedtls_ssl_set_bio(&tls->ssl, tls, ps2_tls_send, ps2_tls_recv, NULL);

    httpsTrace("TLS handshake start host=%s", host);
    httpsStatus("Verifying secure connection");
    while ((r = mbedtls_ssl_handshake(&tls->ssl)) != 0) {
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (wait_tls_io(tls, r) == 0)
                continue;
            httpsTrace("TLS handshake idle timeout host=%s", host);
            https_retryable = 1;
            set_error(error, error_size, "TLS handshake timed out", 0);
            goto fail;
        }
        /* VERIFY_REQUIRED aborts the handshake on a bad certificate. Read
         * its flags here, before freeing the session, as well as on success. */
        if (r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED)
            tls_verify_error(tls, host, error, error_size, r);
        else {
            https_retryable = tlsTransportError(r);
            set_error(error, error_size, "TLS handshake", r);
        }
        goto fail;
    }
    u32 verified = mbedtls_ssl_get_verify_result(&tls->ssl);
    httpsTrace("TLS handshake complete; verification flags=0x%08x", (unsigned)verified);
    if (verified != 0) {
        tls_verify_error(tls, host, error, error_size, 0);
        goto fail;
    }
    return 0;

fail:
    httpsTrace("TLS FAILED host=%s: %s", host, error && error_size > 0 ? error : "no error text");
    free(ca_data);
    tls_free(tls);
    return -1;
}

static int ssl_write_all(HttpsTls *tls, const void *data, int len,
                         char *error, int error_size)
{
    const unsigned char *p = data;
    int done = 0;
    while (done < len) {
        int r = mbedtls_ssl_write(&tls->ssl, p + done, (size_t)(len - done));
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (wait_tls_io(tls, r) == 0)
                continue;
            https_retryable = 1;
            set_error(error, error_size, "HTTPS write timed out", 0);
            return -1;
        }
        if (r <= 0) {
            https_retryable = tlsTransportError(r);
            set_error(error, error_size, "HTTPS write", r);
            return -1;
        }
        done += r;
    }
    return 0;
}

static int header_value(const char *headers, const char *name, char *out, int out_size)
{
    const char *p = headers;
    size_t n = strlen(name);

    while (p && *p) {
        const char *e = strstr(p, "\r\n");
        int line_len = e ? (int)(e - p) : (int)strlen(p);
        if (line_len > (int)n && !strncasecmp(p, name, n) && p[n] == ':') {
            const char *v = p + n + 1;
            int copy;
            while (*v == ' ' || *v == '\t')
                v++;
            copy = line_len - (int)(v - p);
            if (copy >= out_size)
                copy = out_size - 1;
            memcpy(out, v, copy);
            out[copy] = 0;
            return 1;
        }
        p = e ? e + 2 : NULL;
    }
    if (out_size > 0)
        out[0] = 0;
    return 0;
}

static int decode_chunked(char *buf, int len)
{
    char *r = buf, *w = buf, *end = buf + len;
    while (r < end) {
        char *line_end = strstr(r, "\r\n");
        unsigned long chunk;
        char *num_end;
        if (line_end == NULL)
            return -1;
        *line_end = 0;
        chunk = strtoul(r, &num_end, 16);
        if (num_end == r)
            return -1;
        r = line_end + 2;
        if (chunk == 0) {
            *w = 0;
            return (int)(w - buf);
        }
        if (chunk > (unsigned long)(end - r) || w + chunk > buf + len)
            return -1;
        memmove(w, r, chunk);
        w += chunk;
        r += chunk;
        if (r + 2 > end || r[0] != '\r' || r[1] != '\n')
            return -1;
        r += 2;
    }
    return -1;
}

static int read_response(HttpsTls *tls, HttpsResponse *response,
                         char *error, int error_size)
{
    char *raw, *header_end, value[64];
    int cap = HTTPS_HEADER_MAX + HTTPS_BODY_MAX + 1;
    int used = 0, header_len, body_len;
    int content_length = -1;
    int chunked = 0;

    raw = malloc(cap);
    if (raw == NULL) {
        set_error(error, error_size, "Out of memory reading HTTPS response", 0);
        return -1;
    }

    httpsStatus("Receiving server response");
    while (used < cap - 1) {
        int r = mbedtls_ssl_read(&tls->ssl, (unsigned char *)raw + used, (size_t)(cap - 1 - used));
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (wait_tls_io(tls, r) == 0)
                continue;
            free(raw);
            set_error(error, error_size, "HTTPS read timed out", 0);
            return -1;
        }
        if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == 0)
            break;
        if (r < 0) {
            free(raw);
            set_error(error, error_size, "HTTPS read", r);
            return -1;
        }
        used += r;
        raw[used] = 0;
        header_end = strstr(raw, "\r\n\r\n");
        if (header_end != NULL) {
            char saved = *header_end;
            *header_end = 0;
            if (header_value(raw, "Content-Length", value, sizeof(value)))
                content_length = atoi(value);
            if (header_value(raw, "Transfer-Encoding", value, sizeof(value)) &&
                strstr(value, "chunked") != NULL)
                chunked = 1;
            *header_end = saved;
            header_len = (int)(header_end + 4 - raw);
            if (header_len > HTTPS_HEADER_MAX) {
                free(raw);
                set_error(error, error_size, "HTTPS response headers are too large", 0);
                return -1;
            }
            if (!chunked && content_length > HTTPS_BODY_MAX) {
                free(raw);
                set_error(error, error_size, "HTTPS response body is too large", 0);
                return -1;
            }
            if (!chunked && content_length >= 0 && used >= header_len + content_length)
                break;
        }
    }
    if (used == cap - 1) {
        free(raw);
        set_error(error, error_size, "HTTPS response exceeded the receive limit", 0);
        return -1;
    }
    raw[used] = 0;
    header_end = strstr(raw, "\r\n\r\n");
    if (header_end == NULL) {
        free(raw);
        set_error(error, error_size, "Malformed HTTPS response", 0);
        return -1;
    }
    if (sscanf(raw, "HTTP/%*d.%*d %d", &response->status) != 1) {
        free(raw);
        set_error(error, error_size, "Missing HTTPS status", 0);
        return -1;
    }

    header_len = (int)(header_end + 4 - raw);
    body_len = used - header_len;
    *header_end = 0;

    if (header_len > HTTPS_HEADER_MAX) {
        free(raw);
        set_error(error, error_size, "HTTPS response headers are too large", 0);
        return -1;
    }
    if (!chunked && header_value(raw, "Content-Length", value, sizeof(value))) {
        int declared = atoi(value);
        if (declared < 0 || declared > HTTPS_BODY_MAX) {
            free(raw);
            set_error(error, error_size, "HTTPS response body is too large", 0);
            return -1;
        }
        if (body_len < declared) {
            free(raw);
            set_error(error, error_size, "Truncated HTTPS response body", 0);
            return -1;
        }
    }

    header_value(raw, "Location", response->location, sizeof(response->location));
    if (header_value(raw, "Transfer-Encoding", value, sizeof(value)) &&
        strstr(value, "chunked") != NULL) {
        int decoded = decode_chunked(raw + header_len, body_len);
        if (decoded < 0) {
            free(raw);
            set_error(error, error_size, "Malformed chunked HTTPS response", 0);
            return -1;
        }
        body_len = decoded;
    } else if (header_value(raw, "Content-Length", value, sizeof(value))) {
        int declared = atoi(value);
        if (declared >= 0 && declared < body_len)
            body_len = declared;
    }

    response->body = malloc((size_t)body_len + 1);
    if (response->body == NULL) {
        free(raw);
        set_error(error, error_size, "Out of memory storing HTTPS response", 0);
        return -1;
    }
    memcpy(response->body, raw + header_len, body_len);
    response->body[body_len] = 0;
    response->body_len = body_len;
    free(raw);
    return 0;
}

void httpsResponseFree(HttpsResponse *response)
{
    if (response == NULL)
        return;
    free(response->body);
    memset(response, 0, sizeof(*response));
}

static int request_open(HttpsTls *tls, const char *method, const char *host,
                        const char *path, const char *headers, int content_len,
                        const char *ca_path, char *error, int error_size)
{
    char *request;
    int len, cap;

    if (tls_open(tls, host, ca_path, error, error_size) < 0)
        return -1;
    cap = 1024 + (headers ? (int)strlen(headers) : 0) + (int)strlen(path) + (int)strlen(host);
    request = malloc(cap);
    if (request == NULL) {
        tls_free(tls);
        set_error(error, error_size, "Out of memory creating HTTPS request", 0);
        return -1;
    }
    httpsStatus("Sending secure request");
    len = snprintf(request, cap,
                   "%s %s HTTP/1.1\r\n"
                   "Host: %s\r\n"
                   "User-Agent: Launchstation/HTTPS\r\n"
                   "Accept: application/json\r\n"
                   "Connection: close\r\n"
                   "%s"
                   "Content-Length: %d\r\n\r\n",
                   method, path, host, headers ? headers : "", content_len);
    if (len <= 0 || len >= cap || ssl_write_all(tls, request, len, error, error_size) < 0) {
        free(request);
        tls_free(tls);
        return -1;
    }
    free(request);
    return 0;
}

int httpsRequest(const char *method, const char *host, const char *path,
                 const char *headers, const void *body, int body_len,
                 const char *ca_path, HttpsResponse *response,
                 char *error, int error_size)
{
    HttpsTls tls;
    https_retryable = 0;

    if (response == NULL || method == NULL || host == NULL || path == NULL ||
        ca_path == NULL || body_len < 0)
        return -1;
    memset(response, 0, sizeof(*response));
    if (request_open(&tls, method, host, path, headers, body_len, ca_path, error, error_size) < 0)
        return -1;
    if (body_len > 0 && ssl_write_all(&tls, body, body_len, error, error_size) < 0) {
        tls_free(&tls);
        return -1;
    }
    if (read_response(&tls, response, error, error_size) < 0) {
        tls_free(&tls);
        return -1;
    }
    tls_free(&tls);
    return 0;
}

static int split_https_url(const char *url, char *host, int host_size,
                           char *path, int path_size)
{
    const char *p, *slash;
    int host_len;
    if (url == NULL || strncmp(url, "https://", 8))
        return -1;
    p = url + 8;
    slash = strchr(p, '/');
    if (slash == NULL)
        slash = p + strlen(p);
    host_len = (int)(slash - p);
    if (host_len <= 0 || host_len >= host_size)
        return -1;
    memcpy(host, p, host_len);
    host[host_len] = 0;
    if (*slash)
        snprintf(path, path_size, "%s", slash);
    else
        snprintf(path, path_size, "/");
    return 0;
}

typedef struct {
    char line[40];
    int line_len;
    int state; /* 0=size, 1=data, 2=CR, 3=LF, 4=done, 5=trailers */
    int trailer_bytes, trailer_cr;
    unsigned long left;
} HttpsChunkDecoder;

typedef struct {
    unsigned char *data;
    int used, offset;
    unsigned char *memory;
} HttpsDownloadBuffer;

/* TLS records and HTTP chunks have arbitrary lengths and source alignment.
 * fileXio splits unaligned EE buffers before FatFs, whose direct whole-sector
 * writes can then pass an unaligned IOP pointer to ATA DMA. Accumulate aligned
 * batches so both the file offset and IOP source stay aligned for those writes.
 * A partial final sector goes through the filesystem's own sector buffer. */
static int download_flush(int fd, HttpsDownloadBuffer *buffer,
                          char *error, int error_size)
{
    while (buffer->used) {
        int take = buffer->used, r;
        /* A short write can end inside a sector. Finish just that sector
         * before submitting another direct whole-sector transfer. */
        if ((buffer->offset & 511) && take > 512 - (buffer->offset & 511))
            take = 512 - (buffer->offset & 511);
        r = genWrite(fd, buffer->data, take);
        if (r <= 0 || r > take) {
            set_error(error, error_size, "Could not write downloaded update", 0);
            return -1;
        }
        buffer->offset += r;
        buffer->used -= r;
        if (buffer->used) memmove(buffer->data, buffer->data + r, buffer->used);
    }
    return 0;
}

static int download_write(int fd, HttpsDownloadBuffer *buffer,
                          const unsigned char *data, int len,
                          int max_bytes, int *written,
                          mbedtls_sha256_context *sha,
                          char *error, int error_size)
{
    int done = 0;

    if (len < 0 || *written > max_bytes - len) {
        set_error(error, error_size, "HTTPS download exceeds the size limit", 0);
        return -1;
    }
    if (buffer->memory) {
        memcpy(buffer->memory + *written, data, len);
        buffer->offset += len;
        done = len;
    }
    while (done < len) {
        int take = HTTPS_IO - buffer->used;
        if (take > len - done) take = len - done;
        memcpy(buffer->data + buffer->used, data + done, take);
        buffer->used += take;
        done += take;
        if (buffer->used == HTTPS_IO && download_flush(fd, buffer, error, error_size) < 0)
            return -1;
    }
    if (sha && mbedtls_sha256_update(sha, data, (size_t)len) != 0) {
        set_error(error, error_size, "Could not hash downloaded update", 0);
        return -1;
    }
    *written += len;
    return 0;
}

static int download_chunked_consume(HttpsChunkDecoder *dec,
                                    const unsigned char *data, int len,
                                    int fd, HttpsDownloadBuffer *buffer,
                                    int max_bytes, int *written,
                                    mbedtls_sha256_context *sha,
                                    char *error, int error_size)
{
    int at = 0;

    while (at < len && dec->state != 4) {
        if (dec->state == 0) {
            unsigned char ch = data[at++];
            if (ch == '\n') {
                char *end;
                unsigned long size;

                while (dec->line_len > 0 &&
                       (dec->line[dec->line_len - 1] == '\r' ||
                        dec->line[dec->line_len - 1] == ' ' ||
                        dec->line[dec->line_len - 1] == '\t'))
                    dec->line_len--;
                dec->line[dec->line_len] = 0;
                size = strtoul(dec->line, &end, 16);
                if (end == dec->line) {
                    set_error(error, error_size, "Malformed chunked HTTPS response", 0);
                    return -1;
                }
                dec->line_len = 0;
                dec->left = size;
                dec->state = size == 0 ? 5 : 1;
            } else {
                if (dec->line_len >= (int)sizeof(dec->line) - 1) {
                    set_error(error, error_size, "Chunk header is too large", 0);
                    return -1;
                }
                dec->line[dec->line_len++] = (char)ch;
            }
        } else if (dec->state == 1) {
            int take = len - at;
            if ((unsigned long)take > dec->left)
                take = (int)dec->left;
            if (take > 0 &&
                download_write(fd, buffer, data + at, take, max_bytes, written,
                               sha, error, error_size) < 0)
                return -1;
            at += take;
            dec->left -= (unsigned long)take;
            if (dec->left == 0)
                dec->state = 2;
        } else if (dec->state == 2) {
            if (data[at++] != '\r') {
                set_error(error, error_size, "Malformed chunk terminator", 0);
                return -1;
            }
            dec->state = 3;
        } else if (dec->state == 3) {
            if (data[at++] != '\n') {
                set_error(error, error_size, "Malformed chunk terminator", 0);
                return -1;
            }
            dec->state = 0;
        } else if (dec->state == 5) {
            unsigned char ch = data[at++];
            if (++dec->trailer_bytes > HTTPS_HEADER_MAX) {
                set_error(error, error_size, "HTTPS trailers are too large", 0); return -1;
            }
            if (ch == '\n' && dec->trailer_cr) {
                dec->trailer_cr = 0;
                if (!dec->line_len) dec->state = 4;
                dec->line_len = 0;
            } else if (ch == '\r' && !dec->trailer_cr) dec->trailer_cr = 1;
            else if (dec->trailer_cr || (ch < 32 && ch != '\t')) {
                set_error(error, error_size, "Malformed HTTPS trailers", 0); return -1;
            } else dec->line_len++;
        }
    }
    if (at != len) {
        set_error(error, error_size, "Unexpected bytes after HTTPS body", 0); return -1;
    }
    return dec->state == 4 ? 1 : 0;
}

/* Only a scoped download batch retains connections. Metadata requests and
 * updater calls outside the installer retain their existing close behavior.
 * TLS contexts stay at one heap address: Mbed TLS keeps pointers into them. */
static HttpsTls *download_cached;
static int download_batch;
static char download_host[256], download_ca[1025];
static const unsigned char *download_ca_memory;
static unsigned download_ca_bytes;
static void downloadDrop(HttpsTls *tls)
{
    if (tls) { tls_free(tls); free(tls); }
}
void httpsDownloadBatchEnd(void)
{
    downloadDrop(download_cached); download_cached = NULL; download_batch = 0;
}
void httpsDownloadBatchBegin(void)
{
    httpsDownloadBatchEnd(); download_batch = 1;
}
static HttpsTls *downloadOpen(const char *host, const char *ca, int *reused, char *error, int error_size)
{
    HttpsTls *tls;
    *reused = 0;
    if (download_cached && !strcmp(host, download_host) && !strcmp(ca, download_ca) &&
        download_ca_memory == https_ca_bundle && download_ca_bytes == https_ca_size) {
        tls = download_cached; download_cached = NULL; *reused = 1;
        tls->waiting = 0;
        httpsStatus("Reusing secure connection"); return tls;
    }
    downloadDrop(download_cached); download_cached = NULL;
    if (strlen(host) >= sizeof(download_host) || strlen(ca) >= sizeof(download_ca)) {
        set_error(error, error_size, "HTTPS host or CA path is too long", 0); return NULL;
    }
    tls = malloc(sizeof(*tls));
    if (!tls) { set_error(error, error_size, "Out of memory creating HTTPS session", 0); return NULL; }
    if (tls_open(tls, host, ca, error, error_size) < 0) { free(tls); return NULL; }
    strcpy(download_host, host); strcpy(download_ca, ca);
    download_ca_memory = https_ca_bundle; download_ca_bytes = https_ca_size;
    return tls;
}
static void downloadRelease(HttpsTls *tls, int persistent)
{
    if (download_batch && persistent) download_cached = tls;
    else downloadDrop(tls);
}
static int downloadPersistent(const char *headers)
{
    char value[256];
    if (strncmp(headers, "HTTP/1.1 ", 9)) return 0;
    if (header_value(headers, "Connection", value, sizeof(value))) {
        const char *p = value;
        while (*p) {
            while (*p == ',' || *p == ' ' || *p == '\t') p++;
            const char *end = p; while (*end && *end != ',') end++;
            const char *trim = end; while (trim > p && (trim[-1] == ' ' || trim[-1] == '\t')) trim--;
            if (trim - p == 5 && !strncasecmp(p, "close", 5)) return 0;
            p = end;
        }
    }
    return download_batch;
}

static int downloadOnce(const char *url, int fd, void *memory, const char *ca_path,
                    int max_bytes, int *out_size,
                    unsigned char digest[32],
                    HttpsProgressCallback progress, void *progress_arg,
                    HttpsDownloadControl control, char *error, int error_size, int *retry)
{
    char current[HTTPS_LOCATION_MAX];
    int redirect;
    *retry = 0;
    https_retryable = 0;

    if (url == NULL || (fd < 0 && !memory) || ca_path == NULL || max_bytes <= 0)
        return -1;
    if (strlen(url) >= sizeof(current)) {
        set_error(error, error_size, "HTTPS download URL is too long", 0);
        return -1;
    }
    snprintf(current, sizeof(current), "%s", url);
    if (out_size)
        *out_size = 0;
    if (digest)
        memset(digest, 0, 32);

    for (redirect = 0; redirect < 6; redirect++) {
        int stopped = control ? control(progress_arg) : 0;
        if (stopped < 0) return stopped;
        HttpsTls *tls;
        int reused = 0, persistent = 0;
        char host[256], path[2048], request[4096];
        char *raw, *header_end, value[64], location[HTTPS_LOCATION_MAX];
        unsigned char *io_buf;
        int used = 0, header_len, body_len, status, chunked = 0;
        int content_length = -1, written = 0, complete = 0, r;
        mbedtls_sha256_context sha;
        mbedtls_sha256_context *checksum = digest ? &sha : NULL;
        HttpsChunkDecoder decoder;
        HttpsDownloadBuffer buffer = {.memory = memory};

        raw = malloc(HTTPS_HEADER_MAX + HTTPS_IO + 1);
        /* Keep TLS input and the aligned file-output batch separate. */
        io_buf = memalign(64, HTTPS_IO * 2);
        if (raw == NULL || io_buf == NULL) {
            free(raw);
            free(io_buf);
            set_error(error, error_size, "Out of memory preparing HTTPS download", 0);
            return -1;
        }
        buffer.data = io_buf + HTTPS_IO;
        buffer.used = buffer.offset = 0;
        if (split_https_url(current, host, sizeof(host), path, sizeof(path)) < 0) {
            free(raw);
            free(io_buf);
            set_error(error, error_size, "Invalid HTTPS download URL", 0);
            return -1;
        }
        if ((tls = downloadOpen(host, ca_path, &reused, error, error_size)) == NULL) {
            free(raw);
            free(io_buf);
            return -1;
        }

        r = snprintf(request, sizeof(request),
                     "GET %s HTTP/1.1\r\n"
                     "Host: %s\r\n"
                     "User-Agent: Launchstation/Updater\r\n"
                     "Accept: application/octet-stream\r\n"
                     "Connection: %s\r\n\r\n",
                     path, host, download_batch ? "keep-alive" : "close");
        if (r <= 0 || r >= (int)sizeof(request) ||
            ssl_write_all(tls, request, r, error, error_size) < 0) {
            *retry = reused; /* A stale cached connection has not written a file body. */
            downloadDrop(tls);
            free(raw);
            free(io_buf);
            return -1;
        }

        httpsStatus("Receiving download headers");
        header_end = NULL;
        while (used < HTTPS_HEADER_MAX + HTTPS_IO && header_end == NULL) {
            r = mbedtls_ssl_read(&tls->ssl, (unsigned char *)raw + used,
                                 HTTPS_HEADER_MAX + HTTPS_IO - used);
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {
                if (wait_tls_io(tls, r) == 0)
                    continue;
                *retry = reused;
                downloadDrop(tls);
                free(raw);
                free(io_buf);
                https_retryable = 1;
                set_error(error, error_size, "HTTPS download timed out", 0);
                return -1;
            }
            if (r <= 0) {
                *retry = reused;
                downloadDrop(tls);
                free(raw);
                free(io_buf);
                https_retryable = tlsTransportError(r);
                set_error(error, error_size, "Truncated HTTPS download headers", 0);
                return -1;
            }
            used += r;
            raw[used] = 0;
            header_end = strstr(raw, "\r\n\r\n");
        }
        if (header_end == NULL) {
            downloadDrop(tls);
            free(raw);
            free(io_buf);
            set_error(error, error_size, "HTTPS download headers are too large", 0);
            return -1;
        }

        header_len = (int)(header_end + 4 - raw);
        body_len = used - header_len;
        *header_end = 0;
        if (header_len > HTTPS_HEADER_MAX) {
            downloadDrop(tls); free(raw); free(io_buf);
            set_error(error, error_size, "HTTPS download headers are too large", 0); return -1;
        }
        if (sscanf(raw, "HTTP/%*d.%*d %d", &status) != 1) {
            downloadDrop(tls);
            free(raw);
            free(io_buf);
            set_error(error, error_size, "Missing HTTPS download status", 0);
            return -1;
        }
        httpsTrace("HTTP response host=%s status=%d", host, status);
        location[0] = 0;
        header_value(raw, "Location", location, sizeof(location));

        if (location[0]) httpsTrace("HTTP Location: %s", location);
        if (status == 301 || status == 302 || status == 303 ||
            status == 307 || status == 308) {
            downloadDrop(tls);
            free(raw);
            free(io_buf);
            if (location[0] == 0) {
                set_error(error, error_size, "HTTPS redirect had no Location", 0);
                return -1;
            }
            if (!strncmp(location, "https://", 8)) {
                if (strlen(location) >= sizeof(current)) {
                    set_error(error, error_size, "HTTPS redirect URL is too long", 0);
                    return -1;
                }
                snprintf(current, sizeof(current), "%s", location);
            } else if (location[0] == '/') {
                if (snprintf(current, sizeof(current), "https://%s%s",
                             host, location) >= (int)sizeof(current)) {
                    set_error(error, error_size, "HTTPS redirect URL is too long", 0);
                    return -1;
                }
            } else {
                set_error(error, error_size, "Unsupported HTTPS redirect", 0);
                return -1;
            }
            continue;
        }

        if (status != 200) {
            downloadDrop(tls);
            free(raw);
            free(io_buf);
            if (error != NULL && error_size > 0)
                snprintf(error, error_size, "HTTPS download returned HTTP %d", status);
            https_retryable = status == 408 || status == 502 || status == 503 || status == 504;
            return status == 404 ? -ENOENT : -1;
        }

        if (header_value(raw, "Content-Length", value, sizeof(value))) {
            char *end;
            unsigned long length = strtoul(value, &end, 10);
            while (*end == ' ' || *end == '\t') end++;
            if (!isdigit((unsigned char)value[0]) || *end || length > INT_MAX) {
                downloadDrop(tls);
                free(raw);
                free(io_buf);
                set_error(error, error_size, "Invalid HTTPS Content-Length", 0);
                return -1;
            }
            content_length = length;
        }
        if (content_length > max_bytes) {
            downloadDrop(tls);
            free(raw);
            free(io_buf);
            set_error(error, error_size, "HTTPS download exceeds the size limit", 0);
            return -1;
        }
        if (header_value(raw, "Transfer-Encoding", value, sizeof(value))) {
            size_t length = strlen(value);
            while (length && (value[length - 1] == ' ' || value[length - 1] == '\t')) value[--length] = 0;
            if (strcasecmp(value, "chunked")) {
                downloadDrop(tls); free(raw); free(io_buf);
                set_error(error, error_size, "Unsupported HTTPS transfer encoding", 0); return -1;
            }
            chunked = 1;
        }

        persistent = (chunked || content_length >= 0) && downloadPersistent(raw);
        complete = !chunked && content_length == 0;
        if (!memory && genLseek(fd, 0, SEEK_SET) != 0) {
            downloadDrop(tls);
            free(raw);
            free(io_buf);
            set_error(error, error_size, "Could not rewind update file", 0);
            return -1;
        }
        mbedtls_sha256_init(&sha);
        if (checksum && mbedtls_sha256_starts(checksum, 0) != 0) {
            mbedtls_sha256_free(&sha);
            downloadDrop(tls);
            free(raw);
            free(io_buf);
            set_error(error, error_size, "Could not start update checksum", 0);
            return -1;
        }
        memset(&decoder, 0, sizeof(decoder));
        if (control && (stopped = control(progress_arg)) < 0) goto cancelled;
        if (progress) progress(0, chunked || content_length < 0 ? 0 : content_length, progress_arg);

        if (body_len > 0) {
            if (chunked)
                r = download_chunked_consume(&decoder,
                                             (unsigned char *)raw + header_len,
                                             body_len, fd, &buffer, max_bytes, &written,
                                             checksum, error, error_size);
            else {
                int take = body_len;
                if (content_length >= 0 && take > content_length) {
                    persistent = 0; take = content_length;
                }
                r = download_write(fd, &buffer, (unsigned char *)raw + header_len,
                                   take, max_bytes, &written,
                                   checksum, error, error_size);
            }
            if (r < 0) {
                mbedtls_sha256_free(&sha);
                downloadDrop(tls);
                free(raw);
                free(io_buf);
                return -1;
            }
            if (chunked && r > 0)
                complete = 1;
            if (!chunked && content_length >= 0 && written == content_length)
                complete = 1;
        }
        free(raw);
        raw = NULL;
        if (progress) progress(buffer.offset, chunked || content_length < 0 ? 0 : content_length, progress_arg);

        while (!complete) {
            if (control && (stopped = control(progress_arg)) < 0) goto cancelled;
            r = mbedtls_ssl_read(&tls->ssl, io_buf, HTTPS_IO);
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {
                if (wait_tls_io(tls, r) == 0)
                    continue;
                mbedtls_sha256_free(&sha);
                downloadDrop(tls);
                free(io_buf);
                https_retryable = 1;
                set_error(error, error_size, "HTTPS download timed out", 0);
                return -1;
            }
            if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == 0) {
                if (chunked && decoder.state != 4) {
                    mbedtls_sha256_free(&sha);
                    downloadDrop(tls);
                    free(io_buf);
                    https_retryable = 1;
                    set_error(error, error_size, "Truncated chunked HTTPS download", 0);
                    return -1;
                }
                if (!chunked && content_length >= 0 && written != content_length) {
                    mbedtls_sha256_free(&sha);
                    downloadDrop(tls);
                    free(io_buf);
                    https_retryable = 1;
                    set_error(error, error_size, "Truncated HTTPS download", 0);
                    return -1;
                }
                complete = 1;
                break;
            }
            if (r < 0) {
                mbedtls_sha256_free(&sha);
                downloadDrop(tls);
                free(io_buf);
                https_retryable = tlsTransportError(r);
                set_error(error, error_size, "HTTPS download read failed", r);
                return -1;
            }

            if (chunked) {
                int cr = download_chunked_consume(&decoder, io_buf, r, fd,
                                                  &buffer, max_bytes, &written, checksum,
                                                  error, error_size);
                if (cr < 0) {
                    mbedtls_sha256_free(&sha);
                    downloadDrop(tls);
                    free(io_buf);
                    return -1;
                }
                if (cr > 0)
                    complete = 1;
            } else {
                int take = r;
                if (content_length >= 0 && take > content_length - written) {
                    persistent = 0; take = content_length - written;
                }
                if (take > 0 &&
                    download_write(fd, &buffer, io_buf, take, max_bytes, &written,
                                   checksum, error, error_size) < 0) {
                    mbedtls_sha256_free(&sha);
                    downloadDrop(tls);
                    free(io_buf);
                    return -1;
                }
                if (content_length >= 0 && written == content_length)
                    complete = 1;
            }
            if (progress) progress(buffer.offset, chunked || content_length < 0 ? 0 : content_length, progress_arg);
        }

        if (download_flush(fd, &buffer, error, error_size) < 0) {
            mbedtls_sha256_free(&sha);
            downloadDrop(tls);
            free(io_buf);
            return -1;
        }
        if (checksum && mbedtls_sha256_finish(checksum, digest) != 0) {
            mbedtls_sha256_free(&sha);
            downloadDrop(tls);
            free(io_buf);
            set_error(error, error_size, "Could not finish update checksum", 0);
            return -1;
        }
        mbedtls_sha256_free(&sha);
        downloadRelease(tls, persistent);
        free(io_buf);
        if (out_size)
            *out_size = written;
        if (progress) progress(written, written, progress_arg);
        return 0;

cancelled:
        mbedtls_sha256_free(&sha);
        downloadDrop(tls);
        free(raw);
        free(io_buf);
        return stopped;
    }

    set_error(error, error_size, "Too many HTTPS redirects", 0);
    return -1;
}

int httpsDownloadFdControlled(const char *url, int fd, const char *ca_path,
                              int max_bytes, int *out_size, unsigned char digest[32],
                              HttpsProgressCallback progress, void *progress_arg,
                              HttpsDownloadControl control, char *error, int error_size)
{
    int retry, ret = downloadOnce(url, fd, NULL, ca_path, max_bytes, out_size, digest,
                                  progress, progress_arg, control, error, error_size, &retry);
    /* Retry once only when a reused session failed before any file payload.
     * Partial body failures are returned to the caller; never append a retry. */
    if (ret < 0 && retry)
        ret = downloadOnce(url, fd, NULL, ca_path, max_bytes, out_size, digest,
                            progress, progress_arg, control, error, error_size, &retry);
    if (ret >= 0) {
        https_retryable = 0;
        if (error && error_size > 0) error[0] = 0;
    }
    return ret;
}

int httpsDownloadFd(const char *url, int fd, const char *ca_path,
                    int max_bytes, int *out_size, unsigned char digest[32],
                    HttpsProgressCallback progress, void *progress_arg,
                    char *error, int error_size)
{
    return httpsDownloadFdControlled(url, fd, ca_path, max_bytes, out_size, digest,
                                     progress, progress_arg, NULL, error, error_size);
}

int httpsDownloadMemory(const char *url, void *data, int max_bytes, int *out_size,
                        const char *ca_path, char *error, int error_size)
{
    int retry;
    int ret = downloadOnce(url, -1, data, ca_path, max_bytes, out_size, NULL,
                           NULL, NULL, NULL, error, error_size, &retry);
    if (ret < 0 && retry)
        ret = downloadOnce(url, -1, data, ca_path, max_bytes, out_size, NULL,
                           NULL, NULL, NULL, error, error_size, &retry);
    return ret;
}
