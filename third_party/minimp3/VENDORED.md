# minimp3

Upstream: https://github.com/lieff/minimp3
Commit: `48e3a085f0e1a99446b34614e1e7f17f09dc2e82`
File: https://raw.githubusercontent.com/lieff/minimp3/master/minimp3.h
License: CC0/public domain (license notice included in minimp3.h).
Local change: opt-in `MINIMP3_STATIC_SCRATCH` moves the frame scratch object
from the stack to static storage. The wrapper is single-core/single-decoder
and non-reentrant; this avoids overflowing the Pico SDK's 4KB scratch-RAM
stack. Only Layer III and scalar decoding are enabled by our wrapper.
