// probes_frame.cpp — the probes of the frame's begin, taken out of v2_phase_frame_begin: the hardware-watchpoint
// channel of the writer hunts, the phase map for scenario authoring, the serializer's roundtrip on the live DS and
// the two iron invariants of the shadow image. Each is env-gated but the invariants, which every frame checks; they
// listen at the points of the frame's begin (debug/watch.cpp, v2_watch_frame_begin).
// Below them, the probes taken out of the frame loop's other functions (engine/loop.cpp): the vsync wait's entry, a
// level transition's begin, the command queue at the post-VM phase, a blocking loop's tick, the viking switch
// loop's palette pass.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "debug/probes.h"
#include "app/log.h"
#include "debug/dumps.h"
#include "debug/vars.h"
#include "engine/engine.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/video.h"
#include "headless/headless_dump.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_render_funcs.h"   // v2_m2c_base, v2_current_ds_val
#include "verify/watch.h"      // v2_verify_orig_frame: the original's frame of the post-VM records (0 in the game)

// The frame's begin at its entry.
void v2_probe_hw_wp_channel(void) {
    // (VI.1) generic HW-watchpoint channel: V2_WP_DS=<hex-offset> arms the
    // REAL DS byte once (writer hunt: samples log store IP + symbol); the
    // drain below prints them. One-shot tool, env-gated, zero cost when off.
    {
        static int wp_state = -1;   // -1 unparsed, 0 off, 1 armed
        if (wp_state < 0) {
            const char* e = dbg::var("V2_WP_DS");
            wp_state = 0;
            if (e && *e && v2_vm_real_ds_ptr) {
                unsigned off = (unsigned)strtoul(e, nullptr, 16) & 0xFFFF;
                static char lbl[32];
                snprintf(lbl, sizeof(lbl), "real_ds[0x%04X]", off);
                v2_hw_wp_arm(v2_vm_real_ds_ptr + off, lbl);
                wp_state = 1;
            }
            // stage-4 writer hunt: V2_WP_SHADOW=<hex-offset> — same channel,
            // SHADOW DS byte (the evac image). Reuses the single HW slot.
            const char* e2 = dbg::var("V2_WP_SHADOW");
            if (!wp_state && e2 && *e2) {
                unsigned off = (unsigned)strtoul(e2, nullptr, 16) & 0xFFFF;
                v2_hw_wp_arm_ds((uint16_t)off);
                wp_state = 1;
            }
        }
        if (wp_state == 1) v2_hw_wp_drain();
    }
}

// The frame's begin once the frame is counted (the engine's game_frame is this frame's).
void v2_probe_phase_log(void) {
    // Phase map for scenario authoring: V2_PHASE_LOG=1 prints the
    // frame counter + the phase-defining DS words every 50 frames, so a
    // synthetic .inp can target exact game phases instead of guessing.
    {
        static const bool phase_log = dbg::is_one("V2_PHASE_LOG");
        if (phase_log && (g_engine.game_frame % 50) == 0) {
            const GameState& g = g_game;
            v2_log(Log::Probe,
                "V2-PHASE: frame=%d 25CF=%02X 25BA=%02X 3CC=%04X 25C9=%04X 3B8=%04X 447=%04X\n",
                g.eng.game_frame, g.byte(0x25CF), g.byte(0x25BA),
                g.game_mode_ac(), g.level_load(),
                g.input_edges(), g.quit_mode());
        }
    }
}

// The frame's begin before the sequencer's pump.
void v2_probe_gs_roundtrip(void) {
    // Phase D step 1: GameState serializer roundtrip on the live shadow DS
    // (V2_GS_ROUNDTRIP=1). Every frame: DS -> typed struct -> DS' must be
    // byte-identical — proves field encodings + coverage on real data.
    {
        static const bool gs_rt = dbg::is_one("V2_GS_ROUNDTRIP");
        if (gs_rt) {
            static uint8_t held[0x10000];
            const uint8_t* const seg = v2_game_segment(held);   // the game's state as 64 KB: its image, or its fields gathered
            // one-shot live-DS dump for carve research (V2_GS_DUMP_DS=<path>)
            static int dumped = 0;
            static const char* const df = dbg::var("V2_GS_DUMP_DS");
            static const int dumpf = dbg::num_if_set("V2_GS_DUMP_FRAME", 300);
            if (df && !dumped && g_engine.game_frame >= dumpf) {
                FILE* f = fopen(df, "wb");
                if (f) { fwrite(seg, 1, 0x10000, f); fclose(f); dumped = 1; }
            }
            // named-field text snapshot (V2_GS_DUMP_TEXT=<path>), same pacing
            static int tdumped = 0;
            static const char* const tf = dbg::var("V2_GS_DUMP_TEXT");
            if (tf && !tdumped && g_engine.game_frame >= dumpf) {
                v2_gs_dump_text(seg, tf);
                tdumped = 1;
            }
            char tag[32]; snprintf(tag, sizeof(tag), "f%d", g_engine.game_frame);
            int gs_diffs = v2_gs_roundtrip_check(seg, tag);
#ifdef HEADLESS
            // canon: a serializer identity break is a divergence, not a log line
            if (gs_diffs > 0) {
                char buf[64]; snprintf(buf, sizeof(buf), "%d roundtrip byte diffs", gs_diffs);
                headless_dump_divergence("gs-roundtrip", g_engine.game_frame, buf);
            }
#else
            (void)gs_diffs;
#endif
        }
    }
}

// The frame's begin after the sequencer's pump.
void v2_probe_gs_invariants(void) {
    // Semantic GameState invariants on the shadow image —
    // catches corruption classes byte-diff only shows post-factum. Iron
    // ones only (each proven by construction):
    //   (a) the three VGA page roles are a permutation of {0,0x34,0x68};
    //   (b) the command-buffer cursors keep read <= write (108a5 resets
    //       both to 0; write grows, read chases).
    {
        const GameState& g = g_game;
        uint16_t p1 = g.page_draw();
        uint16_t p2 = g.page_shown();
        uint16_t p3 = g.page_bg();
        uint16_t lo = p1 < p2 ? (p1 < p3 ? p1 : p3) : (p2 < p3 ? p2 : p3);
        uint16_t hi = p1 > p2 ? (p1 > p3 ? p1 : p3) : (p2 > p3 ? p2 : p3);
        uint16_t mid = (uint16_t)(p1 ^ p2 ^ p3 ^ lo ^ hi);
        bool pages_ok = (lo == 0 && mid == 0x34 && hi == 0x68);
        uint16_t crd = g.cmd_read();
        uint16_t cwr = g.cmd_write();
        bool cmd_ok = (crd <= cwr);
        if (!pages_ok || !cmd_ok) {
            fprintf(stderr, "V2-GSINV-DIVERGE[f%d]: pages=%04X/%04X/%04X%s cmd=%04X..%04X%s\n",
                    g.eng.game_frame, p1, p2, p3, pages_ok ? "" : " BAD",
                    crd, cwr, cmd_ok ? "" : " BAD");
#ifdef HEADLESS
            headless_dump_divergence("gs-invariant", g.eng.game_frame,
                                     pages_ok ? "cmd cursor order" : "page role permutation");
#endif
        }
    }
}

// sub_10130 (the vsync wait) at its entry.
void v2_probe_flip_wait(GameState& g) {
    // Localization probe: entry counter value = deterministic iteration
    // count of this wait (v2_render_callback DECs once per loop pass).
    static const bool on = dbg::is_set("V2_FLIPTRACE");
    if (on) {
        static long _wn = 0;
        // the engine's game_frame: engine/engine.h
        v2_log(Log::Probe, "V2-WAIT[%ld] f=%d a39c=%04X\n",
                ++_wn, g.eng.game_frame, g.vsync_count());
    }
}

// V2_SNAP_WAIT=1: the frame shown during the FIRST dialog / viking-switch wait goes to ladder_wait.ppm in the dumps'
// directory (debug/dumps.h; the password box at a level start sits in this wait; V2_LADDER_SNAP cannot see it — the
// per-frame counter does not advance here).
void v2_probe_wait_begin(GameState& g) {
#ifdef V2_ONLY
    static int _sw = -1;
    if (_sw < 0) _sw = dbg::has_value("V2_SNAP_WAIT") ? 1 : 0;
    if (_sw == 1) { char fn[512]; v2_do_render(g); v2_dbg_dump_frame_ppm(dbg::dump_path(fn, sizeof fn, "ladder_wait.ppm")); _sw = 2; }
#else
    (void)g;
#endif
}

// sub_10138's way into a level: a transition begins.
void v2_probe_transition_entry(GameState& g, uint16_t buttons) {
    { static int _vt = 0;
      if (++_vt <= 10)
        v2_log(Log::Probe, "V2-TRANS-ENTRY[%d]: pre=%d post=%d rec=%d buttons=%04X cur_lv=%04X next_lv=%04X\n",
            _vt, g.eng.game_frame, g.eng.post_vm_iter, v2_verify_orig_frame(), buttons,
            g.level(), g.level_load());
    }
}

// The post-VM phase at its entry, after the phase snapshot's compare.
void v2_probe_cmdq_post_vm(void) {
    // Forensics (V2_CMDQ_LOG=1): post-VM cmd-queue pointers of BOTH worlds.
    {
        static const bool _cq = dbg::is_set("V2_CMDQ_LOG");
        if (_cq && v2_m2c_base && v2_current_ds_val) {
            uint8_t* rds = v2_m2c_base + ((uint32_t)v2_current_ds_val << 4);
            v2_log(Log::Probe, "CMDQ-POSTVM[f%d]: orig wr=%04X rd=%04X | v2 wr=%04X rd=%04X\n",
                    g_engine.game_frame,
                    v2gs(rds).cmd_write(), v2gs(rds).cmd_read(),
                    g_game.cmd_write(), g_game.cmd_read());
        }
    }
}

// A blocking loop's tick (v2_blocking_loop_tick), the frame counter bumped.
void v2_probe_loop_tick(const char* site) {
    { static const bool on = dbg::is_set("V2_DRAIN_LOG");
      if (on) v2_log(Log::Probe, "LOOPTICK f=%d %s\n", g_engine.game_frame, site); }   // the counter this tick produced
}

// The viking switch loop, before its call of sub_101be.
void v2_probe_101be_viking_switch(GameState& g) {
    // ROOT-CAUSE diag: tag this callsite (viking switch loop, mirror of eip 0x0174).
    { static int _vc = 0; _vc++;
      if (g.pal_anim_en_b() != 0 && _vc <= 300) {
        v2_log(Log::Probe, "V2-101BE-VSW[#%d] 2583=%02X cnt[0..7]=%02X %02X %02X %02X %02X %02X %02X %02X\n",
            _vc, g.pal_anim_en_b(),
            g.pal_anim_timer_bytes()[0], g.pal_anim_timer_bytes()[1], g.pal_anim_timer_bytes()[2], g.pal_anim_timer_bytes()[3],
            g.pal_anim_timer_bytes()[4], g.pal_anim_timer_bytes()[5], g.pal_anim_timer_bytes()[6], g.pal_anim_timer_bytes()[7]);
      }
    }
}
