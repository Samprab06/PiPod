#include "doom_resource.h"
#include <stddef.h>
#include <string.h>

bool doom_resource_init(doom_resource_t *resource, doom_resource_read_fn read,
                        void *context, uint32_t size) {
    if (!resource || !read || size < 12) return false;
    memset(resource, 0, sizeof *resource);
    resource->read = read;
    resource->context = context;
    resource->size = size;
    return true;
}

bool doom_resource_read(doom_resource_t *resource, uint32_t offset,
                        void *buffer, uint32_t length) {
    if (!resource || !resource->read || (!buffer && length) ||
        offset > resource->size || length > resource->size - offset) return false;
    uint8_t *destination = buffer;
    while (length) {
        uint32_t sector = offset / DOOM_RESOURCE_SECTOR;
        uint32_t within = offset % DOOM_RESOURCE_SECTOR;
        doom_resource_slot_t *slot = &resource->slots[sector % DOOM_RESOURCE_SLOTS];
        if (!slot->valid || slot->sector != sector) {
            slot->valid = false;
            uint32_t base = sector * DOOM_RESOURCE_SECTOR;
            uint32_t count = resource->size - base;
            if (count > DOOM_RESOURCE_SECTOR) count = DOOM_RESOURCE_SECTOR;
            if (resource->read(resource->context, base, slot->data, count) != (int32_t)count)
                return false;
            slot->sector = sector;
            slot->valid = true;
            ++resource->misses;
        } else {
            ++resource->hits;
        }
        uint32_t count = DOOM_RESOURCE_SECTOR - within;
        if (count > length) count = length;
        memcpy(destination, slot->data + within, count);
        destination += count;
        offset += count;
        length -= count;
    }
    return true;
}

static uint32_t little_u32(const uint8_t *data) {
    return data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

bool doom_resource_header(doom_resource_t *resource, doom_resource_header_t *header) {
    uint8_t bytes[12];
    if (!header || !doom_resource_read(resource, 0, bytes, sizeof bytes)) return false;
    if (memcmp(bytes, "IWHD", 4) && memcmp(bytes, "IWHX", 4)) return false;
    uint32_t count = little_u32(bytes + 4);
    uint32_t offset = little_u32(bytes + 8);
    if (!count || offset < 12 || offset > resource->size ||
        (uint64_t)(count + (uint64_t)1) * 4 > resource->size - offset) return false;
    *header = (doom_resource_header_t){count, offset, bytes[3] == 'X'};
    return true;
}
