// Local Play RX additions: single translation unit that emits the vendored miniaudio implementation.
// miniaudio.h is pinned at 0.11.26 (see third_party/miniaudio/LICENSE: public domain / MIT-0).
// Kept separate from audio_output.cpp so the third-party header's warnings can be silenced for this file only.
#if !defined(__APPLE__)
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_ENGINE
#define MA_NO_NODE_GRAPH
#include "../../third_party/miniaudio/miniaudio.h"
#endif
