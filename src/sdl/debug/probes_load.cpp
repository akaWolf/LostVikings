// probes_load.cpp — the probes taken out of the level loader's functions (engine/level.cpp): the raw picture
// chunks a level shows (V2_FLIP_DUMP), the sprite banks' layout (the lines of every load and the V2_SPRITE_TRACE
// file of the sprite-usage trace), the first calls of sub_12ce4 — and out of the chunk reader
// (engine/resources.cpp): the trace of the decompression of chunk 1AAh.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "debug/probes.h"
#include "app/log.h"
#include "debug/vars.h"
#include "engine/engine.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/words.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_render_funcs.h"   // v2_m2c_base

// sub_10cd8: a raw picture chunk is read and is about to be shown.
void v2_probe_chunk_blit(GameState& g, uint16_t ax, uint16_t di, uint16_t plane_size, uint16_t chunk_seg) {
    { static const bool tr = dbg::is_set("V2_FLIP_DUMP");   // debug: every raw picture chunk the game shows
      if (tr) v2_log(Log::Probe, "V2-CHUNKBLIT: chunk %04X di %04X plane_size %u level %d seg %04X\n", ax, di, plane_size, (int)g.level(), chunk_seg); }
}

// sub_1167a at its entry: the sprite segment of this load.
void v2_probe_sprite_seg(uint16_t spr_seg) {
    static uint16_t prev_spr_seg = 0;
    if (spr_seg && spr_seg != prev_spr_seg) {
        v2_log_out(Log::Probe, "V2-SPRSEG: sprite segment changed 0x%04X → 0x%04X\n", prev_spr_seg, spr_seg);
        prev_spr_seg = spr_seg;
    }
}

// sub_1167a: a sprite bank is decompressed at bx of the sprite segment.
void v2_probe_sprite_bank(uint16_t chunk_id, uint16_t bx, uint32_t dest_sz) {
    // Stage 5.1 tail: bank layout record for the sprite-usage trace.
    {
        static FILE* _st2 = nullptr; static int _st2s = -1;
        if (_st2s < 0) { const char* e = dbg::var("V2_SPRITE_TRACE");
            _st2s = (e && *e) ? 1 : 0; if (_st2s) _st2 = fopen(e, "a"); }
        if (_st2s && _st2) {
            fprintf(_st2, "T %04X %04X %u\n", chunk_id, (uint16_t)(bx + 1), dest_sz);
            fflush(_st2);
        }
    }
}

// sub_1167a: the same point — the line of every bank.
void v2_probe_sprite_init(uint16_t chunk_id, uint16_t bx, uint32_t dest_sz) {
    v2_log_out(Log::Probe, "V2-SPRINIT: chunk=%d bx=%04x decompressed=%d first4=%02x%02x%02x%02x\n",
           chunk_id, bx, dest_sz,
           g_engine.mem.sprite[bx], g_engine.mem.sprite[bx+1],
           g_engine.mem.sprite[bx+2], g_engine.mem.sprite[bx+3]);
}

// sub_12ce4 at its entry.
void v2_probe_health_init(GameState& g) {
    { static int _n = 0; if (++_n <= 8)   // capped: selftest calls this thousands of times
        v2_log(Log::Probe, "V2-12CE4: called, 0x423 before=%02X\n", g.byte((DS_HEALTH_SHOWN))); }
}

