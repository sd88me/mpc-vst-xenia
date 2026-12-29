// The engine's calls used by the native front end, beside wrapper/engine.h: float audio for live playback, and the offline render
// (bounce / export), where audio is made on demand and the caller waits for the emulator.
#pragma once

#include <cstdint>

extern "C" {
void xenia_render_float(void* inst, float* out, int frames);
bool xenia_begin_bounce(void* inst);
void xenia_end_bounce(void* inst);
void xenia_bounce_block(void* inst, double offset);                                    // engine frame of this block's first sample
void xenia_bounce_midi(void* inst, const uint8_t* msg, int len, double offset);        // offset: engine frames into the block
bool xenia_render_bounce(void* inst, float* out, int frames);
}
