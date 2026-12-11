#ifndef PICO_DOOM_SD_RESOURCE_H
#define PICO_DOOM_SD_RESOURCE_H
#include "doom_resource.h"
#include "storage_fs.h"
typedef struct {
    storage_fs_file_t *file;
    doom_resource_t resource;
} doom_sd_resource_t;
/* Initialize with {0}. Reopening replaces the previous file. */
bool doom_sd_resource_open(doom_sd_resource_t *source, const char *path);
void doom_sd_resource_close(doom_sd_resource_t *source);
#endif
