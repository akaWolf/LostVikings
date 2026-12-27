// input.cpp — the input words: the read of sub_12352, the keyboard's mirror on the shadow DS, the demo input.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <mutex>
#include <vector>
#include "engine/input.h"
#include "debug/probes.h"
#include "engine/engine.h"
#include "engine/fntest.h"
#include "engine/host.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/watch.h"
#include "engine/words.h"
#include "render.h"
#include "v2_coop.h"   // UX stage 8: per-player input words / active vikings (inert with one player)
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_input_recorder.h"
#include "v2_orig.h"
#include "v2_render_funcs.h"

uint16_t v2_input_snapshot = 0; // snapshot of input_keys taken by seg000 after orig sub_12352

// Phase 1: render thread directly writes word_30bbe (ds:0x86DE) — mirrors orig
// DOS INT 9 ISR semantics. Atomic update to:
//   - real DS (via m2c::m.word_30bbe in render.cpp)
//   - ALL stored phase snapshots at 0x86DE (test mode's listener of v2_watch_input_bit:
//     v2_patch_all_snaps_input, verify/psnap.cpp — see the "Variant D" comment near v2_psnap_ds)
// and the shadow DS at 0x86DE follows at the game thread's next phase (v2_shadow_input_apply below).
//
// Implementation note: render thread writes are ISR-instant
// for game thread (sub_12352's `OR ax, word_30bbe` sees update immediately),
// while snapshot patching keeps verify infrastructure consistent.

// Render thread reads shadow word_288AC (intro mode flag) without locking —
// brief read of single uint16_t is atomic on x86. Used by render thread KEYDOWN
// handler to mirror orig INT9 ISR intro dispatch (eip 0x6458 CMP word_288AC, 0x8000).
uint16_t v2_shadow_word_288ac() {
    return g_game.game_mode_ac();
}

// The two writers below are called from the window's thread — test mode's own window, at a live key; the replays
// and the game build do not come here. The game's state is the game thread's: the window's thread only says what
// the key did to the word, and the game thread stores it at its next phase (v2_shadow_input_apply, from
// v2_run_phase) — through the state's accessor, the carrier's member and the image alike. (They stored into the
// image's word themselves, atomically: the member beside it was not told, and the frame's check of the carrier
// against the image ended the run at the first live key outside the demo, where nothing rewrites the word in the
// same frame.) The mirror's own input read does not wait for it: in test mode it takes the original's latched
// word (v2_input_snapshot).
namespace {
struct ShadowInputOp { uint16_t bit; bool set; };
std::mutex g_shadow_input_mutex;
std::vector<ShadowInputOp> g_shadow_input_ops;      // in the order the window's thread made them
std::atomic<int> g_shadow_input_pending{0};         // how many wait: the game thread looks here first
void shadow_input_post(uint16_t bit, bool set) {
    std::lock_guard<std::mutex> lk(g_shadow_input_mutex);
    g_shadow_input_ops.push_back({bit, set});
    g_shadow_input_pending.store((int)g_shadow_input_ops.size(), std::memory_order_release);
}
}  // namespace
void v2_shadow_input_or(uint16_t bit) {
    if (!bit) return;
    shadow_input_post(bit, true);
    v2_watch_input_bit(bit, true);
}
void v2_shadow_input_and_not(uint16_t bit) {
    if (!bit) return;
    shadow_input_post(bit, false);
    v2_watch_input_bit(bit, false);
}
// The game thread: what the window's thread reported since the last call goes into the keyboard word, in its
// order — an OR for a key down, an AND-NOT for a key up, as the original's INT 9 handler does to word_30BBE
// (seg000 647Bh / 648Eh).
void v2_shadow_input_apply(GameState& g) {
    if (g_shadow_input_pending.load(std::memory_order_acquire) == 0) return;
    std::vector<ShadowInputOp> ops;
    {
        std::lock_guard<std::mutex> lk(g_shadow_input_mutex);
        ops.swap(g_shadow_input_ops);
        g_shadow_input_pending.store(0, std::memory_order_release);
    }
    for (const ShadowInputOp& op : ops)
        g.input_accum(op.set ? (uint16_t)(g.input_accum() | op.bit) : (uint16_t)(g.input_accum() & (uint16_t)~op.bit));
}

// The keys sub_10350 asks for — F10, Alt, X, Q — go from the port's keyboard into the bytes its INT 9 handler would keep.
// The game takes them in v2_quit_keys_10350; in test mode the original's sub_10350 takes its own and has the mirror's taken
// right there, before it goes on: the question comes, as V2_PHASE_PW_ENTRY_F10, from inside the same call. Both read the
// frame-frozen snapshot (sdl_spec_snap, a copy: sdl_spec_snapshot_take) — the same value on both sides, no race with a
// KEYUP between the reads.
void v2_quit_keys_taken(GameState& g) {
    g.key_f10_b(v2_host_key(g, DS_KEY_F10));
    V2_WRITE_91A4_SHAD(g, v2_host_key(g, DS_KEY_ALT), "v2:sub_10350");
    g.key_x_b(v2_host_key(g, DS_KEY_X));
    g.key_q_b(v2_host_key(g, DS_KEY_Q));
}

// Unified input read for inline sub_12352 sites. In V2_ONLY: reads live input_keys
// via v2_input_intro_mask (handles intro mode word_288ac=0x8000). In test mode:
// reads v2_input_snapshot atomic set by orig sub_12352 (synchronized with orig).
// Without this helper, V2_ONLY sites read v2_input_snapshot=0 → writes shadow[0x3BA]=0
// → next viking switch/dialog wait sees fake "newly pressed" → double-press bug.
uint16_t v2_input_or(GameState& g, uint16_t ax_prev) {
#ifdef V2_ONLY
    // The game build: the keyboard word of the DS (word_30bbe, ds:86DE). The game thread alone writes it there —
    // the demo input's tick, the level load's clear, a script; the window's thread does not (its writers above are
    // test mode's), and the keys held reach the game through input_keys at the read (v2_read_input_12352_iter).
    // No press_snap: tap delivery is new_kd-based in v2_read_input_12352_iter.
    return ax_prev | g.input_accum();
#else
    return ax_prev | v2_input_snapshot;
#endif
}

// SDL replacement for orig int 9 ISR's effect on word_30bbe (ds:0x86DE).
// Original ISR (seg000_6440_proc):
//   - Normal mode (word_288ac != 0x8000): KEYDOWN OR's per-scancode input bit
//     into word_30bbe; KEYUP clears it. Game reads word_30bbe in sub_12352.
//   - Intro mode (word_288ac == 0x8000, eip 0x651F): non-spec key → MOV
//     word_30bbe = 0xFFFF (any-key edge signal). Movement keys do NOT leak
//     into game during intro.
// Our SDL handler doesn't have ISR; this helper applies the equivalent
// transformation to the OR'd `ax` value at the read point.
//
// Called from:
//   - seg000.cpp sub_12352 at eip 0x2363 (test mode orig executor)
//   - engine/loop.cpp v2_phase_pre_vm input read (V2_ONLY mode)
// Both reach the same read site at most once per frame, so the handler's state — the keys of the last read
// and the sticky signal, `ik` — evolves consistently within a single binary: the game build's read hands in its
// engine's (Engine::intro_keys), test mode's original the one below.
Engine::IntroKeys v2_orig_intro_keys;   // test mode: the original's world asks through seg000's sub_12352
uint16_t v2_input_intro_mask(Engine::IntroKeys& ik, uint16_t prev_ax_or, uint16_t word_288ac, uint16_t input) {
    uint16_t& prev_intro_keys = ik.prev;
    bool&     intro_signal_sticky = ik.sticky;
    // press_snap removed: it OR'd a consumed press into the LEVEL word
    // for a whole extra frame. Taps are delivered by the draining sub_12352
    // call itself (new_kd OR at both call sites).
    if (word_288ac != GAME_MODE_DEMO) {
        prev_intro_keys = 0;
        intro_signal_sticky = false;
        return prev_ax_or | input;
    }
    // INTRO MODE replication of orig INT9 ISR (eip 0x64CA dispatch + 0x651F
    // default). Orig: ANY keyboard event in intro sets word_30bbe = 0xFFFF
    // unconditionally, sticky until sub_11080 level reload clears it.
    // Brief tap (KEYDOWN+KEYUP entirely between intro_mask calls) handled
    // by render thread directly: when word_288AC == 0x8000, KEYDOWN writes
    // word_30bbe = 0xFFFF synchronously (atomic), matching orig INT9 sync
    // behavior exactly. See render.cpp KEYDOWN handler.
    if (input != prev_intro_keys) intro_signal_sticky = true;
    prev_intro_keys = input;
    if (intro_signal_sticky) return prev_ax_or | 0xFFFF;
    return prev_ax_or | input;
}
[[maybe_unused]] static uint16_t v2_word30BBE_snapshot = 0; // snapshot of word_30BBE at barrier sync point

// Mirror of the orig INT9 line eip 0x647F-0x6483 —
//   ax = ds:[si-0x7198] (si = scancode*2); word_2876C = ax.
// Fired from the SDL KEYDOWN handler for EVERY key press (typematic repeats
// included — DOS hardware repeat re-sent make codes, and the password
// bytecode polls/clears ds:0x028C per character). The LUT itself is the
// ORIGINAL static table read from DS (letters/digits → ASCII, ENTER/SPACE →
// 0x81, non-character keys → 0), never hardcoded here.
void v2_mirror_int9_char(GameState& g, uint8_t dos_scan) {
    uint16_t off = (uint16_t)((uint16_t)(dos_scan * 2) - 0x7198);
    {
        uint16_t val = g.word(off);
        g.last_char(val);
    }
#ifndef V2_ONLY
    if (v2_m2c_base && v2_current_ds_val) {
        uint8_t* rds = v2_m2c_base + ((uint32_t)v2_current_ds_val << 4);
        v2gs(rds).last_char(ld16u(rds + off));
    }
#endif
}

// sub_16528 (seg000): Save/set INT 9h keyboard handler. Verified with seg000 lines 13939-13956.
// INT(0x21, ax=0x3509); → get INT 9 vector → saves to cs:word_16436 (offset), cs:word_16438 (segment)
// INT(0x21, ax=0x2509, dx=0x6440); → set INT 9 to our handler at cs:0x6440
// DS writes: NONE — saves to CS segment temporaries.
// For v2: SDL handles keyboard input via SDL_GetKeyboardState.
[[maybe_unused]] static void v2_int9_install_16528(GameState& /*g*/) {
    // INT(0x21, ax=0x3509);  // DOS: get interrupt vector 9h (keyboard) → es:bx
    // cs:word_16436 = bx;    // save original handler offset
    // cs:word_16438 = es;    // save original handler segment
    // INT(0x21, ax=0x2509, ds=cs, dx=0x6440); // DOS: set INT 9 to our handler
}

// sub_12345 (eips 0x2345..0x2351): input state clear.
void v2_input_clear_12345(GameState& g) {
    g.input_keys(0);   // word_28896
    g.input_edges(0);  // word_28898
}

// Helper: replicate orig sub_12352 input read into shadow DS.
// orig sub_12352:
//   ax = 0
//   if [86DA] != 0: call sub_12ef8 (replay), ax = [86DC]
//   ax |= [86DE]                         // accumulated transitions
//   ax |= input_keys / v2_input_snapshot // SDL keyboard state
//   ds:[03B6] = ax                       // current input
//   ds:[03B8] = (ax ^ ds:[03BA]) & ax    // newly pressed (edge-trigger)
//   ds:[03BA] = ax                       // previous frame
void v2_read_input_12352_iter(GameState& g) {
    // SDL adapter compensation mirror — see seg000 sub_12352 comment:
    // single-delivery, no cross-frame latch. new_kd forces the prev word so
    // the edge fires in THIS call, and is OR'd into this call's ax below.
    uint16_t new_kd;
    {
#ifdef V2_ONLY
        // The game build: this mirror IS the world's only 12352 read — the recorder counts it and delivers what
        // is due at it, then the taps since the last read are taken (engine/host.h v2_host_presses).
        new_kd = v2_host_presses(g);
#else
        // test mode: orig sub_12352 drained press_edges and stashed the
        // value — shadow must force the SAME bits on its own prev copy.
        if (v2_fntest_keys.on) {      // ... but a unit's case, which gives every call its keys (v2_orig.h)
            const uint16_t mode = g.game_mode_ac(), bits = v2_fntest_next_keys();
            if (v2_fntest_keys.over) need_quit = true;
            g_last_sub12352_new_keydowns = bits;
            v2_input_snapshot = (uint16_t)(v2_input_intro_mask(g.eng.intro_keys, g.input_accum(), mode, 0) | (mode != GAME_MODE_DEMO ? bits : 0));
        }
        new_kd = g_last_sub12352_new_keydowns;
#endif
        if (new_kd) {
            g.input_prev(g.input_prev() & ((uint16_t)~new_kd));
        }
    }
#ifdef V2_ONLY
    // V2_ONLY: orig sub_12352 doesn't run → v2_input_snapshot stays 0.
    // Read SDL keyboard state directly via intro-mask helper (same as
    // v2_game_loop_pre_vm V2_ONLY branch). Without this, viking switch
    // wait loop never sees keypress → dialog stuck forever.
    //
    // NOTE: the keys held are the adapter's held-state tracker (KEYDOWN ORs, KEYUP clears).
    // v2_load_level_11080 clears input_keys/input_keys_v2 in sync with shadow_30bbe
    // (orig sub_11080 eip 0x10E5 clears word_30bbe). Without that sync, a
    // held key across level transition would inject stale held state into
    // dialog cmd 4 wait → instant auto-dismiss. See v2_load_level_11080 (engine/level.cpp).
    uint16_t ax = 0;
    if (g.joystick_present() != 0)
        ax = g.input_joy();
    ax |= g.input_accum();
    uint16_t w288ac = g.game_mode_ac();
    ax = v2_input_intro_mask(g.eng.intro_keys, ax, w288ac, v2_host_keys_held(g));
    // Tap delivery — same OR as the orig call site (normal mode only).
    if (w288ac != GAME_MODE_DEMO) ax |= new_kd;
#else
    // Test mode: orig sub_12352 already folded the replay word (word_30bbc /
    // 0x86DC), word_30bbe (0x86DE) and intro_mask(input_keys) into its final ax
    // and latched it verbatim into v2_input_snapshot (seg000 eip 0x2367, the
    // instruction right before `MOV word_28896, ax`). So v2_input_snapshot IS
    // orig's word_28896 — use it directly.
    //
    // The previous code re-derived ax from shadow[0x86DA/DC/DE] and only THEN
    // OR'd v2_input_snapshot. That re-read word_30bbe (0x86DE), which the render
    // thread updates asynchronously on each SDL/replay KEYDOWN. A key edge (e.g.
    // 0x8000 Enter) landing between orig's latch and v2's read made v2's 0x03B6
    // carry a bit orig's didn't — an intermittent current_input divergence
    // (an input-layer race; surfaced as a flaky intro.inp PSNAP fail at
    // PRE_VM_END). word_30bbe is already inside v2_input_snapshot, so the re-read
    // was both redundant and racy.
    uint16_t ax = v2_input_snapshot;
#endif
    g.input_keys(ax);
    uint16_t prev = g.input_prev();
    g.input_edges((ax ^ prev) & ax);
    g.input_prev(ax);
#ifdef V2_ONLY
    v2_coop_read_inputs(g);                        // UX stage 8: the words of players 2..3 for this read
    v2_probe_input_read(g, ax, prev, new_kd);      // V2_INPUT_LOG=1: every read of this mirror
#endif
}

// sub_12d72: demo input record/replay tick. ds:0x3CC = mode. Positive →
// no-op. 0x8000/0x8002 → replay: INPUT_ESC held ([3B6]) poisons [3CE]/[3D0]
// to 0xFFFF; while [3CE]!=0: DEC + OR [86DE]|=[3D0]; else pop a (keys,count)
// pair from the [2191]-queue ([86DE]=[3D0]=keys, [3CE]=count-1, head+=4).
// Other negative → record: [3CE]==0 seeds [3D0]=[3B6],[3CE]=1; same keys →
// [3CE]++; changed → flush: BOTH stores hit [bx+0x2191] (orig does NOT
// reload bx after the head+=2 — the counter overwrites the keys word; exact
// original behavior, replicated bit-for-bit), head+=4, reseed.
void v2_demo_input_12d72(GameState& g) {
    int16_t ax = (int16_t)g.game_mode_ac();
    if (ax >= 0) {
        // locret_12dc3: no transition active
    } else if (ax == (int16_t)GAME_MODE_DEMO || ax == (int16_t)GAME_MODE_REPLAY) {
        // loc_12dd2: replay path
        if (g.input_keys() & INPUT_ESC) {
            g.demo_count(0xFFFF);
            g.demo_keys(0xFFFF);
        }
        if (g.demo_count() != 0) {
            g.demo_count((uint16_t)(g.demo_count() - 1));
            g.input_accum(g.input_accum() | g.demo_keys());
        } else {
            // loc_12dfa: pop (keys,count) pair from the ds:0x2191 queue
            uint16_t bx = g.obj_queue_head();
            g.input_accum(g.word((uint16_t)(bx + DS_OBJ_QUEUE_HEAD)));
            g.demo_keys(g.word((uint16_t)(bx + DS_OBJ_QUEUE_HEAD)));
            uint16_t cnt = g.word((uint16_t)(bx + DS_TRANSITION_CHUNK_BUF));
            g.demo_count(cnt - 1);
            g.obj_queue_head(bx + 4);
        }
    } else {
        // record path
        if (g.demo_count() == 0) {
            // loc_12dc4: seed tracking
            g.demo_keys(g.input_keys());
            g.demo_count(1);
        } else {
            uint16_t cur = g.input_keys();
            uint16_t prev = g.demo_keys();
            if (cur == prev) {
                g.demo_count((uint16_t)(g.demo_count() + 1));
            } else {
                // loc_12d9b: flush — bx loaded ONCE; the head+=2 changes the
                // MEMORY word, not bx, so both stores land on bx+0x2191 and
                // the counter overwrites the keys word (original artifact).
                uint16_t bx = g.obj_queue_head();
                g.obj_queue_head_at(bx, prev);                          // [bx+2191h]: the member, and the image where there is one
                g.obj_queue_head((uint16_t)(g.obj_queue_head() + 2));   // add word_2A671, 2
                g.obj_queue_head_at(bx, g.demo_count());
                g.obj_queue_head((uint16_t)(g.obj_queue_head() + 2));   // add word_2A671, 2
                g.demo_keys(cur);
                g.demo_count(1);
            }
        }
    }
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/input.inc"
#endif
