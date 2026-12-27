// coop_engine.cpp — the engine's side of co-op: per-player input, the active vikings, the logical cameras.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <vector>
#include "net/coop_engine.h"
#include "app/log.h"
#include "debug/vars.h"
#include "engine/camera.h"
#include "engine/engine.h"
#include "engine/host.h"
#include "engine/level.h"
#include "engine/loop.h"
#include "engine/objects.h"
#include "engine/words.h"
#include "v2_coop.h"   // UX stage 8: per-player input words / active vikings (inert with one player)
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_obj_view.h"

// ===================================================================== co-op
// UX stage 8 (v2_coop.h). Player 1 is the DOS game; players 2 and 3 get the
// same three words per player and the same rules — the mirrors (engine/input.cpp,
// engine/hud.cpp) are the reference for every rule repeated here (sub_12352's edge,
// sub_10813's off-screen gate, sub_12e84's cycling, sub_12e16's death scan).

namespace {
// The DS words themselves, past the view hook: the co-op bookkeeping below
// may run inside an object's execution (the dialog wait loop re-reads the
// input from a viking's op 41), where the getters would hand it that
// player's view. The word at an address is the state's own, whatever object
// runs (V2StateView::word: the member that owns it, or the image's bytes).
// (This helper is the hook's own, on the state the hook is called on. The functions below that take the state
// read the same words as g.word(DS_...): past the hook as well.)
inline uint16_t coop_ds_u16(const V2StateView& st, uint16_t off) { return st.word(off); }

// The view of ds:3B6 / 3B8 / 3C2 the VM sees while it executes an object: the
// words of the player whose active viking that object is. Player 1's viking
// and every other object read the DS words.
// sub_13c0c's window around a camera (ds:34/36/38/3A with the X low bound
// clamped at 0 and the Y pair from the clamped value), tested on object `obj`
// the way the despawn loop does (x +- half width, y +- half height).
bool v2_coop_in_window(const V2StateView& st, uint16_t obj, uint16_t cx, uint16_t cy) {
    uint16_t axr = (uint16_t)(cx - 0x10);
    uint16_t b34 = ((int16_t)cx >= (int16_t)0x10) ? axr : 0;
    uint16_t b36 = (uint16_t)(axr + (g_engine.view_w + 0x20));
    uint16_t ayr = (uint16_t)(cy - 0x10);
    if (ayr & 0x8000) ayr = 0;
    uint16_t b38 = ayr, b3a = (uint16_t)(ayr + 0xD0);
    // the object's columns at 16-bit addresses, as an object's view reads them
    uint16_t x  = st.word((uint16_t)(obj + OBJ_WORLD_X)), hw = st.word((uint16_t)(obj + OBJ_HALF_W));
    uint16_t y  = st.word((uint16_t)(obj + OBJ_WORLD_Y)), hh = st.word((uint16_t)(obj + OBJ_HALF_H));
    if ((int16_t)(uint16_t)(x + hw) <  (int16_t)b34) return false;
    if ((int16_t)(uint16_t)(x - hw) >= (int16_t)b36) return false;
    if ((int16_t)(uint16_t)(y + hh) <  (int16_t)b38) return false;
    if ((int16_t)(uint16_t)(y - hh) >= (int16_t)b3a) return false;
    return true;
}
}  // namespace
// sub_13c0c in co-op: an object leaves the world only when it is outside the
// window of EVERY camera — the DS one (tested by the caller) and these.
bool v2_coop_outside_all(const GameState& g, uint16_t obj) {
    for (int k = 1; k < g_v2_coop_players; k++) {
        const V2CoopPlayer& p = g.eng.coop.p[k];
        if (p.cam_valid && v2_coop_in_window(g, obj, p.cam_x, p.cam_y)) return false;
    }
    return true;
}

// The view of the hooked DS words the VM sees while it executes an object:
//  - input_keys / input_edges / active_viking: the words of the player whose
//    active viking that object is (player 1's viking and the DS words are the
//    same thing); a controller object nobody owns (text boxes, TRY AGAIN — the
//    only non-viking readers of the input are the UI classes) sees the DS
//    words OR the buttons and directions (0xCFC0) of players 2..3, so any
//    player turns a page or answers;
//  - viewport_x / viewport_y (step 2): the camera of the object's screen — its
//    owner's camera for a player's viking, else the first camera whose despawn
//    window holds the object (the DS camera first), else the DS camera. So ops
//    CC/CD/CE/CF see "on screen" = on somebody's screen, and an object's
//    screen-relative arithmetic runs against the screen it is on.
uint16_t v2_coop_view(uint16_t off, uint16_t real, const V2StateView& s) {
    const uint16_t obj = g_v2_exec_obj;
    if (obj == 0xFFFF) return real;
    const V2Coop& coop = *g_v2_exec_coop;       // the players' words of the engine whose object is being executed (V2CoopExecGuard)
    int k = v2_coop_owner(coop, obj);
    uint16_t v = real;
    if (off == DS_VIEWPORT_X || off == DS_VIEWPORT_Y) {
        if (k > 0) {
            if (coop.p[k].cam_valid) v = (off == DS_VIEWPORT_X) ? coop.p[k].cam_x : coop.p[k].cam_y;
        } else if (k < 0 && obj < 0x100 &&
                   !v2_coop_in_window(s, obj, coop_ds_u16(s, DS_VIEWPORT_X), coop_ds_u16(s, DS_VIEWPORT_Y))) {
            for (int j = 1; j < g_v2_coop_players; j++) {
                const V2CoopPlayer& q = coop.p[j];
                if (q.cam_valid && v2_coop_in_window(s, obj, q.cam_x, q.cam_y)) {
                    v = (off == DS_VIEWPORT_X) ? q.cam_x : q.cam_y;
                    break;
                }
            }
        }
    } else if (k > 0) {
        const V2CoopPlayer& p = coop.p[k];
        v = (off == DS_INPUT_KEYS) ? p.keys : (off == DS_INPUT_EDGES) ? p.edges
          : obj;                        // DS_ACTIVE_VIKING: the object IS its player's active viking
    } else if (k < 0 && obj >= 6 && off != DS_ACTIVE_VIKING) {
        uint16_t o = 0;
        for (int j = 1; j < g_v2_coop_players; j++) o |= (off == DS_INPUT_KEYS) ? coop.p[j].keys : coop.p[j].edges;
        v = (uint16_t)(real | (o & 0xCFC0));
    }
    // V2_COOP_TRACE=1: the first reads served per player and word
    static const bool s_trace = dbg::is_set("V2_COOP_TRACE");
    if (s_trace && v != real) {
        static int seen[V2_COOP_MAX + 1][4] = {};
        int w = (off == DS_INPUT_KEYS) ? 0 : (off == DS_INPUT_EDGES) ? 1 : (off == DS_ACTIVE_VIKING) ? 2 : 3;
        int kk = (k < 0) ? V2_COOP_MAX : k;
        if (seen[kk][w] < 3 || (w == 0 && seen[kk][w] < 6)) {
            seen[kk][w]++;
            v2_log(Log::Coop, "V2-COOP-VIEW[f%d] %s%d obj=%04X off=%04X real=%04X -> %04X\n",
                    g_engine.game_frame, k < 0 ? "owner-less obj, players>=" : "P", k < 0 ? 2 : k + 1, obj, off, real, v);
        }
    }
    return v;
}

namespace {
bool v2_coop_alive(const GameState& g, uint16_t vk) {
    return vk < 6 && (int16_t)g.obj_at(vk).anim_idx() >= 0;
}
// no other player holds viking vk (`me` = the asking player)
bool v2_coop_free(const V2Coop& coop, uint16_t vk, int me) {
    for (int k = 0; k < g_v2_coop_players; k++)
        if (k != me && coop.p[k].active == vk) return false;
    return true;
}
// a gameplay level (0..0x24) outside the attract/demo drive
bool v2_coop_playing(const GameState& g) {
    return g.level() < LEVEL_SCENES_FIRST && g.game_mode_ac() != GAME_MODE_DEMO;
}
// ---- step 2: the cameras of players 2..3 --------------------------------
// The DOS spawn scans the extra cameras reuse: sub_13a0e (engine/objects.cpp) and the four scans of
// sub_1673c (engine/camera.cpp).

// The logical camera of player k >= 2 is the DS camera's own rules applied
// to the player's viking. sub_113d8 places it when the player gets a viking
// in a level (centre on the viking, clamp to [0, scroll limit]; the tracker
// words of 92F3/92F5 from it); sub_1064b + the four movers follow it every
// POST_VM (dead zone W/2 +- 0x10 / 0x50..0x60, at most 0x10 of demand, the
// speed from ds:[amt*2 + 2B84], the movers' clamps). An axis under the DOS
// scroll lock follows the DS viewport (the level wants that fixed camera);
// switching vikings pans like the DOS camera does. A player without a viking
// has no camera (cam_valid = false: the presenter shows the DS camera).
void v2_coop_cam_init(GameState& g, V2CoopPlayer& p) {
    int16_t ax = (int16_t)(g.obj_at((uint16_t)(p.active)).world_x() - (uint16_t)(g.eng.view_w / 2));   // sub_113d8 X
    if (ax < 0) ax = 0;
    if (ax > (int16_t)g.scroll_limit_x()) ax = (int16_t)g.scroll_limit_x();
    p.cam_x = (uint16_t)ax;
    ax = (int16_t)(g.obj_at((uint16_t)(p.active)).world_y() - (uint16_t)(g.eng.view_h / 2));         // sub_113d8 Y
    if (ax < 0) ax = 0;
    if (ax > (int16_t)g.scroll_limit_y()) ax = (int16_t)g.scroll_limit_y();
    p.cam_y = (uint16_t)ax;
    p.cam_col2 = (uint16_t)((p.cam_x >> 3) >> 1);
    p.cam_row2 = (uint16_t)((p.cam_y >> 3) >> 1);
    p.cam_valid = true;
    p.cam_scanned = false;
}
void v2_coop_cam_follow(GameState& g, V2CoopPlayer& p) {
    const uint16_t vx = g.obj_at((uint16_t)(p.active)).world_x();
    const uint16_t vy = g.obj_at((uint16_t)(p.active)).world_y();
    // X (sub_1064b eips 0x66F-0x6B8 with this camera for word_28524)
    if (g.scroll_lock_x()) p.cam_x = g.word(DS_VIEWPORT_X);
    else {
        uint16_t sum = (uint16_t)(p.cam_x + (g.eng.view_w / 2 - 0x10));
        if ((int16_t)sum > (int16_t)vx) {
            uint16_t amt = (uint16_t)(sum - vx);
            if ((int16_t)amt >= (int16_t)0x10) amt = 0x10;
            int16_t ax = (int16_t)(p.cam_x - (int16_t)g.word((uint16_t)(amt * 2 + DS_SCROLL_AMT_TBL)));   // sub_17496
            if (ax < 0) ax = 0;
            p.cam_x = (uint16_t)ax;
        } else {
            uint16_t diff = (uint16_t)(vx - p.cam_x);
            if ((int16_t)diff > (int16_t)(g.eng.view_w / 2 + 0x10)) {
                uint16_t amt = (uint16_t)(diff - (g.eng.view_w / 2 + 0x10));
                if ((int16_t)amt >= (int16_t)0x10) amt = 0x10;
                int16_t ax = (int16_t)(p.cam_x + (int16_t)g.word((uint16_t)(amt * 2 + DS_SCROLL_AMT_TBL)));   // sub_1746c
                uint16_t limit = g.scroll_limit_x();
                if ((uint16_t)ax >= limit) ax = (int16_t)limit;
                p.cam_x = (uint16_t)ax;
            }
        }
    }
    // Y (eips 0x6BB-0x702)
    if (g.scroll_lock_y()) p.cam_y = g.word(DS_VIEWPORT_Y);
    else {
        uint16_t sum = (uint16_t)(p.cam_y + 0x50);
        if ((int16_t)sum > (int16_t)vy) {
            uint16_t amt = (uint16_t)(sum - vy);
            if ((int16_t)amt >= (int16_t)0x10) amt = 0x10;
            int16_t ax = (int16_t)(p.cam_y - (int16_t)g.word((uint16_t)(amt * 2 + DS_SCROLL_AMT_TBL)));   // sub_174e9
            if (ax < 0) ax = 0;
            p.cam_y = (uint16_t)ax;
        } else {
            uint16_t diff = (uint16_t)(vy - p.cam_y);
            if ((int16_t)diff > (int16_t)0x60) {
                uint16_t amt = (uint16_t)(diff - 0x60);
                if ((int16_t)amt >= (int16_t)0x10) amt = 0x10;
                int16_t ax = (int16_t)(p.cam_y + (int16_t)g.word((uint16_t)(amt * 2 + DS_SCROLL_AMT_TBL)));   // sub_174bf
                uint16_t limit = g.scroll_limit_y();
                if ((uint16_t)ax >= limit) ax = (int16_t)limit;
                p.cam_y = (uint16_t)ax;
            }
        }
    }
}
}  // namespace
// POST_VM, after sub_1064b moved the DS camera.
void v2_coop_cameras(GameState& g) {
    if (g_v2_coop_players <= 1) return;
    for (int k = 1; k < g_v2_coop_players; k++) {
        V2CoopPlayer& p = g.eng.coop.p[k];
        if (p.cam_valid && p.active < 6 && v2_coop_playing(g)) v2_coop_cam_follow(g, p);
    }
}
namespace {
// A DOS spawn scan on behalf of camera k: the scans read the viewport words,
// so the camera is put there for the call and the DS viewport restored right
// after (every client does the same: deterministic). The scratch words a scan
// leaves behind (the 34..3A bounds, cur_obj = FFFF, the staged spawn fields)
// are what the DOS tracker leaves when it scans.
void v2_coop_scan_as(GameState& g, const V2CoopPlayer& p, void (*scan)(GameState&)) {
    uint16_t sx = g.word(DS_VIEWPORT_X), sy = g.word(DS_VIEWPORT_Y);
    g.viewport_x(p.cam_x);
    g.viewport_y(p.cam_y);
    scan(g);
    g.viewport_x(sx);
    g.viewport_y(sy);
}
}  // namespace
// sub_1673c for the extra cameras, right after the DOS tracker: a new camera
// first runs sub_13a0e's full-window scan (sub_11080 does that for the DS
// camera at level init), then every change of its tile-scroll words runs the
// same band as the DOS tracker (axis 1 = scroll_col >> 1: 13a14 when it
// decreased, 13a34 when it grew; axis 2 = scroll_row >> 1: 13a74 / 13a54).
void v2_coop_spawn_trackers(GameState& g) {
    if (g_v2_coop_players <= 1) return;
    for (int k = 1; k < g_v2_coop_players; k++) {
        V2CoopPlayer& p = g.eng.coop.p[k];
        if (!p.cam_valid) continue;
        if (!p.cam_scanned) {
            p.cam_scanned = true;
            v2_coop_scan_as(g, p, v2_spawn_visible_13a0e);
            continue;
        }
        uint16_t col2 = (uint16_t)((p.cam_x >> 3) >> 1);
        if (col2 != p.cam_col2) {
            bool dec = (int16_t)col2 < (int16_t)p.cam_col2;
            p.cam_col2 = col2;
            if (dec) v2_coop_scan_as(g, p, v2_scroll_spawn_up_13a14);
            else     v2_coop_scan_as(g, p, v2_scroll_spawn_down_13a34);
        }
        uint16_t row2 = (uint16_t)((p.cam_y >> 3) >> 1);
        if (row2 != p.cam_row2) {
            bool dec = (int16_t)row2 < (int16_t)p.cam_row2;
            p.cam_row2 = row2;
            if (dec) v2_coop_scan_as(g, p, v2_scroll_spawn_left_13a74);
            else     v2_coop_scan_as(g, p, v2_scroll_spawn_right_13a54);
        }
    }
}

// The ownership bookkeeping once per input read: a new level drops the
// assignments; in a gameplay level every player without a viking takes the
// first alive one nobody holds (player k prefers viking k: Erik / Baleog /
// Olaf); player 1 owns the DS active viking unless another player holds it
// (then he is a spectator: p[0].active = none, the DS word keeps the camera).
// Step 2: a player who has a viking has a camera (placed by sub_113d8's rule
// the moment he gets his first viking in the level; kept across a switch).
// (The level the assignments belong to — part of the state image's COOP block — is the co-op words' sync_level,
// v2_coop.h.)
namespace {
void v2_coop_sync(GameState& g) {
    uint16_t level = g.level();
    if (level != g.eng.coop.sync_level) {
        g.eng.coop.sync_level = level;
        for (int k = 1; k < V2_COOP_MAX; k++) g.eng.coop.p[k] = V2CoopPlayer{};
    }
    uint16_t a1 = g.word(DS_ACTIVE_VIKING);
    g.eng.coop.p[0].active = (a1 < 6 && v2_coop_free(g.eng.coop, a1, 0)) ? a1 : 0xFFFF;
    if (!v2_coop_playing(g)) return;
    for (int k = 1; k < g_v2_coop_players; k++) {
        V2CoopPlayer& p = g.eng.coop.p[k];
        if (!(p.active < 6 && v2_coop_alive(g, p.active) && v2_coop_free(g.eng.coop, p.active, k))) {
            p.active = 0xFFFF;
            const uint16_t order[3] = {(uint16_t)(k * 2), (uint16_t)((k * 2 + 2) % 6), (uint16_t)((k * 2 + 4) % 6)};
            for (uint16_t vk : order)
                if (v2_coop_alive(g, vk) && v2_coop_free(g.eng.coop, vk, k)) { p.active = vk; break; }
        }
        if (p.active < 6) { if (!p.cam_valid) v2_coop_cam_init(g, p); }
        else { p.cam_valid = false; p.cam_scanned = false; }
    }
}
}  // namespace
// After sub_12352 wrote player 1's words: the words of players 2..3 for this
// read — held bits OR the taps since the last read, the edge against the
// previous read (the tap forces its bit low in prev so the edge fires now,
// as the input read does for player 1). No viking, no gameplay level, attract mode: zero
// words. sub_10813's off-screen gate does not apply in co-op (each player
// watches his own viking — see v2_viking_blink_10813).
// V2_COOP_TRACE=1: one line per input read whose player words changed.
void v2_coop_read_inputs(GameState& g) {
    if (g_v2_coop_players <= 1) return;
    v2_coop_sync(g);
    bool play = v2_coop_playing(g);
    for (int k = 1; k < g_v2_coop_players; k++) {
        V2CoopPlayer& p = g.eng.coop.p[k];
        uint16_t new_kd = v2_host_pad_presses(g, k);            // (engine/host.h: the player's taps since the last read, then his held bits)
        uint16_t ax = (uint16_t)(v2_host_pad_held(g, k) | new_kd);
        if (new_kd) p.prev &= (uint16_t)~new_kd;
        p.keys = ax;
        p.edges = (uint16_t)((ax ^ p.prev) & ax);
        p.prev = ax;
        if (!play || p.active >= 6) { p.keys = 0; p.edges = 0; }
    }
    static const bool s_trace = dbg::is_set("V2_COOP_TRACE");
    if (s_trace) {
        static V2CoopPlayer last[V2_COOP_MAX]; static uint16_t last_a1 = 0xFFFE; static int lines = 0;
        uint16_t a1 = g.word(DS_ACTIVE_VIKING);
        bool changed = a1 != last_a1;
        for (int k = 0; k < g_v2_coop_players && !changed; k++) {
            const V2CoopPlayer& p = g.eng.coop.p[k];
            uint16_t keys = (k == 0) ? g.word(DS_INPUT_KEYS) : p.keys, edges = (k == 0) ? g.word(DS_INPUT_EDGES) : p.edges;
            changed = p.active != last[k].active || keys != last[k].keys || edges != last[k].edges;
        }
        if (changed && lines < 2000) {
            lines++;
            v2_log(Log::Coop, "V2-COOP[f%d] lv=%04X play=%d 3C2=%04X", g.eng.game_frame, g.level(), play ? 1 : 0, a1);
            for (int k = 0; k < g_v2_coop_players; k++) {
                const V2CoopPlayer& p = g.eng.coop.p[k];
                uint16_t keys = (k == 0) ? g.word(DS_INPUT_KEYS) : p.keys, edges = (k == 0) ? g.word(DS_INPUT_EDGES) : p.edges;
                v2_log(Log::Coop, " | P%d act=%04X keys=%04X edges=%04X x=%04X", k + 1, p.active, keys, edges,
                        p.active < 6 ? g.obj_at((uint16_t)(p.active)).world_x() : 0xFFFF);
                last[k] = p; last[k].keys = keys; last[k].edges = edges;
            }
            v2_log(Log::Coop, "\n");
            last_a1 = a1;
        }
    }
}
// sub_12e84 per player: 0x20 = previous viking, 0x10 (or the TAB bit 0x2000 for
// players 2..3) = next; a viking with no portrait word or held by another
// player is skipped; the search gives up when it comes back to the start.
// Player 1 keeps the DOS side effects (the sprite flag, the redraw mode, the
// scroll deltas); the other players only move their ownership.
void v2_coop_cycle(GameState& g) {
    if (g.active_vk_sel_b() == 0) return;     // sub_12e79's gate
    for (int k = 0; k < g_v2_coop_players; k++) {
        uint16_t edges = (k == 0) ? g.word(DS_INPUT_EDGES) : g.eng.coop.p[k].edges;
        bool prev = (edges & 0x20) != 0, next = (edges & 0x10) != 0 || (k > 0 && (edges & 0x2000) != 0);
        if (!prev && !next) continue;
        uint16_t cur = (k == 0) ? g.word(DS_ACTIVE_VIKING) : g.eng.coop.p[k].active;
        if (k == 0 && !v2_coop_free(g.eng.coop, cur, 0)) continue;   // player 1 is a spectator: nothing to cycle from
        int16_t si = (cur < 6) ? (int16_t)cur : (int16_t)(prev ? 0 : 4);
        int found = -1;
        for (int step = 0; step < 3; step++) {
            if (prev) { si -= 2; if (si < 0) si = 4; } else { si += 2; if (si >= 6) si = 0; }
            if ((uint16_t)si == cur) break;
            if (g.word((uint16_t)((uint16_t)si + VIK_PORTRAIT)) != 0 && v2_coop_free(g.eng.coop, (uint16_t)si, k)) { found = si; break; }
        }
        if (found < 0) continue;
        if (k == 0) {
            uint16_t di_v = g.obj_at((uint16_t)found).sub_slot();
            g.obj_at(di_v).spr_flags((uint16_t)(g.obj_at(di_v).spr_flags() & (uint16_t)~SPRF_BLINK));
            g.obj_at(di_v).spr_dirty_lob((uint8_t)2);
            g.active_viking((uint16_t)found);
            g.scroll_delta_x(5);
            g.scroll_delta_y(5);
            g.eng.coop.p[0].active = (uint16_t)found;
        } else {
            g.eng.coop.p[k].active = (uint16_t)found;
        }
    }
}
// KEYS 1/2/3 (2026-10-06, v2_ui.h viking_keys — not in the DOS game, off by default):
// the digits select a viking directly. The bits 0x1 / 0x2 / 0x4 of a player's input
// word (free in the original: its keyboard table and joystick reader set none of
// them, no script tests them — v2_input_bits_mask keeps them out while the option
// is off) are read as edges right after the cycle (sub_12e84 / v2_coop_cycle),
// with the cycle's own rules and effects: sub_12e79's gate byte_2AA9A, a viking
// without a portrait word is not there to take, in co-op a viking another player
// holds is not free, a spectator (player 1 whose viking another player holds)
// takes nothing; player 1 gets the DOS side effects of a switch (the new viking's
// sprite flag 0x2000 cleared, its redraw mode 2, the scroll deltas 5 — sub_12e84
// 37564..), players 2..3 move their ownership. The lowest bit wins when two digits
// land in one read.
#ifdef V2_ONLY
void v2_viking_select(GameState& g) {
    if (g.active_vk_sel_b() == 0) return;     // sub_12e79's gate
    for (int k = 0; k < g_v2_coop_players; k++) {
        const uint16_t edges = (k == 0) ? g.word(DS_INPUT_EDGES) : g.eng.coop.p[k].edges;
        const uint16_t sel = (uint16_t)(edges & 0x7);
        if (!sel) continue;
        const uint16_t target = (sel & 1) ? 0 : (sel & 2) ? 2 : 4;
        const uint16_t cur = (k == 0) ? g.word(DS_ACTIVE_VIKING) : g.eng.coop.p[k].active;
        if (target == cur) continue;
        if (k == 0 && g_v2_coop_players > 1 && !v2_coop_free(g.eng.coop, cur, 0)) continue;   // a spectator
        if (g.word((uint16_t)(target + VIK_PORTRAIT)) == 0) continue;          // not in this level / dead
        if (!v2_coop_free(g.eng.coop, target, k)) continue;                                     // held by another player
        if (k == 0) {
            const uint16_t di_v = g.obj_at(target).sub_slot();
            g.obj_at(di_v).spr_flags((uint16_t)(g.obj_at(di_v).spr_flags() & (uint16_t)~SPRF_BLINK));
            g.obj_at(di_v).spr_dirty_lob((uint8_t)2);
            g.active_viking(target);
            g.scroll_delta_x(5);
            g.scroll_delta_y(5);
            if (g_v2_coop_players > 1) g.eng.coop.p[0].active = target;
        } else {
            g.eng.coop.p[k].active = target;
        }
    }
}
#endif
// After sub_12e16 (player 1's death scan wrote ds:3C2, or the game-over flag
// when nobody is alive): players 2..3 whose viking died take the next alive
// free one (v2_coop_sync); when the DOS scan handed player 1 a viking another
// player holds, player 1 takes a free alive one instead, or spectates with the
// DS word left on the held viking (the camera stays with the game).
void v2_coop_death(GameState& g) {
    if (g_v2_coop_players <= 1) return;
    uint16_t a1 = g.word(DS_ACTIVE_VIKING);
    if (a1 < 6 && !v2_coop_free(g.eng.coop, a1, 0)) {
        for (uint16_t vk = 0; vk < 6; vk += 2)
            if (v2_coop_alive(g, vk) && v2_coop_free(g.eng.coop, vk, 0)) { g.active_viking(vk); break; }
    }
    v2_coop_sync(g);
}

namespace {
// ---- the state image's "COOP" block (UX stage 8 tails) -------------------
// The co-op / lockstep state outside the DS. Little-endian words, an explicit
// layout (no struct dumps):
//   u16 version = 2, u16 players, u16 sync level, u32 frame counter (lo, hi),
//   u16 view width, u16 view height, u16 console variant,
//   per player 0..2: u16 keys, edges, prev, active, cam_x, cam_y, cam_col2, cam_row2; u8 cam_valid, cam_scanned;
//                    (version 2) u16 blink_prev, blink_cnt
// The frame counter is restored only by the lockstep (every client applies
// the image with the same counting); the debug LOAD slot keeps its own.
void coop_put16(std::vector<uint8_t>& o, uint16_t v) { o.push_back((uint8_t)v); o.push_back((uint8_t)(v >> 8)); }
const size_t V2_COOP_PLAYER_V1 = 8 * 2 + 2, V2_COOP_PLAYER_V2 = V2_COOP_PLAYER_V1 + 2 * 2;
}  // namespace
void v2_coop_state_write(std::vector<uint8_t>& o) {
    coop_put16(o, 2);
    coop_put16(o, (uint16_t)g_v2_coop_players);
    coop_put16(o, g_engine.coop.sync_level);
    coop_put16(o, (uint16_t)((uint32_t)g_engine.game_frame & 0xFFFF));
    coop_put16(o, (uint16_t)((uint32_t)g_engine.game_frame >> 16));
    coop_put16(o, (uint16_t)g_engine.view_w);
    coop_put16(o, (uint16_t)g_engine.view_h);
    coop_put16(o, g_engine.console_variant ? 1 : 0);
    for (int k = 0; k < V2_COOP_MAX; k++) {
        const V2CoopPlayer& p = g_engine.coop.p[k];
        coop_put16(o, p.keys); coop_put16(o, p.edges); coop_put16(o, p.prev); coop_put16(o, p.active);
        coop_put16(o, p.cam_x); coop_put16(o, p.cam_y); coop_put16(o, p.cam_col2); coop_put16(o, p.cam_row2);
        o.push_back(p.cam_valid ? 1 : 0); o.push_back(p.cam_scanned ? 1 : 0);
        coop_put16(o, p.blink_prev); coop_put16(o, p.blink_cnt);
    }
}
bool v2_coop_state_read(const uint8_t* p, size_t n, bool restore_frame) {
    const uint16_t ver = (n >= 2) ? ld16u(p) : 0;
    if (ver != 1 && ver != 2) return false;
    const size_t per = (ver == 1) ? V2_COOP_PLAYER_V1 : V2_COOP_PLAYER_V2;
    if (n < 2 * 8 + V2_COOP_MAX * per) return false;
    int players = ld16u(p + 2);
    if (players < 1 || players > V2_COOP_MAX) return false;
    g_v2_coop_players = players;
    g_engine.coop.sync_level = ld16u(p + 4);
    if (restore_frame) { g_engine.game_frame = (int)((uint32_t)ld16u(p + 6) | ((uint32_t)ld16u(p + 8) << 16)); v2_frame_seen.store(g_engine.game_frame, std::memory_order_relaxed); }
    g_engine.view_w = ld16u(p + 10);
    g_engine.view_h = ld16u(p + 12);
    g_engine.console_variant = ld16u(p + 14) != 0;
    const uint8_t* q = p + 16;
    for (int k = 0; k < V2_COOP_MAX; k++) {
        V2CoopPlayer& pl = g_engine.coop.p[k];
        pl.keys = ld16u(q); pl.edges = ld16u(q + 2); pl.prev = ld16u(q + 4); pl.active = ld16u(q + 6);
        pl.cam_x = ld16u(q + 8); pl.cam_y = ld16u(q + 10); pl.cam_col2 = ld16u(q + 12); pl.cam_row2 = ld16u(q + 14);
        pl.cam_valid = q[16] != 0; pl.cam_scanned = q[17] != 0;
        if (ver >= 2) { pl.blink_prev = ld16u(q + 18); pl.blink_cnt = ld16u(q + 20); }
        else          { pl.blink_prev = 0xFFFF; pl.blink_cnt = 0; }
        q += per;
    }
    return true;
}

// sub_10813's switch blink for the vikings of players 2..3 (tails): the DOS
// pair word_288A4 (previous) / word_288A6 (countdown) belongs to player 1's
// viking; each other player gets the same rules on his own pair —
// loc_107A2: a new viking clears the previous one's blink bit and arms 0x15;
// loc_107d5: the countdown hides the sub-sprite (flag 0x2000) on every other
// pair of frames. Runs right after sub_10813, behind its byte_2AA9A gate.
void v2_coop_blink(GameState& g) {
    if (g_v2_coop_players <= 1) return;
    if (g.active_vk_sel_b() == 0) return;
    for (int k = 1; k < g_v2_coop_players; k++) {
        V2CoopPlayer& p = g.eng.coop.p[k];
        if (p.active >= 6) { p.blink_prev = 0xFFFF; p.blink_cnt = 0; continue; }
        if (p.active != p.blink_prev) {
            if (p.blink_prev < 6 && (int16_t)g.obj_at(p.blink_prev).anim_idx() >= 0) {
                ObjMem ps{g, g.obj_at(p.blink_prev).sub_slot()};
                ps.spr_flags(ps.spr_flags() & (uint16_t)~SPRF_BLINK);
                ps.spr_dirty(2);
            }
            p.blink_prev = p.active;
            p.blink_cnt = 0x15;
        }
        if (p.blink_cnt != 0) {
            p.blink_cnt--;
            ObjMem sub{g, g.obj_at(p.active).sub_slot()};
            if (p.blink_cnt & 2) {
                p.blink_cnt--;
                sub.spr_flags(sub.spr_flags() | SPRF_BLINK);
                sub.spr_dirty(0x200);
            } else {
                sub.spr_flags(sub.spr_flags() & (uint16_t)~SPRF_BLINK);
                sub.spr_dirty(2);
            }
        }
    }
}
