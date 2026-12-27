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

// The LZSS decompressor (sub_10982's loop) under trace: armed around the decompression of chunk 1AAh; the first 30
// steps of a decompression are printed.
bool v2_probe_lzss_on = false;
namespace {
int lzss_trace_n = 0;   // the lines of the current decompression
}  // namespace
void v2_probe_lzss_start(uint16_t decompressed_size, const uint8_t* src) {
    lzss_trace_n = 0;
    v2_log(Log::Probe, "LZSS-TRACE: START decomp_size=%d src[0..3]=%02X%02X%02X%02X\n", decompressed_size, src[0], src[1], src[2], src[3]);
}
// a literal byte is read: si is past it
void v2_probe_lzss_lit(uint16_t si, uint8_t val, uint16_t di, uint16_t bx) {
    int& _trace_n = lzss_trace_n;
    if (_trace_n < 30) { _trace_n++; v2_log(Log::Probe, "LZSS[%d]: LIT si=%04X val=%02X → di=%04X bx=%04X\n", _trace_n, si-1, val, di, bx); }
}
// a back-reference is read: si is past its two bytes
void v2_probe_lzss_ref(uint16_t si, uint16_t ref, uint16_t offset, uint16_t length, uint16_t di, uint16_t bx, uint8_t ring_at_offset) {
    int& _trace_n = lzss_trace_n;
    if (_trace_n < 30) { _trace_n++; v2_log(Log::Probe, "LZSS[%d]: REF si=%04X ref=%04X off=%03X len=%d → di=%04X bx=%04X ring[off]=%02X\n", _trace_n, si-2, ref, offset, length, di, bx, ring_at_offset); }
}
// v2_read_chunk: a chunk is about to be decompressed, and is decompressed
void v2_probe_lzss_chunk_begin(uint16_t chunk_id, uint16_t decompressed_size, uint32_t compressed_size, bool use_fs_temp) {
    if (chunk_id == 0x1AA) {
        v2_probe_lzss_on = true;
        v2_log(Log::Probe, "V2-CHUNK-LZSS: chunk 0x1AA decomp=%d comp=%d use_fs=%d\n", decompressed_size, (int)compressed_size, use_fs_temp);
    }
}
void v2_probe_lzss_chunk_end(uint16_t chunk_id, uint16_t es, uint16_t di, const GameState& g) {
    if (chunk_id == 0x1AA) {
        v2_probe_lzss_on = false;
        uint8_t gathered[8];
        const uint8_t* dest = v2_far_read(es, di, sizeof gathered, gathered, g);   // the load's first bytes
        // Compare decompressed output with orig segment IMMEDIATELY
        if (v2_m2c_base && v2_vm_real_ds_ptr) {
            uint16_t gs_seg = ld16u(v2_vm_real_ds_ptr + 0x2E5D);
            if (gs_seg) {
                uint8_t* orig_gs = v2_m2c_base + (uint32_t)gs_seg * 16;
                v2_log(Log::Probe, "V2-LZSS-IMMED: orig_gs[0..7]: %02X %02X %02X %02X %02X %02X %02X %02X\n",
                    orig_gs[0],orig_gs[1],orig_gs[2],orig_gs[3],orig_gs[4],orig_gs[5],orig_gs[6],orig_gs[7]);
                v2_log(Log::Probe, "V2-LZSS-IMMED: v2_dest[0..7]: %02X %02X %02X %02X %02X %02X %02X %02X\n",
                    dest[0],dest[1],dest[2],dest[3],dest[4],dest[5],dest[6],dest[7]);
            }
        }
    }
}
