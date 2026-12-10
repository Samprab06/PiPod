#include "decoder.h"
#include "media_meta.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { FILE *file; uint32_t base, size; } view_t;
static int32_t read_file(void *ctx, uint32_t off, void *out, uint32_t n) {
    view_t *v=ctx;
    if (off>v->size) return -1;
    if (n>v->size-off) n=v->size-off;
    if (fseek(v->file,(long)(v->base+off),SEEK_SET)) return -1;
    return (int32_t)fread(out,1,n,v->file);
}
int main(int argc, char **argv) {
    assert(argc==2);
    FILE *f=fopen(argv[1],"rb"); assert(f);
    assert(!fseek(f,0,SEEK_END)); long size=ftell(f); assert(size>0);
    view_t view={f,0,(uint32_t)size};
    media_source_t source={read_file,(uint32_t)size,NULL,&view};
    media_meta_t meta; uint8_t scratch[4096];
    assert(media_meta_parse(&source,argv[1],&meta,scratch,sizeof(scratch))==MEDIA_OK);
    assert(meta.format==MEDIA_FMT_MP3);
    view.base=meta.audio_offset; view.size=source.size=meta.audio_size;
    static audio_decoder_t d;
    assert(audio_decoder_open(&d,&source,meta.format,meta.sample_rate,meta.channels,
                              meta.bits_per_sample,meta.duration_ms));
    uint64_t frames=0, energy=0; unsigned slices=0;
    for (;;) {
        int n=audio_decoder_step(&d); assert(n>=-1);
        if (n<0) break;
        frames+=(uint32_t)n;
        for (int i=0;i<n*2;++i) energy+=(uint64_t)abs(d.pcm[i]);
        assert(++slices<100000);
    }
    assert(frames>0 && energy>0);
    printf("MP3 host test passed: %llu stereo frames, %lu Hz, %u slices (source.read, no XIP)\n",
           (unsigned long long)frames,(unsigned long)d.rate,slices);
    audio_decoder_seek(&d,meta.duration_ms/2);
    int n=0;
    for (unsigned i=0;i<100 && n==0;++i) n=audio_decoder_step(&d);
    assert(n>0); puts("MP3 approximate seek + reservoir resync passed");
    fclose(f); return 0;
}
