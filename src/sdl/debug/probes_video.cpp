// probes_video.cpp — the probes taken out of the video functions (engine/video.cpp) and of the anim commands that
// feed them (engine/vm_anim.cpp): the tile row mover's marks of the shadow-VGA parity runs (V2_VGAPARITY), a dirty
// rectangle of sub_1CD7D, the glyph flush's cell addresses (V2_DILOG), the render pass's sprite count, the frame
// checksum and the flip trace of the cross-build compares (V2_FRAMESUM, V2_FLIPTRACE), the page list at a flip
// (V2_PAGELIST_TRACE), the sprite loads of anim command 14h.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "debug/probes.h"
#include "app/log.h"
#include "debug/vars.h"
#include "engine/engine.h"
#include "engine/level.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/vm_gen.h"   // V2VM
#include "engine/words.h"
#include "render.h"            // myDrawInfo
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_obj_view.h"
#include "v2_render_funcs.h"

// sub_16dc1 (a row of tiles to the DRAW page): the row base is read.
void v2_probe_tile_row_base(GameState& g, uint16_t bx_fs, uint16_t di_vga) {
    static const bool on = dbg::is_set("V2_VGAPARITY");
    if (on) {
        static int _t1 = 0;
        static int _tcall = 0; _tcall++;
        if ((_tcall % 25) == 1 && _t1 < 12) { _t1++;   // 1 line per 11439-mirror invocation (25 rows)
            v2_log(Log::Probe, "16DC1-MIR bx=%04X di(930B)=%04X fs[bx]=%04X fs[bx+2]=%04X fsseg=%04X 2581=%u\n",
                bx_fs, di_vga,
                bx_fs < V2_FS_SHADOW_SIZE-1 ? ld16u(g.eng.mem.fs + bx_fs) : 0xEEEE,
                bx_fs < V2_FS_SHADOW_SIZE-3 ? ld16u(g.eng.mem.fs + bx_fs + 2) : 0xEEEE,
                g.seg_fs(), (unsigned)g.scroll_row());
        }
    }
}

// sub_1CD7D (the dirty flags of a rectangle): the skip and the word offset are computed.
void v2_probe_dirty_rect(int16_t cx_x, int16_t dx_y, int16_t si_off, int16_t bp_w, int16_t ax_h, int16_t dx_skip) {
    { static int _cd7d_t=0; if(_cd7d_t < 5 && si_off >= 0x5580 && si_off <= 0x5590) { _cd7d_t++;
      v2_log(Log::Probe,"V2-CD7D[%d]: cx=%d dx=%d si=%04X bp=%d ax=%d skip=%d\n",
        _cd7d_t, cx_x, dx_y, (uint16_t)si_off, bp_w, ax_h, dx_skip); } }
}

// sub_1E0C7 (the glyph flush): a cell's VGA offset is computed.
void v2_probe_glyph_cell(GameState& g, uint16_t bx, uint16_t di) {
    // GROUND TRUTH: for the box top-left cell (buffer row 2, i.e. pos 82..),
    // log the EXACT orig di and back-convert to screen y via myOffset.
    static const bool on = dbg::is_set("V2_DILOG");
    if (on) {
        uint16_t bpos = bx - DS_GLYPH_BUF;
        if (bpos >= 82 && bpos <= 125) {   // rows 2-3
            uint32_t moff = myDrawInfo ? myDrawInfo->myOffset : 0;
            static int _dn = 0;
            if (_dn < 30) { _dn++;
                v2_log(Log::Probe, "DILOG pos=%d(row%d,col%d) di=%04X page(92F9)=%04X myOffset=%04X screen_y=%d scroll_x=%d\n",
                        bpos, bpos/40, bpos%40, di, g.page_shown(), moff,
                        ((int)di - (int)moff)/86, g.scroll_row());
            }
        }
    }
}

// The render pass (v2_do_render).
void v2_probe_render_count(void) {
    // Debug: count active sprites in shadow DS
    static int dbg_cnt = 0;
    dbg_cnt++;
    if (dbg_cnt <= 5 || (dbg_cnt % 120 == 0 && dbg_cnt <= 3600)) {
        int active = 0;
        for (int di = 0xFE; di >= 0; di -= 2) {
            uint16_t f = g_game.obj_at((uint16_t)di).spr_flags();
            if (f & SPRF_ACTIVE) active++;
        }
        v2_log_out(Log::Probe, "V2-RENDER[%d]: lvl=%d spr=%d vp=(%d,%d) scr=(%d,%d)\n",
               dbg_cnt, g_engine.current_level, active,
               (int16_t)g_game.word(DS_VIEWPORT_X),
               (int16_t)g_game.word(DS_VIEWPORT_Y),
               g_game.scroll_row(),
               g_game.scroll_col());
    }
}

// sub_16775 (the page flip) at its entry.
void v2_probe_frame_sum(void) {
    // Cross-mode pixel parity probe: env V2_FRAMESUM=1 prints a
    // CRC of the v2 frame at every page flip — the SAME call sites exist in
    // the default and V2_ONLY builds, so the two streams compare 1:1.
    static const bool on = dbg::is_set("V2_FRAMESUM");
    if (on) {
        static long _fsn = 0;
        uint32_t h = 2166136261u;
        for (uint32_t i = 0; i < 320u * 176u; i++)
            h = (h ^ g_engine.frame.render_buf[i]) * 16777619u;
        v2_log(Log::Probe, "V2-FRAMESUM[%ld]=%08X\n", ++_fsn, h);
    }
}

// sub_16775: the page is about to be composed.
void v2_probe_pagelist_flip(GameState& g) {
    { static int tr = -2; if (tr == -2) { const char* e = dbg::var("V2_PAGELIST_TRACE"); tr = e ? (int)strtol(e, nullptr, 16) : -1; }
      if (tr >= 0) v2_pl_trace_ds("16775-flip", g, tr); }
}

// Anim command 14h (sub_134dc, a sprite load): the sprite is the one already loaded.
void v2_probe_134dc_skip(uint16_t si_s, uint8_t spr_idx) {
    static int _skip = 0;
    if (_skip++ < 5) v2_log(Log::Probe, "V2-134DC-SKIP[%d]: si=%04X spr=%02X same as 191D\n",
                              _skip, si_s, spr_idx);
}

// Anim command 14h: the destination of the strips is resolved.
void v2_probe_134dc_dest(V2VM& vm, uint16_t si_s, uint8_t spr_idx, uint16_t dst_seg, uint16_t dst_off, const uint8_t* dst_base) {
    // Trace: identify if this invocation hits offset 0x2000 in GS_tiledata
    { static int _trace = 0;
      uint16_t gs_seg_now = vm.ds_read(DS_SEG_TILEDATA);
      bool is_gs = (dst_seg == gs_seg_now) && (dst_base == vm.g.eng.mem.gs_tiledata);
      if (_trace < 30 && is_gs && dst_off >= 0x1F00 && dst_off <= 0x2100) {
          _trace++;
          v2_log(Log::Probe, "V2-134DC-TRACE[%d]: si=%04X spr=%02X dst_seg=%04X dst_off=%04X (writes ~0x2000 in shadow GS)\n",
                  _trace, si_s, spr_idx, dst_seg, dst_off);
      }
    }
}

// sub_16775 at its entry, after the frame checksum: ra = the return address of the flip, i.e. the loop that flipped.
void v2_probe_flip(GameState& g, void* ra) {
    // Localization probe: per-flip context — frame counter, the vsync
    // counter value about to gate sub_10130, and the current level. A diff
    // of two builds' traces shows the exact flip where the counts diverge.
    // Ring variant (V2_FLIPRING): env cached once, entries stored in memory,
    // dumped at exit — near-zero hot-path cost so the probe itself does not
    // shift the timing-sensitive count (the printf variant does: 1625→1631).
    static const bool on = dbg::is_set("V2_FLIPTRACE");
    if (on) {
        static long _ftn = 0;
        // the engine's game_frame: engine/engine.h
        v2_log(Log::Probe, "V2-FLIP[%ld] f=%d a39c=%04X lv=%04X ra=%p\n",   // ra = the loop that flipped (addr2line -e vikings)
                ++_ftn, g.eng.game_frame,
                g.vsync_count(), g.level(), ra);
    }
}
