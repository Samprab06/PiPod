#ifndef PICO_DOOM_RESOURCE_H
#define PICO_DOOM_RESOURCE_H
#include <stdbool.h>
#include <stdint.h>

enum { DOOM_RESOURCE_SECTOR = 512, DOOM_RESOURCE_SLOTS = 4 };
typedef int32_t (*doom_resource_read_fn)(void *context, uint32_t offset,
                                       void *buffer, uint32_t length);
typedef struct {
    uint32_t sector;
    bool valid;
    uint8_t data[DOOM_RESOURCE_SECTOR];
} doom_resource_slot_t;
typedef struct {
    doom_resource_read_fn read;
    void *context;
    uint32_t size;
    uint32_t hits, misses;
    doom_resource_slot_t slots[DOOM_RESOURCE_SLOTS];
} doom_resource_t;
typedef struct {
    uint32_t lump_count, directory_offset;
    bool super_tiny;
} doom_resource_header_t;

bool doom_resource_init(doom_resource_t *resource, doom_resource_read_fn read,
                        void *context, uint32_t size);
bool doom_resource_read(doom_resource_t *resource, uint32_t offset,
                        void *buffer, uint32_t length);
bool doom_resource_header(doom_resource_t *resource, doom_resource_header_t *header);
#endif
