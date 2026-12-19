"""Exercise updater HTTPS framing/redirects after removing the Drive transport.

Compile the production request and streaming functions with deterministic TLS
and storage peers. Actual certificates and console RPCs need hardware testing.
"""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
http = (root / 'src/https_client.c').read_text()
header = (root / 'include/https_client.h').read_text()
build = (root / 'scripts/build_https_tls.sh').read_text()
profile = (root / 'include/https_mbedtls_config.h').read_text()


def function(signature, source=http):
    start = source.index(signature)
    # Ignore braces inside strings, character literals and comments.
    tokens = re.finditer(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*|[{}]',
                         source[start:], re.S)
    depth = 0
    for token in tokens:
        if token.group() == '{':
            depth += 1
        elif token.group() == '}':
            depth -= 1
            if depth == 0:
                return source[start:start + token.end()] + '\n'
    raise AssertionError('Unclosed function: ' + signature)


# Retain the verified updater's TLS, timeout and PS2 portability boundaries.
for token in ('MBEDTLS_SSL_VERIFY_REQUIRED', 'mbedtls_ssl_set_hostname',
              'mbedtls_ssl_get_verify_result', 'MBEDTLS_X509_BADCERT_EXPIRED',
              'MBEDTLS_X509_BADCERT_FUTURE', 'verify the PS2 date and time',
              'mbedtls_x509_crt_verify_info', 'HTTPS CA bundle is required',
              'len > 256 * 1024', '#define HTTPS_IO_TIMEOUT_MS 15000',
              'ps2ipc_ioctl(*sock, HTTPS_FIONBIO, &nonblock)',
              'HttpsEntropyMaterial', 'sceCdReadClock', 'https_entropy_network_ticks',
              'never present it to TLS as the sole source'):
    assert token in http, token
assert http.index('ps2_tcp_connect(&tls->sock, host)') < http.index('mbedtls_ctr_drbg_seed')
for token in ('#undef MBEDTLS_NET_C', '#define MBEDTLS_NO_PLATFORM_ENTROPY',
              '#define MBEDTLS_ENTROPY_HARDWARE_ALT'):
    assert token in profile, token
assert 'include/https_mbedtls_config.h' in build
assert '-ffunction-sections -fdata-sections' in build

# Removed feature must have no live callers, settings, endpoints or build inputs.
for folder in ('src', 'include', 'scripts', '.github/workflows'):
    for path in (root / folder).rglob('*'):
        if path.is_file() and path.suffix in ('.c', '.h', '.sh', '.py', '.yml'):
            source = path.read_text(errors='replace')
            for token in ('cloudGoogle', 'cloudHttp', 'WLE_NATIVE_CLOUD',
                          'igr_cloud_sync', 'Dash_IGRCloudSync', 'S_GOOGLE_ACCOUNT',
                          'WLE_GOOGLE_CLIENT', 'WLE-CLOUD.TOK', 'www.googleapis.com'):
                assert token not in source, (path, token)
assert 'src/https_client.c' in (root / 'ps2.yaml').read_text()
assert 'WLE_NATIVE_HTTPS' in (root / 'ps2.yaml').read_text()
assert not (root / 'src/cloud_google.c').exists()
assert not (root / 'src/qrcodegen.c').exists()

c = r'''
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <ctype.h>
#include <limits.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#define MAX_PATH 1024
#define HTTPS_HEADER_MAX 12288
#define HTTPS_IO 16384
#define MBEDTLS_ERR_SSL_WANT_READ -10
#define MBEDTLS_ERR_SSL_WANT_WRITE -11
#define MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY -12
#define MBEDTLS_ERR_SSL_CONN_EOF -13
#define MBEDTLS_ERR_SSL_TIMEOUT -14
typedef struct { int ssl, waiting; } HttpsTls;
static const unsigned char *https_ca_bundle;
static unsigned https_ca_size;
/* Capture exact hash input rather than substituting a crypto library in CI. */
typedef struct { unsigned char bytes[131072]; size_t len; } mbedtls_sha256_context;
static int hash_starts, hash_updates, hash_finishes;
static void mbedtls_sha256_init(mbedtls_sha256_context *s) { memset(s,0,sizeof(*s)); }
static int mbedtls_sha256_starts(mbedtls_sha256_context *s,int n) {(void)s;assert(!n);hash_starts++;return 0;}
static int mbedtls_sha256_update(mbedtls_sha256_context *s,const unsigned char *p,size_t n) {
    hash_updates++;assert(s->len+n<=sizeof(s->bytes));memcpy(s->bytes+s->len,p,n);s->len+=n;return 0;
}
static int mbedtls_sha256_finish(mbedtls_sha256_context *s,unsigned char *out) {
    hash_finishes++;memset(out,0,32);memcpy(out,s->bytes,s->len<32?s->len:32);return 0;
}
static void mbedtls_sha256_free(mbedtls_sha256_context *s) {(void)s;}
static const char *replies[8];
static char requests[8][4096], hosts[8][256], output[131072];
static int connections, closed, reply_at, read_step, output_at, write_step, reply_number, request_number;
static int want_read, timeout, fail_write, fail_read, fail_send, fail_after;
static int progress_calls,progress_done,progress_total;
static int ui_calls,ui_done,ui_total,download_closes,download_removes,fail_close;
static void set_error(char *e,int cap,const char *s,int r) {
    (void)r;if(e && cap>0)snprintf(e,cap,"%s",s);
}
static int tls_open(HttpsTls *tls,const char *host,const char *ca,char *e,int n) {
    (void)e;(void)n;assert(ca && !strcmp(ca,"LAUNCHSTATION-CA.PEM"));
    assert(connections<8);snprintf(hosts[connections],256,"%s",host);
    tls->ssl=connections++;reply_at=0;return 0;
}
static void tls_free(HttpsTls *tls) {(void)tls;closed++;}
static int ssl_write_all(HttpsTls *tls,const void *p,int n,char *e,int cap) {
    (void)e;(void)cap;assert(n>0 && n<4096);
    if(fail_send){fail_send=0;return -1;}
    (void)tls;reply_number=request_number++;reply_at=0;assert(reply_number<8);
    memcpy(requests[reply_number],p,n);requests[reply_number][n]=0;return 0;
}
static int wait_tls_io(HttpsTls *tls,int r) {(void)tls;(void)r;return timeout?-1:0;}
static int mbedtls_ssl_read(int *ssl,unsigned char *p,size_t n) {
    size_t left;
    if(fail_read){fail_read=0;return -29056;}
    if(fail_after&&reply_at>=fail_after)return -29056;
    if(want_read){want_read=0;return MBEDTLS_ERR_SSL_WANT_READ;}
    (void)ssl;assert(replies[reply_number]);left=strlen(replies[reply_number])-reply_at;
    if(n>left)n=left;
    if(read_step && n>(size_t)read_step)n=read_step;
    memcpy(p,replies[reply_number]+reply_at,n);reply_at+=(int)n;return (int)n;
}
static int genLseek(int fd,int offset,int whence) {
    assert(fd==5 && offset==0 && whence==SEEK_SET);output_at=0;return 0;
}
static int genWrite(int fd,void *p,int n) {
    assert(fd==5 && n>0);
    if(fail_write)return -1;
    if(write_step && n>write_step)n=write_step;
    assert(output_at+n<(int)sizeof(output));
    memcpy(output+output_at,p,n);output_at+=n;output[output_at]=0;return n;
}
static void reset(void) {
    memset(replies,0,sizeof(replies));memset(requests,0,sizeof(requests));
    memset(hosts,0,sizeof(hosts));memset(output,0,sizeof(output));
    connections=closed=reply_at=read_step=output_at=write_step=reply_number=request_number=0;
    want_read=timeout=fail_write=fail_read=fail_send=fail_after=0;
    progress_calls=progress_done=progress_total=0;
    ui_calls=ui_done=ui_total=download_closes=download_removes=fail_close=0;
}
'''
c += header
c += http[http.index('static HttpsStatusCallback https_status_callback;'):
          http.index('mbedtls_ms_time_t mbedtls_ms_time(')]
# These are the real production functions, including shared JSON responses.
for signature in ('static int header_value(', 'static int decode_chunked(',
                  'static int read_response(', 'void httpsResponseFree(',
                  'static int request_open(', 'int httpsRequest(',
                  'static int split_https_url('):
    c += function(signature)
c += http[http.index('typedef struct {\n    char line[40];'):
          http.index('static int download_write(')]
c += http[http.index('/* Only a scoped download batch'):http.index('static int downloadOnce(')]
for signature in ('static int download_write(', 'static int download_chunked_consume(',
                  'static int downloadOnce(', 'int httpsDownloadFdControlled(', 'int httpsDownloadFd(',
                  'int httpsDownloadMemory('):
    c += function(signature)
c += r'''
#define FIO_O_WRONLY 1
#define FIO_O_CREAT 2
#define FIO_O_TRUNC 4
#define SELF_UPDATE_ASSET "APP_LAUNCHSTATION.psu"
static int genOpen(const char *path,int flags) { assert(path && flags==7);return 5; }
static int genClose(int fd) { assert(fd==5);download_closes++;return fail_close?-1:0; }
static int genRemove(const char *path) { assert(path);download_removes++;return 0; }
static int DashFileProgress(const char *action,const char *name,unsigned long long remaining,unsigned long long total) {
    assert(!strcmp(action,"Downloading update") && !strcmp(name,SELF_UPDATE_ASSET));
    assert(total>0 && remaining<=total);ui_calls++;ui_done=total-remaining;ui_total=total;return 1;
}
static void DashStorageProbeStatus(const char *status) { assert(status && *status); }
'''
updater = (root / 'src/self_update.c').read_text()
c += function('static void updateDownloadProgress(', updater)
c += function('static int download_file(', updater)
c += r'''
static void observe_download(int done,int total,void *arg) {
    assert(arg==&progress_calls && done>=progress_done && done<=output_at);
    assert(total>=0 && (!total || done<=total));
    progress_calls++;progress_done=done;progress_total=total;
}
static int download(int limit,int *size,unsigned char *hash,char *error) {
    progress_calls=progress_done=progress_total=0;
    return httpsDownloadFd("https://github.com/release",5,"LAUNCHSTATION-CA.PEM",
                           limit,size,hash,observe_download,&progress_calls,error,256);
}
static int cancel_download(void *arg) {
    int *remaining=arg;
    return --*remaining ? 0 : -ECANCELED;
}
static int status_updates;
static void observe_status(const char *text,void *arg) {
    assert(arg==&status_updates && text && *text);status_updates++;
}
int main(void) {
    int size, i;
    unsigned char hash[32];
    char error[256];
    HttpsResponse response;
    reset();replies[0]="HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}";
    httpsSetStatusCallback(observe_status,&status_updates);
    read_step=1;want_read=1;
    assert(!httpsRequest("GET","api.github.com","/latest",NULL,NULL,0,
                         "LAUNCHSTATION-CA.PEM",&response,error,sizeof(error)));
    assert(response.status==200 && response.body_len==2 && !strcmp(response.body,"{}"));
    assert(strstr(requests[0],"GET /latest HTTP/1.1"));
    assert(strstr(requests[0],"User-Agent: Launchstation/HTTPS"));
    httpsResponseFree(&response);assert(!response.body && !response.body_len);
    assert(connections==1 && closed==1 && status_updates==2);
    httpsSetStatusCallback(NULL,NULL);httpsStatus("ignored");assert(status_updates==2);

    /* A record MAC error must release the session before a fresh check. */
    for(i=0;i<3;i++) {
        reset();replies[0]=replies[1]="HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}";
        fail_read=1;
        assert(httpsRequest("GET","api.github.com","/latest",NULL,NULL,0,
                            "LAUNCHSTATION-CA.PEM",&response,error,sizeof(error))<0);
        assert(strstr(error,"HTTPS read") && !response.body && closed==1);
        assert(!httpsRequest("GET","api.github.com","/latest",NULL,NULL,0,
                             "LAUNCHSTATION-CA.PEM",&response,error,sizeof(error)));
        assert(response.status==200 && !strcmp(response.body,"{}") && closed==2);
        httpsResponseFree(&response);
    }


    /* Same-host files reuse the live TLS object, including full chunk trailers. */
    reset();httpsDownloadBatchBegin();
    replies[0]="HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nABC";
    replies[1]="HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nDEF\r\n0\r\nDigest: ignored\r\nX-Test: ok\r\n\r\n";
    replies[2]="HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
    read_step=1;
    assert(!download(100,&size,NULL,error)&&size==3&&!strcmp(output,"ABC"));
    assert(!download(100,&size,NULL,error)&&size==3&&!strcmp(output,"DEF"));
    assert(!download(100,&size,NULL,error)&&size==0&&!output_at);
    assert(connections==1&&!closed&&request_number==3);
    assert(strstr(requests[0],"Connection: keep-alive"));
    httpsDownloadBatchEnd();assert(closed==1);
    /* Artwork uses a bounded buffer and never writes to a temporary file. */
    reset();httpsDownloadBatchBegin();
    replies[0]="HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nABC";
    replies[1]="HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nDEF\r\n0\r\n\r\n";
    unsigned char asset[4] = {0, 0, 0, 123};
    read_step=1;
    assert(!httpsDownloadMemory("https://github.com/a",asset,3,&size,"LAUNCHSTATION-CA.PEM",error,sizeof(error)));
    assert(size==3&&!memcmp(asset,"ABC",3)&&asset[3]==123);
    assert(!httpsDownloadMemory("https://github.com/b",asset,3,&size,"LAUNCHSTATION-CA.PEM",error,sizeof(error)));
    assert(size==3&&!memcmp(asset,"DEF",3)&&asset[3]==123&&!output_at&&connections==1);
    httpsDownloadBatchEnd();assert(closed==1);
    reset();replies[0]="HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nABCD";
    assert(httpsDownloadMemory("https://github.com/a",asset,3,&size,"LAUNCHSTATION-CA.PEM",error,sizeof(error))<0);
    assert(!size&&asset[3]==123&&!output_at);
    /* Cached peer closes before the next headers: one bounded, fresh GET. */
    reset();httpsDownloadBatchBegin();
    replies[0]="HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nABC";
    replies[1]="";replies[2]="HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nXYZ";
    assert(!download(100,&size,NULL,error));
    assert(!download(100,&size,NULL,error)&&size==3&&!strcmp(output,"XYZ")&&!error[0]);
    assert(connections==2&&closed==1&&request_number==3);httpsDownloadBatchEnd();assert(closed==2);
    /* An explicit close, HTTP/1.0 or a new origin requires a fresh session. */
    for(int kind=0;kind<3;kind++){
        reset();httpsDownloadBatchBegin();
        replies[0]=kind==0?"HTTP/1.1 200 OK\r\nConnection: keep-alive, CLOSE\r\nContent-Length: 3\r\n\r\nABC":
                   kind==1?"HTTP/1.0 200 OK\r\nContent-Length: 3\r\n\r\nABC":
                           "HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nABC";
        replies[1]="HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nDEF";
        assert(!download(100,&size,NULL,error));
        assert(!httpsDownloadFd(kind==2?"https://other.example/file":"https://github.com/release",5,
                "LAUNCHSTATION-CA.PEM",100,&size,NULL,NULL,NULL,error,sizeof(error)));
        assert(connections==2&&closed==1);httpsDownloadBatchEnd();assert(closed==2);
    }

    /* Trust snapshot changes also invalidate the previously authenticated socket. */
    reset();httpsDownloadBatchBegin();
    replies[0]=replies[1]="HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nABC";
    assert(!download(100,&size,NULL,error));https_ca_bundle=(const unsigned char*)"CA";https_ca_size=2;
    assert(!download(100,&size,NULL,error)&&connections==2&&closed==1);
    httpsDownloadBatchEnd();https_ca_bundle=NULL;https_ca_size=0;
    /* Server can close either while sending the request or receiving its headers. */
    reset();httpsDownloadBatchBegin();
    replies[0]=replies[1]="HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nABC";
    assert(!download(100,&size,NULL,error));fail_send=1;
    assert(!download(100,&size,NULL,error)&&connections==2&&closed==1);httpsDownloadBatchEnd();
    /* A failed fresh retry terminates instead of looping indefinitely. */
    reset();httpsDownloadBatchBegin();
    replies[0]="HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nABC";replies[1]=replies[2]="";
    assert(!download(100,&size,NULL,error));
    assert(download(100,&size,NULL,error)<0&&connections==2&&closed==2&&request_number==3);
    httpsDownloadBatchEnd();assert(closed==2);
    /* A mid-body failure preserves the partial file and never appends a retry. */
    reset();httpsDownloadBatchBegin();
    replies[0]="HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nABC";
    char *interrupted=malloc(33000);assert(interrupted);
    int header=sprintf(interrupted,"HTTP/1.1 200 OK\r\nContent-Length: 32769\r\n\r\n");
    memset(interrupted+header,'Z',32769);interrupted[header+32769]=0;replies[1]=interrupted;
    assert(!download(100,&size,NULL,error));read_step=1024;fail_after=20000;
    assert(download(32769,&size,NULL,error)<0&&output_at>0&&size==0&&connections==1&&closed==1&&request_number==2);
    httpsDownloadBatchEnd();free(interrupted);
    /* A malformed or incomplete trailer cannot leave a reusable connection. */
    reset();httpsDownloadBatchBegin();
    replies[0]="HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nABC\r\n0\r\nX-Test: truncated";
    assert(download(100,&size,NULL,error)<0&&closed==1);httpsDownloadBatchEnd();assert(closed==1);
    reset();replies[0]="HTTP/1.1 302 Found\r\nLocation: https://objects.githubusercontent.com/pkg\r\n\r\n";
    replies[1]="HTTP/1.1 307 Temporary Redirect\r\nLocation: /final\r\n\r\n";
    replies[2]="HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nABCDEF";
    read_step=3;write_step=2;
    assert(!download(100,&size,hash,error));assert(size==6);
    assert(!strcmp(output,"ABCDEF") && !memcmp(hash,"ABCDEF",6));
    assert(connections==3 && closed==3);
    assert(progress_calls>3 && progress_done==6 && progress_total==6);
    assert(!strcmp(hosts[1],"objects.githubusercontent.com"));
    assert(strstr(requests[2],"GET /final HTTP/1.1"));
    for(i=0;i<connections;i++)assert(!strstr(requests[i],"Authorization:"));

    reset();replies[0]="HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3;x=1\r\nABC\r\n3\r\nDEF\r\n0\r\n\r\n";
    read_step=1;write_step=2;
    assert(!download(6,&size,hash,error));
    assert(size==6 && !strcmp(output,"ABCDEF") && !memcmp(hash,"ABCDEF",6));
    assert(progress_calls>3 && progress_done==6 && progress_total==6);

    /* Installer callers request no digest: raw and chunked bodies must
     * stream to disk without starting, updating or finishing SHA-256. */
    for(int chunked=0;chunked<2;chunked++) {
        int starts=hash_starts,updates=hash_updates,finishes=hash_finishes;
        reset();replies[0]=chunked?
            "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n6\r\nABCDEF\r\n0\r\n\r\n":
            "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nABCDEF";
        read_step=1;write_step=2;
        assert(!download(6,&size,NULL,error)&&size==6&&!strcmp(output,"ABCDEF"));
        assert(hash_starts==starts&&hash_updates==updates&&hash_finishes==finishes);
    }
    assert(hash_starts>0&&hash_updates>0&&hash_finishes>0); /* Digest callers still hash. */

    /* Exercise the entire downloader across several output batches, with
     * TLS input and pending output alive together in the shared allocation. */
    for(int chunked=0;chunked<2;chunked++)for(int step=0;step<3;step++) {
        const int length=65537;
        const int fragments[]={1,1378,16384};
        char *payload=malloc(length+1),*wire=malloc(length*2+256),*at=wire;
        assert(payload&&wire);
        for(int j=0;j<length;j++)payload[j]='A'+(j*7+j/11)%26;
        payload[length]=0;
        if(chunked) {
            at+=sprintf(at,"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n");
            for(int j=0;j<length;) {
                int n=length-j;if(n>4093)n=4093;
                at+=sprintf(at,"%x\r\n",n);memcpy(at,payload+j,n);at+=n;
                memcpy(at,"\r\n",2);at+=2;j+=n;
            }
            memcpy(at,"0\r\n\r\n",5);at+=5;*at=0;
        } else {
            at+=sprintf(at,"HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n",length);
            memcpy(at,payload,length+1);
        }
        reset();replies[0]=wire;read_step=fragments[step];
        if(step==1)write_step=97;
        assert(!download(length,&size,hash,error));
        assert(size==length && output_at==length && !memcmp(output,payload,length));
        assert(!memcmp(hash,payload,32) && progress_done==length && progress_total==length);
        assert(connections==1 && closed==1);
        free(wire);free(payload);
    }

    reset();replies[0]="HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nABC";
    assert(download(100,&size,hash,error)<0 && size==0);
    assert(strstr(error,"Truncated HTTPS download") && closed==1 && httpsFailureRetryable());
    assert(progress_done==0 && progress_total==6); /* Incomplete buffered bytes are not committed. */
    reset();replies[0]="HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nABCDEF";
    assert(download(5,&size,hash,error)<0 && !output_at);
    assert(strstr(error,"size limit") && closed==1 && !httpsFailureRetryable());
    reset();replies[0]="HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nAB";
    assert(download(100,&size,hash,error)<0 && size==0);
    assert(strstr(error,"Truncated chunked HTTPS download") && httpsFailureRetryable());
    reset();replies[0]="HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nABCDEF";fail_write=1;
    assert(download(100,&size,hash,error)<0 && size==0 && closed==1);
    assert(strstr(error,"Could not write downloaded update") && !httpsFailureRetryable());

    reset();replies[0]="HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nABCDEF";read_step=1;
    int cancel_in=3;
    assert(httpsDownloadFdControlled("https://github.com/release",5,"LAUNCHSTATION-CA.PEM",
                                     100,&size,hash,NULL,&cancel_in,cancel_download,error,256)==-ECANCELED);
    assert(closed==1&&size==0&&!httpsFailureRetryable());

    reset();replies[0]="HTTP/1.1 404 Missing\r\n\r\n";
    assert(download(100,&size,hash,error)==-ENOENT && strstr(error,"HTTP 404") && !httpsFailureRetryable());
    reset();replies[0]="HTTP/1.1 302 Found\r\nLocation: http://example.com/insecure\r\n\r\n";
    assert(download(100,&size,hash,error)<0 && connections==1);
    assert(strstr(error,"Unsupported HTTPS redirect"));
    reset();for(i=0;i<6;i++)replies[i]="HTTP/1.1 302 Found\r\nLocation: /loop\r\n\r\n";
    assert(download(100,&size,hash,error)<0 && connections==6 && closed==6);
    assert(strstr(error,"Too many HTTPS redirects"));
    reset();want_read=timeout=1;
    assert(download(100,&size,hash,error)<0 && closed==1);
    assert(strstr(error,"HTTPS download timed out") && httpsFailureRetryable());
    reset();replies[0]="HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nABCDEF";
    read_step=3;write_step=2;
    assert(download_file("https://github.com/release","stage.psu","LAUNCHSTATION-CA.PEM",100,hash,error,256)==6);
    assert(ui_calls>3 && ui_done==6 && ui_total==6 && download_closes==1 && !download_removes);
    for(int fault=0;fault<2;fault++) {
        reset();replies[0]="HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nABCDEF";
        if(fault)fail_close=1;else fail_write=1;
        assert(download_file("https://github.com/release","stage.psu","LAUNCHSTATION-CA.PEM",100,hash,error,256)<0);
        assert(download_closes==1 && download_removes==1);
    }
    const int transient[]={408,502,503,504};
    for(unsigned j=0;j<sizeof(transient)/sizeof(*transient);j++){
        char reply[128];snprintf(reply,sizeof(reply),"HTTP/1.1 %d Temporary\r\n\r\n",transient[j]);
        reset();replies[0]=reply;assert(download(100,&size,NULL,error)<0&&httpsFailureRetryable());
    }
    reset();replies[0]="HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\ninvalid\r\n";
    assert(download(100,&size,NULL,error)<0&&!httpsFailureRetryable());
    reset();replies[0]="HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nABC";
    assert(!download(100,&size,NULL,error)&&!httpsFailureRetryable());
    puts("PASS: updater HTTPS byte progress and real download UI adapter, redirects, chunked streaming, checksums, short writes and failure cleanup");
    return 0;
}
'''
compiler = shutil.which('cc') or shutil.which('gcc')
assert compiler, 'A host C compiler is required'
with tempfile.TemporaryDirectory(prefix='launchstation-https-') as tmp:
    src = Path(tmp) / 'https.c'
    exe = Path(tmp) / 'https'
    src.write_text(c)
    subprocess.run([compiler, '-std=c99', '-Wall', '-Wextra', '-Werror', str(src), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
