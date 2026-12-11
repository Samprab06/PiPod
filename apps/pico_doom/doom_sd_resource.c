#include "doom_sd_resource.h"
#include <string.h>

static int32_t sd_read(void *file, uint32_t offset, void *buffer, uint32_t length) {
    return storage_fs_read(file, offset, buffer, length);
}

bool doom_sd_resource_open(doom_sd_resource_t *source, const char *path) {
    if (!source || !path) return false;
    doom_sd_resource_close(source);
    source->file = storage_fs_open(path);
    if (!source->file) return false;
    doom_resource_header_t header;
    if (!doom_resource_init(&source->resource, sd_read, source->file, storage_fs_size(source->file)) ||
        !doom_resource_header(&source->resource, &header)) {
        doom_sd_resource_close(source);
        return false;
    }
    return true;
}

void doom_sd_resource_close(doom_sd_resource_t *source) {
    if (!source) return;
    storage_fs_close(source->file);
    memset(source, 0, sizeof *source);
}
