// render_compare.h — what render_compare.cpp gives the other files: the pixel compare of the final page (A2) and the
// compare of the bytes a sprite is painted from.
#pragma once
#include <cstdint>

// The dirty-lag classification counters of the A2 pixel compare (printed by the headless render-diff summary).
extern uint64_t v2_render_lag_frames, v2_render_lag_px;

// ---------------------------------------------------------------------------------------------------------------------
// Between the engine's files
// ---------------------------------------------------------------------------------------------------------------------
void v2_verify_render_buf(int frame);
// The bytes the mirror paints a sprite from against the original's: the whole strip stream a type handler of the late
// sprite pass (sub_1DD9C) is about to draw — n bytes, masks and data, from seg:start, the offset wrapping in 16 bits
// as the original's addressing does — must be what the original's memory holds at those addresses. Both sides stand
// behind their sub_1406D of the same pass there, so the bytes are comparable. A difference ends a headless run:
// "sprite-stream".
void v2_verify_sprite_stream(int16_t slot, uint16_t seg, uint16_t start, uint32_t n, const uint8_t* mirror);
