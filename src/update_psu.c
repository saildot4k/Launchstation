// Validate and extract files from a verified Launchstation app PSU.
#include "launchelf.h"
#include "self_update.h"

static SelfUpdateProgressCallback update_progress;

void selfUpdateSetProgressCallback(SelfUpdateProgressCallback callback)
{
    update_progress = callback;
}

static unsigned int psu32(const unsigned char *p)
{
    return p[0] | ((unsigned int)p[1] << 8) | ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}

static int read_exact(int fd, unsigned char *buf, int size)
{
    while (size > 0) {
        int n = genRead(fd, buf, size);
        if (n <= 0 || n > size)
            return 0;
        buf += n;
        size -= n;
    }
    return 1;
}

static int record_is(const unsigned char *record, unsigned int mode, const char *name)
{
    return (record[0] | ((unsigned int)record[1] << 8)) == mode &&
           memchr(record + 64, 0, 448) != NULL && !strcmp((const char *)record + 64, name);
}

/* Directory counts include "." and "..". Only the variant ELF and
 * title.cfg are mandatory. The legacy CA is recognized but never installed. */
enum {
    PSU_ELF, PSU_TITLE, PSU_LEGACY_CA, PSU_BGM, PSU_APPINFO,
    PSU_ICON_SYS, PSU_LIST_ICON, PSU_COPY_ICON, PSU_DELETE_ICON, PSU_FILE_COUNT
};

static const struct {
    const char *name;
    unsigned int min_size, max_size;
} psu_files[PSU_FILE_COUNT] = {
    [PSU_ELF]         = {SELF_UPDATE_ELF, 52, 16 * 1024 * 1024},
    [PSU_TITLE]       = {"title.cfg", 1, 4096},
    [PSU_LEGACY_CA]   = {"WLE-UPDATE-CA.PEM", 1, 32768},
    [PSU_BGM]         = {"BGM.ADP", 32, 1024 * 1024},
    [PSU_APPINFO]     = {"APPINFO.PBT", 1, 16384},
    [PSU_ICON_SYS]    = {"icon.sys", 964, 964},
    [PSU_LIST_ICON]   = {"list.icn", 1, 1024 * 1024},
    [PSU_COPY_ICON]   = {"copy.icn", 1, 1024 * 1024},
    [PSU_DELETE_ICON] = {"del.icn", 1, 1024 * 1024}
};

/* Validate the entire directory before opening a staging file. Return the
 * payload length with the input positioned at the requested file, zero for
 * an omitted optional file, or -1 for an invalid archive or an I/O error. */
static int locate_psu_file(int fd, int size, int wanted)
{
    unsigned char entry[512], seen[PSU_FILE_COUNT] = {0};
    unsigned int entries, i;
    int position = 1536, offset = 0, length = 0;

    if (genLseek(fd, 0, SEEK_END) != size || genLseek(fd, 0, SEEK_SET) != 0 ||
        !read_exact(fd, entry, 512) || !record_is(entry, 0x8027, SELF_UPDATE_FOLDER))
        return -1;
    entries = psu32(entry + 4);
    if (entries < 4 || entries - 2 > PSU_FILE_COUNT ||
        !read_exact(fd, entry, 512) || !record_is(entry, 0x8027, ".") ||
        !read_exact(fd, entry, 512) || !record_is(entry, 0x8027, ".."))
        return -1;

    for (i = 0; i < entries - 2; i++) {
        unsigned int bytes, padded;
        int id;
        if (position > size - 512 || genLseek(fd, position, SEEK_SET) != position ||
            !read_exact(fd, entry, 512))
            return -1;
        position += 512;
        bytes = psu32(entry + 4);
        for (id = 0; id < PSU_FILE_COUNT; id++)
            if (record_is(entry, 0x8017, psu_files[id].name))
                break;
        if (id == PSU_FILE_COUNT || seen[id] || bytes < psu_files[id].min_size ||
            bytes > psu_files[id].max_size || (id == PSU_BGM && (bytes & 15)))
            return -1;
        seen[id] = 1;
        padded = (bytes + 1023u) & ~1023u;
        if (padded > (unsigned int)(size - position))
            return -1;
        if (id == wanted) {
            offset = position;
            length = (int)bytes;
        }
        position += padded;
    }
    if (!seen[PSU_ELF] || !seen[PSU_TITLE] || position != size)
        return -1;
    if (length && genLseek(fd, offset, SEEK_SET) != offset)
        return -1;
    return length;
}

/* Update only the packaged boot entry when the installed ELF was renamed.
 * All other release metadata and line endings come from the verified PSU. */
static int write_title(int fd, const unsigned char *data, int size, const char *boot_leaf)
{
    int begin = -1, end = -1, i, count, written;
    const unsigned char *parts[3];
    int lengths[3];

    if (boot_leaf == NULL || !boot_leaf[0] || strlen(boot_leaf) >= MAX_NAME ||
        strpbrk(boot_leaf, "/\\:\r\n") != NULL || memchr(data, 0, size) != NULL)
        return -1;
    for (i = 0; i < size; i++) {
        if ((i == 0 || data[i - 1] == '\n') && size - i >= 5 &&
            !memcmp(data + i, "boot=", 5)) {
            if (begin >= 0)
                return -1;
            begin = i + 5;
            end = begin;
            while (end < size && data[end] != '\r' && data[end] != '\n')
                end++;
        }
    }
    if (begin < 0 || end - begin != (int)strlen(SELF_UPDATE_ELF) ||
        memcmp(data + begin, SELF_UPDATE_ELF, end - begin))
        return -1;
    parts[0] = data; lengths[0] = begin;
    parts[1] = (const unsigned char *)boot_leaf; lengths[1] = strlen(boot_leaf);
    parts[2] = data + end; lengths[2] = size - end;
    for (i = 0; i < 3; i++) {
        for (written = 0; written < lengths[i]; written += count) {
            count = genWrite(fd, (void *)(parts[i] + written), lengths[i] - written);
            if (count <= 0 || count > lengths[i] - written)
                return -1;
        }
    }
    return lengths[0] + lengths[1] + lengths[2];
}


static int replace_appinfo_value(char *data, int *size, int capacity,
                                  const char *key, const char *expected, const char *value)
{
    char prefix[32];
    int i, count = 0, prefix_len, value_len;
    if (value == NULL || !value[0] || strlen(value) >= MAX_NAME ||
        strpbrk(value, "/\\:\"\r\n") != NULL)
        return -1;
    prefix_len = snprintf(prefix, sizeof(prefix), "SET \"%s\" \"", key);
    value_len = strlen(value);
    for (i = 0; i < *size; i++) {
        int begin, end, new_size;
        if ((i && data[i - 1] != '\n') || *size - i < prefix_len ||
            memcmp(data + i, prefix, prefix_len))
            continue;
        begin = end = i + prefix_len;
        while (end < *size && data[end] != '"' && data[end] != '\r' && data[end] != '\n') end++;
        if (++count != 1 || end >= *size || data[end] != '"' ||
            end - begin != (int)strlen(expected) || memcmp(data + begin, expected, end - begin))
            return -1;
        new_size = *size - (end - begin) + value_len;
        if (new_size >= capacity) return -1;
        memmove(data + begin + value_len, data + end, *size - end + 1);
        memcpy(data + begin, value, value_len);
        *size = new_size;
        i = begin + value_len;
    }
    return count == 1 ? 0 : -1;
}

static int write_appinfo(int input, int output, int size,
                          const char *boot_leaf, const char *folder_leaf)
{
    int capacity = size + 2 * MAX_NAME + 1, written = 0, result = -1;
    char *data = malloc(capacity);
    if (data == NULL) return -1;
    if (!read_exact(input, (unsigned char *)data, size) || memchr(data, 0, size)) goto done;
    data[size] = '\0';
    if (replace_appinfo_value(data, &size, capacity, "ELF", SELF_UPDATE_ELF, boot_leaf) < 0 ||
        replace_appinfo_value(data, &size, capacity, "SAS", SELF_UPDATE_FOLDER, folder_leaf) < 0)
        goto done;
    while (written < size) {
        int n = genWrite(output, data + written, size - written);
        if (n <= 0 || n > size - written) goto done;
        written += n;
    }
    result = size;
done:
    free(data);
    return result;
}

/* The caller verifies the package digest and checks for existing stages. */
static int extract_psu_file(const char *package, int id, const char *stage, int size,
                            const char *boot_leaf, const char *folder_leaf)
{
    unsigned char buffer[4096];
    const char *name = psu_files[id].name;
    int input, output = -1, length, result = -1;
    char remove_path[MAX_PATH];

    if (package == NULL || stage == NULL || size < 1536 || size > 16 * 1024 * 1024)
        return -1;
    input = genOpen(package, FIO_O_RDONLY);
    if (input < 0)
        return -1;
    length = locate_psu_file(input, size, id);
    if (length <= 0) {
        result = length;
        goto done;
    }
    output = genOpen(stage, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_TRUNC);
    if (output < 0)
        goto done;
    if (update_progress) update_progress(name, 0, length);
    if (id == PSU_APPINFO && boot_leaf != NULL) {
        result = write_appinfo(input, output, length, boot_leaf, folder_leaf);
    } else if (id == PSU_TITLE) {
        if (length > (int)sizeof(buffer) || !read_exact(input, buffer, length))
            goto done;
        result = write_title(output, buffer, length, boot_leaf);
    } else {
        int remaining = length;
        while (remaining > 0) {
            int count = remaining > (int)sizeof(buffer) ? (int)sizeof(buffer) : remaining;
            int written = 0;
            if (!read_exact(input, buffer, count))
                goto done;
            if (remaining == length && id == PSU_BGM && memcmp(buffer, "APCM\x01\x01\x01\x00", 8))
                goto done;
            while (written < count) {
                int n = genWrite(output, buffer + written, count - written);
                if (n <= 0 || n > count - written)
                    goto done;
                written += n;
            }
            remaining -= count;
            if (update_progress && remaining) update_progress(name, length - remaining, length);
        }
        result = length;
    }
done:
    if (output >= 0 && genClose(output) < 0)
        result = -1;
    if (genClose(input) < 0)
        result = -1;
    if (result < 0 && output >= 0) {
        snprintf(remove_path, sizeof(remove_path), "%s", stage);
        genRemove(remove_path);
    }
    if (result > 0 && update_progress) update_progress(name, length, length);
    return result;
}

int selfUpdateExtractPsu(const char *package, const char *stage, int size)
{
    return extract_psu_file(package, PSU_ELF, stage, size, NULL, NULL);
}

int selfUpdateExtractPsuSidecar(const char *package, const char *name,
                                const char *stage, int size)
{
    int id;
    if (name == NULL) return -1;
    for (id = 0; id < PSU_FILE_COUNT; id++)
        if (id != PSU_ELF && id != PSU_TITLE && id != PSU_LEGACY_CA &&
            !strcmp(name, psu_files[id].name))
            return extract_psu_file(package, id, stage, size, NULL, NULL);
    return -1;
}

int selfUpdateExtractPsuTitle(const char *package, const char *stage, int size,
                              const char *boot_leaf)
{
    return extract_psu_file(package, PSU_TITLE, stage, size, boot_leaf, NULL);
}

int selfUpdateExtractPsuAppInfo(const char *package, const char *stage, int size,
                                const char *boot_leaf, const char *folder_leaf)
{
    if (boot_leaf == NULL || folder_leaf == NULL) return -1;
    return extract_psu_file(package, PSU_APPINFO, stage, size, boot_leaf, folder_leaf);
}
