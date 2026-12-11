#include "doom_sd_resource.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t sample[4099];
static bool fail_reads;
static unsigned read_calls;

static int32_t memory_read(void *unused, uint32_t offset, void *buffer, uint32_t size) {
    (void)unused;
    ++read_calls;
    if (fail_reads) return -1;
    assert(offset <= sizeof sample && size <= sizeof sample - offset);
    memcpy(buffer, sample + offset, size);
    return (int32_t)size;
}

static int32_t file_read(void *file, uint32_t offset, void *buffer, uint32_t size) {
    FILE *stream = file;
    if (fseek(stream, (long)offset, SEEK_SET)) return -1;
    size_t count = fread(buffer, 1, size, stream);
    return ferror(stream) ? -1 : (int32_t)count;
}

int main(int argc, char **argv) {
    for (unsigned i = 0; i < sizeof sample; ++i) sample[i] = (uint8_t)(i * 31u + i / 512u);
    doom_resource_t cache;
    uint8_t actual[1100];
    assert(doom_resource_init(&cache, memory_read, NULL, sizeof sample));
    assert(doom_resource_read(&cache, 500, actual, sizeof actual));
    assert(!memcmp(actual, sample + 500, sizeof actual) && read_calls == 4);
    assert(doom_resource_read(&cache, 500, actual, sizeof actual) && read_calls == 4);
    assert(doom_resource_read(&cache, 2048, actual, 1) && actual[0] == sample[2048]);
    assert(doom_resource_read(&cache, 0, actual, 1) && actual[0] == sample[0]);
    assert(doom_resource_read(&cache, sizeof sample - 3, actual, 3));
    assert(!memcmp(actual, sample + sizeof sample - 3, 3));
    assert(!doom_resource_read(&cache, sizeof sample - 1, actual, 2));
    assert(!doom_resource_read(&cache, UINT32_MAX, actual, 2));
    assert(doom_resource_read(&cache, sizeof sample, NULL, 0));
    fail_reads = true;
    assert(!doom_resource_read(&cache, 2048, actual, 8));
    fail_reads = false;
    assert(doom_resource_read(&cache, 2048, actual, 8));
    assert(!memcmp(actual, sample + 2048, 8));
    puts("PASS cached read boundaries, collisions, EOF and I/O failure recovery");
    if (argc != 2) {
        fprintf(stderr, "Supply the converted WHD path to test real resources\n");
        return 1;
    }
    FILE *file = fopen(argv[1], "rb");
    assert(file && !fseek(file, 0, SEEK_END));
    long size = ftell(file);
    assert(size > 12 && (unsigned long)size <= UINT32_MAX);
    assert(doom_resource_init(&cache, file_read, file, (uint32_t)size));
    doom_resource_header_t header;
    assert(doom_resource_header(&cache, &header));
    uint8_t expected[1100];
    uint32_t random = 41;
    for (unsigned i = 0; i < 1000; ++i) {
        random = random * 1664525u + 1013904223u;
        uint32_t offset = random % ((uint32_t)size - sizeof actual);
        assert(doom_resource_read(&cache, offset, actual, sizeof actual));
        assert(file_read(file, offset, expected, sizeof expected) == sizeof expected);
        assert(!memcmp(actual, expected, sizeof actual));
    }
    assert(!fclose(file));
    doom_sd_resource_t sd = {0};
    assert(doom_sd_resource_open(&sd, argv[1]));
    assert(doom_resource_read(&sd.resource, 0, actual, 12));
    assert(!memcmp(actual, header.super_tiny ? "IWHX" : "IWHD", 4));
    assert(doom_sd_resource_open(&sd, argv[1]));
    doom_sd_resource_close(&sd);
    assert(!doom_sd_resource_open(&sd, "missing-resource.whd"));
    printf("PASS real WHD %ld bytes, %lu lumps, 1000 random reads and SD interface lifecycle\n",
           size, (unsigned long)header.lump_count);
    return 0;
}
