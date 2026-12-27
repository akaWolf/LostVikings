// host.cpp — the engine's questions to the process (engine/host.h), answered by the process's devices.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <SDL2/SDL.h>
#include "engine/host.h"
#include "app/ui_service.h"
#include "engine/ds_hash.h"
#include "engine/engine.h"
#include "engine/input.h"
#include "headless/headless_main.h"
#include "presenter.h"
#include "render.h"
#include "v2_coop.h"
#include "v2_gamestate.h"
#include "v2_input_recorder.h"
#include "v2_main.h"
#include "v2_net.h"   // UX stage 8 step 3: the per-frame hash of the lockstep
#include "v2_render_funcs.h"
#include "v2_timing.h"
#include "app/log.h"
#include "engine/startup.h"   // v2_port_fatal

// ---------------------------------------------------------------------------------------------------------------------
// The tape (engine/host.h): the front engine's answers for a twin
// ---------------------------------------------------------------------------------------------------------------------
namespace {
const char* kind_name(uint8_t k) {
    switch (k) {
        case V2HostTape::KeysLatch: return "the frame's key latch";
        case V2HostTape::Key:       return "a latched key";
        case V2HostTape::KeyNow:    return "a key as it stands";
        case V2HostTape::Presses:   return "the presses of an input read";
        case V2HostTape::KeysHeld:  return "the keys held at an input read";
        case V2HostTape::PadPresses: return "another player's presses";
        case V2HostTape::PadHeld:   return "another player's held bits";
        default:                    return "?";
    }
}
// the front engine's answer goes onto the tape, when a twin follows
inline uint16_t answered(GameState& g, V2HostTape::Kind kind, uint16_t arg, uint16_t value) {
    if (g.eng.tape) g.eng.tape->put(kind, arg, value);
    return value;
}
}  // namespace
uint16_t V2HostTape::take(Kind kind, uint16_t arg, int frame) {
    if (rd >= q.size()) {
        char text[256];
        snprintf(text, sizeof text, "V2-TWIN: frame %d: the twin asks for %s (%04X) where the game asked nothing more — the two engines have parted",
                 frame, kind_name(kind), arg);
        v2_log_out(Log::Game, "%s\n", text);
        v2_port_fatal(text);
    }
    const Rec& r = q[rd++];
    if (r.kind != kind || r.arg != arg) {
        char text[320];
        snprintf(text, sizeof text, "V2-TWIN: frame %d: the twin asks for %s (%04X) where the game asked for %s (%04X) — the two engines have parted",
                 frame, kind_name(kind), arg, kind_name(r.kind), r.arg);
        v2_log_out(Log::Game, "%s\n", text);
        v2_port_fatal(text);
    }
    return r.value;
}

// ---------------------------------------------------------------------------------------------------------------------
// The keyboard
// ---------------------------------------------------------------------------------------------------------------------
// SDL spec-key snapshot — covers V2_ONLY where seg000 sub_12352 doesn't run.
// In test mode seg000 also takes snapshot at sub_12352 line 5623; both
// paths update the same buffer so worst case it's refreshed twice/frame.
// The answer is the character the keyboard has pending for this frame boundary — 100h | DOS scan, or 0 — which
// goes into the asking state's [28C] (the twin's as the game's).
void v2_host_keys_latch(GameState& g) {
    const uint16_t pend = g.eng.front ? answered(g, V2HostTape::KeysLatch, 0, sdl_spec_snapshot_latch())
                                      : g.eng.tape->take(V2HostTape::KeysLatch, 0, g.eng.game_frame);
    if (pend & 0x100) v2_mirror_int9_char(g, (uint8_t)(pend & 0xFF));
}

uint8_t v2_host_key(GameState& g, uint16_t spec_off) {
    if (!g.eng.front) return (uint8_t)g.eng.tape->take(V2HostTape::Key, spec_off, g.eng.game_frame);
    return (uint8_t)answered(g, V2HostTape::Key, spec_off, sdl_spec_get(spec_off));
}

uint8_t v2_host_key_now(GameState& g, uint16_t spec_off) {
    if (!g.eng.front) return (uint8_t)g.eng.tape->take(V2HostTape::KeyNow, spec_off, g.eng.game_frame);
#ifndef V2_ONLY
    return v2_mirror_key_now(spec_off);      // test mode: the original has looked at the key first (engine/input.h)
#else
    return (uint8_t)answered(g, V2HostTape::KeyNow, spec_off, sdl_spec_state_get(spec_off));
#endif
}

void v2_host_key_consumed(GameState& g, uint16_t spec_off) {
    if (!g.eng.front) return;                // the adapter's byte is the front engine's to clear
    sdl_spec_consumed(spec_off);
}

// Seq channel: in V2_ONLY the mirror of sub_12352 IS the world's only 12352 read —
// count it and drain/inject recorder events here, before the exchange
// (test mode does this in orig sub_12352; doing it in both would
// double-count). Also fixes V2_ONLY recording, which previously had
// no drain site at all (pending events flushed only at shutdown).
uint16_t v2_host_presses(GameState& g) {
    if (!g.eng.front) return g.eng.tape->take(V2HostTape::Presses, 0, g.eng.game_frame);
    v2_input_tick_12352();
    const uint16_t new_kd = sdl_input_press_edges.exchange(0, std::memory_order_relaxed);
    g_last_sub12352_new_keydowns = new_kd;
    return answered(g, V2HostTape::Presses, 0, new_kd);
}

// NOTE: input_keys is held-state tracker (KEYDOWN ORs, KEYUP clears).
uint16_t v2_host_keys_held(GameState& g) {
    if (!g.eng.front) return g.eng.tape->take(V2HostTape::KeysHeld, 0, g.eng.game_frame);
    return answered(g, V2HostTape::KeysHeld, 0, input_keys);
}

uint16_t v2_host_pad_presses(GameState& g, int player) {
    if (!g.eng.front) return g.eng.tape->take(V2HostTape::PadPresses, (uint16_t)player, g.eng.game_frame);
    return answered(g, V2HostTape::PadPresses, (uint16_t)player, v2_coop_press[player].exchange(0, std::memory_order_relaxed));
}

uint16_t v2_host_pad_held(GameState& g, int player) {
    if (!g.eng.front) return g.eng.tape->take(V2HostTape::PadHeld, (uint16_t)player, g.eng.game_frame);
    return answered(g, V2HostTape::PadHeld, (uint16_t)player, v2_coop_held[player]);
}

// Mirror orig sub_11080 word_30bbe clear (eip 0x10E5) on input_keys/input_keys_v2.
// These are m2c port SDL adapter held-state trackers — not present in orig DOS,
// but used by v2_input_intro_mask. Without this sync, held key across level
// transition leaks into v2_read_input_12352_iter via input_keys → dialog cmd 4 wait
// sees ax=0x8000 → edge fires on first iter → dialog auto-dismiss.
void v2_host_keys_clear(GameState& g) {
    if (!g.eng.front) return;                // the adapter's word is the front engine's to clear
    input_keys.store(0, std::memory_order_relaxed);
    input_keys_v2.store(0, std::memory_order_relaxed);
}

// №52: replay events must keep flowing INSIDE blocking loops too. The replay-determinism change
// moved the drain onto sdl_spec_snapshot_take (FRAME_BEGIN) — but a
// blocking loop never reaches FRAME_BEGIN, so due events piled up
// undrained, input_keys stayed frozen and BOTH sides (orig per-iter
// 12352 reads the same input_keys global) waited until max-frames.
// Every scenario whose replay tail crossed such a loop "passed" in
// silence (no compares ran past the freeze). Same game thread as the
// snapshot drain — the race-free invariant holds.
// V2_DRAIN_LOG tags the events this tick delivers "loop" (v2_input_recorder.cpp): a
// recording made by the game build before the read-then-tick order of these loops
// lands such an event one iteration later now — the tag tells which ones to move.
void v2_host_loop_keys(GameState& g, const char* site) {
    if (!g.eng.front) return;                // the replay is delivered once: to the adapters, which the front engine reads
    v2_replay_drain_in_loop = true; v2_replay_drain_site = site;
    v2_replay_drain_to_state();
    v2_replay_drain_in_loop = false; v2_replay_drain_site = nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------
// The display
// ---------------------------------------------------------------------------------------------------------------------
void v2_host_retrace_wait(GameState& g) {
    if (!g.eng.front) return;                // no display to keep pace with
#if defined(V2_ONLY) && !defined(HEADLESS)
    v2_tick_sleep();              // stage 6.3: single pacing source (v2_timing.h)
#elif defined(HEADLESS)
    // headless: no display → spin without pacing (the loop itself
    // generates the ticks). Tiny yield keeps the box responsive.
    SDL_Delay(0);
#else
    SDL_Delay(4);                 // test mode: faster verify
#endif
}

void v2_host_loop_wait(GameState& g) {
    if (!g.eng.front) return;
    v2_tick_sleep();  // stage 6.3: single pacing source
}

// Publish the DAC to the presenter on every dispatch tick — the DOS
// DAC legitimately changes mid-frame (red full-upload phase vs slot-0
// burst phase on the level-2 lift); one-snap-per-frame publishing turned
// that into hard 35 Hz flicker. See v2_publish_dac_palette (v2_render_funcs.cpp).
void v2_host_dac(GameState& g) {
    if (!g.eng.front) return;
    v2_publish_dac_palette();
}

// ---------------------------------------------------------------------------------------------------------------------
// The process
// ---------------------------------------------------------------------------------------------------------------------
void v2_host_service(GameState& g) {
    if (!g.eng.front) return;                // the menu and the options act on the game the process shows
    v2_ui_service(g);                  // UX stage 3: menu pause / options / debug tools
}

void v2_host_frame_limit(GameState& g) {
    if (!g.eng.front) return;                // the run is the front engine's
#ifdef HEADLESS
    // HEADLESS: enforce --max-frames timeout. Exit cleanly when reached.
    (void)g;
    headless_check_exit();
#elif defined(V2_ONLY)
    // The windowed game build stops at the same point as the headless builds — after the
    // third flip of frame N, or inside a blocking loop's iteration — instead of wherever the presenter thread's
    // check happened to catch the game thread (0..6 publishes of jitter in the tail of a replay).
    if (g_v2only_max_frames > 0 && g.eng.game_frame >= g_v2only_max_frames) v2_only_clean_exit("max-frames");
#else
    (void)g;
#endif
}

// UX stage 8 step 3: the lockstep's proof — every client hashes its DS at
// the same point of the same frame; the host compares (V2-NET-DESYNC).
void v2_host_frame_hash(GameState& g) {
    if (!g.eng.front) return;
    if (v2_net_active() && v2_net_synced()) {
        static uint8_t held[0x10000];
        v2_net_send_hash(g.eng.game_frame, v2_ds_hash(v2_game_segment(held)));
    }
}
