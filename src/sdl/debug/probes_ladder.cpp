// probes_ladder.cpp — V2_LADDER_TRACE / V2_LADDER_SNAP: the probes of the level-2 lift's palette saga (the DAC
// window 0x75..0x78, the rotating slot 0 of the palette animation, the palette-write requests), taken out of the
// functions they stood in. A closed investigation's instruments: env-gated, silent otherwise.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "debug/probes.h"
#include "app/log.h"
#include "app/lvx.h"           // v2_view_rows
#include "debug/dumps.h"
#include "debug/vars.h"
#include "engine/engine.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_render_funcs.h"

// A palette-write request (word_303DE = 4) is about to be raised; the sites:
//   1 sub_10fa0's fade loop, 2 sub_1450b, 3 sub_10f5d's fade-in loop, 4 sub_14590 (engine/palette.cpp).
void v2_probe_ladder_req4(int site) {
    static const bool _lr = dbg::is_set("V2_LADDER_TRACE");
    if(_lr){ v2_log(Log::Probe, "LADDER[f%d] req4-set @site%d\n", g_engine.game_frame, site);}
}

// The vsync mirror (v2_render_callback, sub_1797b) is about to dispatch on the palette request.
void v2_probe_ladder_vsync(GameState& g, uint16_t pal_mode) {
    // V2_LADDER_TRACE: which palette path serviced this vsync + the 0x75-0x78
    // window of BOTH source buffers (7F02 src / 8202 out) at that moment.
    {
        static const bool _lt2 = dbg::is_set("V2_LADDER_TRACE");
        if (_lt2 && pal_mode != 0) {
            uint8_t h7[12], h8[12];
            const uint8_t* p7 = g.bytes(DS_PAL_SRC + 0x75 * 3, 12, h7);
            const uint8_t* p8 = g.bytes(DS_PAL_OUT + 0x75 * 3, 12, h8);
            v2_log(Log::Probe, "LADDER[f%d] req=%u 7F02:%02X%02X%02X.%02X%02X%02X.%02X%02X%02X.%02X%02X%02X 8202:%02X%02X%02X.%02X%02X%02X.%02X%02X%02X.%02X%02X%02X\n",
                g.eng.game_frame, pal_mode,
                p7[0],p7[1],p7[2],p7[3],p7[4],p7[5],p7[6],p7[7],p7[8],p7[9],p7[10],p7[11],
                p8[0],p8[1],p8[2],p8[3],p8[4],p8[5],p8[6],p8[7],p8[8],p8[9],p8[10],p8[11]);
        }
    }
}

// The DAC is published to the presenter (v2_publish_dac_palette).
void v2_probe_ladder_publish(void) {
    // V2_LADDER_TRACE: log each publish with the 0x77 window byte — proves
    // the per-tick publish carries BOTH intra-frame phases to the presenter.
    { static const bool _lp = dbg::is_set("V2_LADDER_TRACE");
      if (_lp) { 
        v2_log(Log::Probe, "LADDER[f%d] PUBLISH 77=%02X%02X%02X\n", g_engine.game_frame,
            g_engine.video.dac[0x77*3], g_engine.video.dac[0x77*3+1], g_engine.video.dac[0x77*3+2]); } }
}

// The palette cycle (sub_101be) at its entry, past the console tick gate.
void v2_probe_ladder_cycle_enable(GameState& g) {
    // V2_LADDER_TRACE=1 (level2 ladder saga): log every pal_anim enable-mask
    // change + every slot rotation with frame numbers. Env-gated.
    static const bool _lt = dbg::is_set("V2_LADDER_TRACE");
    if (_lt) {
        static uint8_t prev_en = 0xFF;
        uint8_t en = g.pal_anim_en_b();
        if (en != prev_en) {
            v2_log(Log::Probe, "LADDER[f%d] enable %02X->%02X timers=%02X %02X %02X %02X %02X %02X %02X %02X\n",
                g.eng.game_frame, prev_en, en,
                g.byte(DS_PAL_ANIM_TIMER), g.byte(1+DS_PAL_ANIM_TIMER), g.byte(2+DS_PAL_ANIM_TIMER), g.byte(3+DS_PAL_ANIM_TIMER),
                g.byte(4+DS_PAL_ANIM_TIMER), g.byte(5+DS_PAL_ANIM_TIMER), g.byte(6+DS_PAL_ANIM_TIMER), g.byte(7+DS_PAL_ANIM_TIMER));
            prev_en = en;
        }
    }
}

// The palette cycle: slot si's timer has run out, its entries are about to rotate.
void v2_probe_ladder_cycle_rot(GameState& g, int16_t si, uint8_t cur_idx, uint8_t end_idx) {
    static const bool _lt = dbg::is_set("V2_LADDER_TRACE");
    if (_lt) {
        static int _rc[8] = {0};
        if (_rc[si] < 8 || si == 0)
            v2_log(Log::Probe, "LADDER[f%d] slot%d ROT cur=%02X end=%02X en=%02X lut=%02X (#%d)\n",
                g.eng.game_frame, si, cur_idx, end_idx,
                g.pal_anim_en_b(), g.byte((uint16_t)(si - LUT_BYTE_OR)), ++_rc[si]);
    }
}

// The frame's begin once the frame is counted: the snapshots of the listed frames.
void v2_probe_ladder_snap(void) {
    // V2_LADDER_SNAP=<frame>[,<frame>...]: dump the v2 render buffer + DAC
    // as a PPM at each listed frame (and frame+1) — visual check which
    // pixels use 0x75-0x78; UX stage 1 uses the list form for the scene
    // choreography strips (one run per scene instead of one per frame).
    {
        static int snapf[32];
        static int nsnap = -1;
        if (nsnap < 0) {
            nsnap = 0;
            if (const char* e = dbg::var("V2_LADDER_SNAP")) {
                for (const char* p = e; *p && nsnap < 32; ) {
                    int v = atoi(p);
                    if (v > 0) snapf[nsnap++] = v;
                    while (*p && *p != ',') p++;
                    if (*p == ',') p++;
                }
            }
        }
        bool snap_now = false;
        for (int i = 0; i < nsnap; i++)
            if (g_engine.game_frame == snapf[i] || g_engine.game_frame == snapf[i] + 1) snap_now = true;
        if (snap_now) {
            char fn[512]; dbg::dump_path(fn, sizeof(fn), "ladder_f%d.ppm", g_engine.game_frame);
            if (v2_dbg_dump_frame_ppm(fn)) {
                // raw index map alongside (visual index forensics)
                char fn2[512]; dbg::dump_path(fn2, sizeof(fn2), "ladder_f%d.idx", g_engine.game_frame);
                FILE* f2 = fopen(fn2, "wb");
                if (f2) { fwrite(g_engine.frame.render_buf, 1, 320 * v2_view_rows(), f2); fclose(f2); }   // UX stage 9: 176/200/224 rows
                // index histogram of the 0x75-0x78 range for the same frame
                int cnt[4] = {0,0,0,0};
                for (int i = 0; i < 320 * v2_view_rows(); i++) {
                    uint8_t c = g_engine.frame.render_buf[i];
                    if (c >= 0x75 && c <= 0x78) cnt[c - 0x75]++;
                }
                v2_log(Log::Probe, "LADDER-SNAP[f%d] %s px75=%d px76=%d px77=%d px78=%d\n",
                    g_engine.game_frame, fn, cnt[0], cnt[1], cnt[2], cnt[3]);
            }
        }
    }
}

// The frame's begin once the frame is counted: the slot LUT, the count of the window's pixels, the DAC window.
void v2_probe_ladder_frame(void) {
    // V2_LADDER_TRACE: watch the slot bit-LUT at ds:0x93BC (8 bytes) — the
    // per-slot gate byte ANDed with the enable mask; level data loads it and
    // the switch script is suspected to rewrite slot 0's byte.
    {
        static const bool _lw = dbg::is_set("V2_LADDER_TRACE");
        if (_lw) {
            static uint8_t prev[8]; static int primed = 0;
            uint8_t lut_held[8];
            const uint8_t* lut = g_game.bytes(0x93BC, 8, lut_held);
            if (!primed || memcmp(prev, lut, 8) != 0) {
                v2_log(Log::Probe, "LADDER[f%d] LUT93BC = %02X %02X %02X %02X %02X %02X %02X %02X%s\n",
                    g_engine.game_frame, lut[0],lut[1],lut[2],lut[3],lut[4],lut[5],lut[6],lut[7],
                    primed ? "" : " (first)");
                memcpy(prev, lut, 8); primed = 1;
            }
        }
    }
    // V2_LADDER_TRACE: per-frame count of on-screen pixels using indices
    // 0x75-0x78 — locates the object the slot-0 window actually paints.
    {
        static const bool _pc = dbg::is_set("V2_LADDER_TRACE");
        if (_pc) {
            int n = 0;
            for (int i = 0; i < 320 * 200; i++)
                if (g_engine.frame.render_buf[i] >= 0x75 && g_engine.frame.render_buf[i] <= 0x78) n++;
            static int prev_n = -1;
            if ((n > 50) != (prev_n > 50) || (n > 50 && (g_engine.game_frame % 200) == 0))
                v2_log(Log::Probe, "LADDER[f%d] px7578=%d\n", g_engine.game_frame, n);
            prev_n = n;
        }
    }
    // V2_LADDER_TRACE: watch the DAC range 0x75..0x78 (the backward-rotating
    // slot-0 window suspected to be the level2 ladder) — log on change.
    {
        static const bool _ldt = dbg::is_set("V2_LADDER_TRACE");
        if (_ldt) {
            static uint8_t prev[12];
            static int primed = 0;
            if (memcmp(prev, g_engine.video.dac + 0x75 * 3, 12) != 0) {
                const uint8_t* d = g_engine.video.dac + 0x75 * 3;
                v2_log(Log::Probe, "LADDER[f%d] DAC75-78 = %02X%02X%02X %02X%02X%02X %02X%02X%02X %02X%02X%02X%s\n",
                    g_engine.game_frame, d[0],d[1],d[2],d[3],d[4],d[5],d[6],d[7],d[8],d[9],d[10],d[11],
                    primed ? "" : " (first)");
                memcpy(prev, d, 12); primed = 1;
            }
        }
    }
}
