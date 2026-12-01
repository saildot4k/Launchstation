#include "install_tar.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define INPUT_SIZE (128u * 1024)
#define INPUT_ALIGNMENT 64u

typedef struct {
    const InstallArchiveIo *io;
    uint32_t size, offset, expanded;
    z_stream z;
    unsigned char input[INPUT_SIZE + INPUT_ALIGNMENT - 1], output[32768];
    unsigned pos, count;
    int ended;
} Reader;
static int fill(Reader *r)
{
    int ret;
    if (r->ended) return 0;
    if (!r->z.avail_in && r->offset < r->size) {
        /* FileXio can DMA a full, aligned read without copying the ends. */
        uintptr_t address = (uintptr_t)r->input + INPUT_ALIGNMENT - 1;
        unsigned char *input = (unsigned char *)(address & ~(uintptr_t)(INPUT_ALIGNMENT - 1));
        unsigned n = r->size - r->offset;
        if (n > INPUT_SIZE) n = INPUT_SIZE;
        ret = r->io->read(r->io->context, r->offset, input, n);
        if (ret < 0) return ret;
        r->offset += n; r->z.next_in = input; r->z.avail_in = n;
    }
    r->z.next_out = r->output; r->z.avail_out = sizeof(r->output);
    ret = inflate(&r->z, Z_NO_FLUSH);
    r->pos = 0; r->count = sizeof(r->output) - r->z.avail_out;
    if (r->count > 2048u * 1024 * 1024 - r->expanded) return -EFBIG;
    r->expanded += r->count;
    if (ret == Z_STREAM_END) {
        if (!r->z.avail_in && r->offset == r->size) r->ended = 1;
        /* Reset the member state without discarding any buffered input. */
        else if (inflateReset(&r->z) != Z_OK) return -EIO;
    } else if (ret != Z_OK) return ret == Z_MEM_ERROR ? -ENOMEM : -EINVAL;
    return r->count || !r->ended;
}
static int take(Reader *r, void *data, unsigned size)
{
    unsigned char *p = data;
    while (size) {
        unsigned n;
        int ret;
        if (r->pos == r->count) {
            ret = fill(r);
            if (ret <= 0) return ret < 0 ? ret : -EINVAL;
        }
        n = r->count - r->pos; if (n > size) n = size;
        if (p) { memcpy(p, r->output + r->pos, n); p += n; }
        r->pos += n; size -= n;
    }
    return 0;
}
static int number(const unsigned char *p, unsigned n, uint32_t *value)
{
    uint64_t v = 0;
    unsigned i = 0;
    if (p[0] & 0x80) {
        if (p[0] != 0x80) return -EINVAL; /* positive base-256 only */
        for (i = 1; i < n; i++) { v = (v << 8) | p[i]; if (v > UINT32_MAX) return -EOVERFLOW; }
    } else {
        while (i < n && p[i] == ' ') i++;
        for (; i < n && p[i] >= '0' && p[i] <= '7'; i++) {
            v = (v << 3) + p[i] - '0'; if (v > UINT32_MAX) return -EOVERFLOW;
        }
        for (; i < n; i++) if (p[i] && p[i] != ' ') return -EINVAL;
    }
    *value = (uint32_t)v; return 0;
}
static int field(char *out, const unsigned char *in, unsigned n)
{
    unsigned len = 0;
    while (len < n && in[len]) len++;
    if (len >= INSTALL_TAR_PATH) return -ENAMETOOLONG;
    memcpy(out, in, len); out[len] = 0; return 0;
}
static int path(char *name)
{
    char *p = name, *part;
    unsigned n;
    while (p[0] == '.' && p[1] == '/') p += 2;
    if (!strcmp(p, ".")) p++;
    if (*p == '/') return -EINVAL;
    memmove(name, p, strlen(p) + 1);
    n = strlen(name); while (n && name[n - 1] == '/') name[--n] = 0;
    p = name;
    while (*p) {
        part = p;
        while (*p && *p != '/') { if ((unsigned char)*p < 32 || *p == '\\') return -EINVAL; p++; }
        n = p - part;
        if (!n || n > 255 || (n == 1 && part[0] == '.') || (n == 2 && part[0] == '.' && part[1] == '.')) return -EINVAL;
        if (*p) p++;
    }
    return 0;
}
static int decimal(const char *s, unsigned n, uint32_t *out, int timestamp)
{
    uint64_t value = 0;
    unsigned i = 0, first;
    int negative;
    if (!n) return -EINVAL;
    negative = timestamp && s[0] == '-';
    first = i = negative;
    while (i < n && s[i] >= '0' && s[i] <= '9') {
        value = value * 10 + s[i++] - '0';
        if (value > UINT32_MAX) return -EOVERFLOW;
    }
    if (i == first) return -EINVAL;
    if (timestamp && i < n && s[i] == '.') {
        int fraction = 0;
        first = ++i;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            fraction |= s[i++] != '0';
        }
        if (i == first) return -EINVAL;
        /* ext2 stores whole seconds. Floor negative fractional times. */
        if (negative && fraction) value++;
    }
    if (i != n) return -EINVAL;
    if (negative && value > (uint64_t)INT32_MAX + 1) return -EOVERFLOW;
    *out = negative ? 0u - (uint32_t)value : (uint32_t)value;
    return 0;
}
enum { PAX_UID, PAX_GID, PAX_MTIME, PAX_METADATA_FIELDS };
typedef struct {
    uint32_t value[PAX_METADATA_FIELDS];
    unsigned present;
} PaxMetadata;

static int pax(InstallTarEntry *e, PaxMetadata *global, const char *text, unsigned size)
{
    unsigned at = 0;
    while (at < size) {
        uint32_t len = 0;
        unsigned k = at, start, eq, end;
        while (k < size && text[k] >= '0' && text[k] <= '9') {
            if (len > 8192) return -EINVAL;
            len = len * 10 + text[k++] - '0';
        }
        if (k == at || k >= size || text[k++] != ' ' || len < k - at + 3 || len > size - at) return -EINVAL;
        start = k; end = at + len - 1;
        if (text[end] != '\n') return -EINVAL;
        for (eq = start; eq < end && text[eq] != '='; eq++);
        if (eq == end) return -EINVAL;
#define KEY(s) (eq - start == sizeof(s) - 1 && !memcmp(text + start, s, sizeof(s) - 1))
        if (KEY("path") || KEY("linkpath")) {
            if (global || end - eq - 1 >= INSTALL_TAR_PATH || memchr(text + eq + 1, 0, end - eq - 1)) return -EINVAL;
            char *dst = KEY("path") ? e->name : e->link;
            memcpy(dst, text + eq + 1, end - eq - 1); dst[end - eq - 1] = 0;
        } else if (KEY("size")) {
            if (global || decimal(text + eq + 1, end - eq - 1, &e->size, 0) < 0) return -EINVAL;
        } else if (KEY("uid") || KEY("gid") || KEY("mtime")) {
            unsigned field = KEY("uid") ? PAX_UID : KEY("gid") ? PAX_GID : PAX_MTIME;
            unsigned length = end - eq - 1;
            uint32_t value = 0;
            if (length) {
                int ret = decimal(text + eq + 1, length, &value, field == PAX_MTIME);
                if (ret < 0) return ret;
            }
            if (global) {
                global->value[field] = value;
                if (length) global->present |= 1u << field;
                else global->present &= ~(1u << field);
            } else if (field == PAX_UID) e->uid = value;
            else if (field == PAX_GID) e->gid = value;
            else e->mtime = value;
        } else if ((eq - start >= 10 && !memcmp(text + start, "GNU.sparse", 10)) || KEY("SCHILY.filetype")) return -ENOTSUP;
#undef KEY
        at += len;
    }
    return 0;
}
int installTarGzip(const InstallArchiveIo *io, uint32_t bytes, const InstallTarSink *sink)
{
    Reader *r;
    InstallTarEntry *e;
    unsigned char header[512], buffer[32768];
    char *extra, longname[INSTALL_TAR_PATH] = "", longlink[INSTALL_TAR_PATH] = "";
    PaxMetadata global = {0};
    unsigned paxsize = 0, entries = 0;
    int ret = -EINVAL, initialized = 0;
    if (!io || !io->read || !sink || !sink->begin || !sink->data || !sink->end || !bytes || bytes > INSTALL_TAR_MAX_COMPRESSED) return -EINVAL;
    r = calloc(1, sizeof(*r)); e = calloc(1, sizeof(*e)); extra = malloc(8193);
    if (!r || !e || !extra) { ret = -ENOMEM; goto done; }
    r->io = io; r->size = bytes;
    ret = inflateInit2(&r->z, 15 + 16);
    if (ret != Z_OK) { ret = ret == Z_MEM_ERROR ? -ENOMEM : -EIO; goto done; }
    initialized = 1;
    for (;;) {
        uint32_t checksum, sum = 0, remaining;
        unsigned padding;
        int zero = 1;
        ret = take(r, header, 512); if (ret < 0) goto done;
        for (unsigned i = 0; i < 512; i++) if (header[i]) { zero = 0; break; }
        if (zero) {
            ret = take(r, header, 512); if (ret < 0) goto done;
            for (unsigned i = 0; i < 512; i++) if (header[i]) { ret = -EINVAL; goto done; }
            if (paxsize || *longname || *longlink) { ret = -EINVAL; goto done; }
            for (;;) {
                while (r->pos < r->count) if (r->output[r->pos++]) { ret = -EINVAL; goto done; }
                ret = fill(r); if (ret <= 0) goto done;
            }
        }
        if (++entries > 150000 || number(header + 148, 8, &checksum) < 0) { ret = -EINVAL; goto done; }
        for (unsigned i = 0; i < 512; i++) sum += i >= 148 && i < 156 ? ' ' : header[i];
        if (checksum != sum) { ret = -EINVAL; goto done; }
        memset(e, 0, sizeof(*e));
        field(e->name, header, 100); field(e->link, header + 157, 100);
        e->type = header[156] ? header[156] : '0';
        if (number(header + 100, 8, &e->mode) < 0 || number(header + 108, 8, &e->uid) < 0 ||
            number(header + 116, 8, &e->gid) < 0 || number(header + 124, 12, &e->size) < 0 ||
            number(header + 136, 12, &e->mtime) < 0 || number(header + 329, 8, &e->major) < 0 ||
            number(header + 337, 8, &e->minor) < 0) { ret = -EINVAL; goto done; }
        if (!memcmp(header + 257, "ustar\0", 6) && header[345]) {
            char prefix[156]; unsigned n = 0;
            while (n < 155 && header[345 + n]) { prefix[n] = header[345 + n]; n++; } prefix[n] = 0;
            memmove(e->name + n + 1, e->name, strlen(e->name) + 1); memcpy(e->name, prefix, n); e->name[n] = '/';
        }
        if (e->type == 'L' || e->type == 'K' || e->type == 'x' || e->type == 'g') {
            char *dst = e->type == 'L' ? longname : longlink;
            unsigned limit = e->type == 'L' || e->type == 'K' ? INSTALL_TAR_PATH - 1 : 8192;
            if (!e->size || e->size > limit || ((e->type == 'x' || e->type == 'g') && paxsize)) { ret = -EINVAL; goto done; }
            ret = take(r, buffer, e->size); if (ret < 0) goto done;
            buffer[e->size] = 0;
            if (e->type == 'x') { memcpy(extra, buffer, e->size + 1); paxsize = e->size; }
            else if (e->type == 'g') { ret = pax(NULL, &global, (char *)buffer, e->size); if (ret < 0) goto done; }
            else {
                unsigned n = strlen((char *)buffer);
                if (n + 1 < e->size || n >= INSTALL_TAR_PATH) { ret = -EINVAL; goto done; }
                memcpy(dst, buffer, n + 1);
            }
            ret = take(r, NULL, (512 - e->size % 512) % 512); if (ret < 0) goto done;
            continue;
        }
        if (*longname) { strcpy(e->name, longname); *longname = 0; }
        if (*longlink) { strcpy(e->link, longlink); *longlink = 0; }
        if (global.present & (1u << PAX_UID)) e->uid = global.value[PAX_UID];
        if (global.present & (1u << PAX_GID)) e->gid = global.value[PAX_GID];
        if (global.present & (1u << PAX_MTIME)) e->mtime = global.value[PAX_MTIME];
        if (paxsize) { ret = pax(e, NULL, extra, paxsize); paxsize = 0; if (ret < 0) goto done; }
        if (path(e->name) < 0 || (e->type == '1' && path(e->link) < 0) ||
            !strchr("0123456", e->type) || (e->type != '0' && e->size) || e->size > 256u * 1024 * 1024) { ret = -EINVAL; goto done; }
        ret = sink->begin(sink->context, e); if (ret < 0) goto done;
        remaining = e->size; padding = (512 - e->size % 512) % 512;
        while (remaining) {
            unsigned n = remaining > sizeof(buffer) ? sizeof(buffer) : remaining;
            ret = take(r, buffer, n); if (ret < 0) goto done;
            ret = sink->data(sink->context, buffer, n); if (ret < 0) goto done;
            remaining -= n;
        }
        ret = sink->end(sink->context); if (ret < 0) goto done;
        ret = take(r, NULL, padding); if (ret < 0) goto done;
    }
done:
    if (initialized) inflateEnd(&r->z);
    free(extra); free(e); free(r); return ret;
}
