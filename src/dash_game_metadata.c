#include "dash_game_metadata.h"

#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
#include "dash_internal.h"
#include "dash_sound.h"
#include "https_client.h"
#include "init.h"
#include <stdlib.h>

#define TITLES_URL "https://raw.githubusercontent.com/CosmicScale/PSBBN-Definitive-Project/main/scripts/assets/database/TitlesDB_PS%c.csv"
#define TITLES_MAX (1536 * 1024)

void dashGameMetadataStart(DashGameMetadata *metadata, const char *activity)
{
    char ca_path[MAX_PATH];
    if (vmcMounted[0] || vmcMounted[1] || isFtpServerRunning() || !dashWorkerAwaitAll(activity))
        return;
    filerRootMcPollIdle();
    dashLoadingBegin(activity);
    dashHttpsCaPath(ca_path, sizeof(ca_path));
    metadata->ca = httpsLoadCaBundle(ca_path, &metadata->ca_size);
    if (metadata->ca) metadata->online = ensureDashboardIpNetworkReady();
    dashLoadingEnd();
    dashSoundMaintain();
}

void dashGameMetadataFree(DashGameMetadata *metadata)
{
    free(metadata->titles[0]);
    free(metadata->titles[1]);
    free(metadata->ca);
}

int dashGameMetadataIdValid(const char *id)
{
    if (strlen(id) != 11 || id[4] != '_' || id[8] != '.') return 0;
    for (int i = 0; i < 4; i++)
        if (id[i] < 'A' || id[i] > 'Z') return 0;
    for (int i = 5; i < 11; i++)
        if (i != 8 && (id[i] < '0' || id[i] > '9')) return 0;
    return 1;
}

unsigned char *dashGameMetadataDownload(DashGameMetadata *metadata, const char *url, int limit, int *size)
{
    if (!metadata->online) return NULL;
    unsigned char *bytes = malloc(limit + 1);
    if (!bytes) return NULL;
    httpsSetCaBundle(metadata->ca, metadata->ca_size);
    int ret = httpsDownloadMemory(url, bytes, limit, size, "", NULL, 0);
    httpsSetCaBundle(NULL, 0);
    if (ret < 0 || *size <= 0) {
        if (ret < 0 && ret != -ENOENT) metadata->online = 0;
        free(bytes);
        return NULL;
    }
    bytes[*size] = 0;
    unsigned char *trimmed = realloc(bytes, *size + 1);
    return trimmed ? trimmed : bytes;
}

int dashGameMetadataTitle(DashGameMetadata *metadata, int ps2, const char *id, char *title, size_t capacity)
{
    if (capacity <= 1 || !dashGameMetadataIdValid(id)) return 0;
    ps2 = !!ps2;
    if (metadata->online && !metadata->requested_titles[ps2]) {
        char url[sizeof(TITLES_URL)];
        int size;
        metadata->requested_titles[ps2] = 1;
        snprintf(url, sizeof(url), TITLES_URL, ps2 ? '2' : '1');
        dashWorkerStatus("Downloading game titles", 0, 0);
        metadata->titles[ps2] = (char *)dashGameMetadataDownload(metadata, url, TITLES_MAX, &size);
    }
    for (const char *line = metadata->titles[ps2]; line && *line;) {
        const char *end = strchr(line, '\n');
        if (!end) end = line + strlen(line);
        if (end - line > 12 && line[11] == '|' && !memcmp(line, id, 11)) {
            const char *start = line + 12;
            const char *field_end = memchr(start, '|', end - start);
            if (!field_end || field_end == start) return 0;
            size_t length = field_end - start;
            if (length >= capacity) {
                length = capacity - 1;
                while (length && ((unsigned char)start[length] & 0xc0) == 0x80) length--;
            }
            if (!length) return 0;
            for (size_t i = 0; i < length; i++)
                title[i] = (unsigned char)start[i] < 32 ? ' ' : start[i];
            title[length] = 0;
            return 1;
        }
        line = *end ? end + 1 : end;
    }
    return 0;
}
#endif
