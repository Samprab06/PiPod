#include "wav.h"
#include "decoder.h"
#include "media_meta.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint8_t file[128];
static int32_t read_mem(void *ctx, uint32_t off, void *out, uint32_t n) {
    (void)ctx;
    if (off > sizeof(file) || n > sizeof(file)-off) return -1;
    memcpy(out, file+off, n); return (int32_t)n;
}
static void put16(unsigned off, unsigned v) { file[off]=v; file[off+1]=v>>8; }
static void put32(unsigned off, uint32_t v) { put16(off,v); put16(off+2,v>>16); }
static media_source_t fixture(unsigned rate, unsigned ch, unsigned bits) {
    memset(file,0,sizeof(file));
    memcpy(file,"RIFF",4); memcpy(file+8,"WAVEJUNK",8);
    put32(16,1); file[20]=123; /* odd-sized chunk, padding at 21 */
    memcpy(file+22,"fmt ",4); put32(26,16);
    put16(30,1); put16(32,ch); put32(34,rate);
    unsigned stride = ch*(bits/8), size = stride*4;
    put32(38,rate*stride); put16(42,stride); put16(44,bits);
    memcpy(file+46,"data",4); put32(50,size); put32(4,54+size-8);
    return (media_source_t){read_mem,54+size,NULL,NULL};
}
int main(void) {
    const unsigned rates[] = {8000,16000,22050,24000,32000,44100,48000};
    const unsigned bits[] = {8,16,24};
    audio_wav_t w;
    for (unsigned r=0;r<7;++r) for (unsigned ch=1;ch<=2;++ch)
        for (unsigned b=0;b<3;++b) {
            media_source_t s=fixture(rates[r],ch,bits[b]);
            assert(audio_wav_parse(&s,&w));
            assert(w.offset==54 && w.rate==rates[r] && w.channels==ch && w.bits==bits[b]);
        }
    int16_t out[8];
    const uint8_t u8[]={0,128,255,64};
    w=(audio_wav_t){8000,0,4,1,8}; audio_wav_convert(&w,u8,out,4);
    assert(out[0]==-32768 && out[1]==-32768 && out[2]==0 && out[4]==32512);
    const uint8_t s16[]={0,128,255,127,255,255,0,0};
    w=(audio_wav_t){44100,0,8,2,16}; audio_wav_convert(&w,s16,out,2);
    assert(out[0]==-32768 && out[1]==32767 && out[2]==-1 && out[3]==0);
    const uint8_t s24[]={0,0,128,255,255,127,255,255,255,0,0,0};
    w=(audio_wav_t){48000,0,12,2,24}; audio_wav_convert(&w,s24,out,2);
    assert(out[0]==-32768 && out[1]==32767 && out[2]==-1 && out[3]==0);
    media_source_t s=fixture(44100,2,16);
    put16(30,3); assert(!audio_wav_parse(&s,&w)); /* float, not PCM */
    s=fixture(44100,2,16); put32(50,0xFFFFFFF0); assert(!audio_wav_parse(&s,&w));
    s=fixture(96000,2,16); assert(!audio_wav_parse(&s,&w));
    s=fixture(44100,3,16); assert(!audio_wav_parse(&s,&w));
    s=fixture(44100,2,16); --s.size; assert(!audio_wav_parse(&s,&w));
    /* Same streaming wrapper as firmware, NULL xip_base simulates SD. */
    s=fixture(8000,1,8); file[54]=0; file[55]=128; file[56]=255; file[57]=64;
    s.size=4;
    s.ctx=NULL;
    /* payload at zero for the sliced media source */
    memmove(file,file+54,4);
    static audio_decoder_t d;
    assert(audio_decoder_open(&d,&s,MEDIA_FMT_WAV,8000,1,8,1));
    assert(audio_decoder_step(&d)==4 && d.pcm[0]==-32768 && d.pcm[4]==32512);
    assert(audio_decoder_step(&d)==-1);
    audio_decoder_seek(&d,0); assert(audio_decoder_step(&d)==4);
    puts("WAV host tests passed: 42 rate/channel/depth cases, conversion, malformed, streaming, seek");
    return 0;
}
