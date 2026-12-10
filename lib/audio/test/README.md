# Host tests (MSYS UCRT gcc, not firmware)

From the repository root in Git Bash:

```sh
CC=C:/msys64/ucrt64/bin/gcc
INC='-Ilib/audio -Ilib/media -Ithird_party/minimp3'
$CC -std=c11 -O2 -Wall -Wextra -Werror $INC lib/audio/test/wav_host_test.c lib/audio/wav.c lib/audio/decoder.c -o build_audio/wav_host_test.exe
./build_audio/wav_host_test.exe
$CC -std=c11 -O2 -Wall -Wextra -Werror $INC lib/audio/test/mp3_host_test.c lib/audio/wav.c lib/audio/decoder.c lib/media/media_meta*.c -o build_audio/mp3_host_test.exe
./build_audio/mp3_host_test.exe test_media/mp3_v23_id3v1_apic.mp3
```

MP3 uses the same wrapper, metadata-sliced payload and `source.read()` backend
as firmware SD playback. No host-only decoder is substituted. These tests do
not verify PIO/DMA timing, DAC registers, analog audio or hardware latency.
