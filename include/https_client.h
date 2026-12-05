#ifndef WLE_HTTPS_CLIENT_H
#define WLE_HTTPS_CLIENT_H

#include <stddef.h>

/* The upstream installer script used for language discovery exceeds 64 KiB. */
#define HTTPS_BODY_MAX (128 * 1024)
#define HTTPS_LOCATION_MAX 2048

typedef struct {
    int status;
    char *body;
    int body_len;
    char location[HTTPS_LOCATION_MAX];
} HttpsResponse;

/* Serialized transport observer, called on the request's thread. Set/clear
 * only between requests; observers must not draw or re-enter HTTPS. */
typedef void (*HttpsStatusCallback)(const char *status, void *arg);
void httpsSetStatusCallback(HttpsStatusCallback callback, void *arg);
/* Optional installer diagnostics; never emits headers, credentials or bodies. */
void httpsSetTraceCallback(HttpsStatusCallback callback, void *arg);
/* Load the explicit PEM path, or the embedded CA bundle when path is empty.
 * Caller frees the returned buffer. The size excludes the trailing NUL. */
unsigned char *httpsLoadCaBundle(const char *path, unsigned *size);
/* Serialized, scoped CA snapshot for requests across an IOP/storage reset.
 * Caller owns the bytes until cleared with (NULL, 0), between requests. */
void httpsSetCaBundle(const unsigned char *data, unsigned size);
/* Serialized installer download scope. Reuses one same-host TLS session;
 * end the scope before resetting the IOP or leaving the worker. */
void httpsDownloadBatchBegin(void);
void httpsDownloadBatchEnd(void);
/* Inspect immediately after a failed serialized download, before another
 * HTTPS operation. Only transport interruptions/temporary server errors qualify;
 * certificate, framing, size and storage failures do not. */
int httpsFailureRetryable(void);

/* Download progress runs on the caller's thread after bytes are written.
 * A zero total means the server has not supplied a body length. */
typedef void (*HttpsProgressCallback)(int done, int total, void *arg);
/* Optional safe point on the caller's thread. A negative result stops the
 * download and is returned to the caller after the connection is closed. */
typedef int (*HttpsDownloadControl)(void *arg);

void httpsResponseFree(HttpsResponse *response);
int httpsRequest(const char *method, const char *host, const char *path,
                 const char *headers, const void *body, int body_len,
                 const char *ca_path, HttpsResponse *response,
                 char *error, int error_size);

/* Stream an HTTPS response body directly to an already-open file descriptor.
 * Follows HTTPS redirects, enforces max_bytes and returns the SHA-256 of the
 * exact bytes written when digest is non-NULL. A NULL digest skips hashing.
 * HTTP 404 returns -ENOENT, allowing asset lookup to distinguish missing
 * artwork from a transport/TLS failure. */
int httpsDownloadFd(const char *url, int fd, const char *ca_path,
                    int max_bytes, int *out_size,
                    unsigned char digest[32],
                    HttpsProgressCallback progress, void *progress_arg,
                    char *error, int error_size);
int httpsDownloadFdControlled(const char *url, int fd, const char *ca_path,
                              int max_bytes, int *out_size, unsigned char digest[32],
                              HttpsProgressCallback progress, void *progress_arg,
                              HttpsDownloadControl control, char *error, int error_size);

/* Download into a caller-owned buffer of max_bytes bytes. */
int httpsDownloadMemory(const char *url, void *data, int max_bytes, int *out_size,
                        const char *ca_path, char *error, int error_size);

#endif
