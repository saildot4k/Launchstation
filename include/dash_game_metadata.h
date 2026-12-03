#ifndef DASH_GAME_METADATA_H
#define DASH_GAME_METADATA_H

#include <stddef.h>

typedef struct {
    unsigned char *ca;
    unsigned ca_size;
    char *titles[2];
    int requested_titles[2], online;
} DashGameMetadata;

/* Storage and network setup on the UI thread, then downloads on the worker. */
void dashGameMetadataStart(DashGameMetadata *metadata, const char *activity);
void dashGameMetadataFree(DashGameMetadata *metadata);
int dashGameMetadataIdValid(const char *id);
unsigned char *dashGameMetadataDownload(DashGameMetadata *metadata, const char *url, int limit, int *size);
/* Leave title untouched if there is no match. Keep one catalog per platform. */
int dashGameMetadataTitle(DashGameMetadata *metadata, int ps2, const char *id, char *title, size_t capacity);

#endif
