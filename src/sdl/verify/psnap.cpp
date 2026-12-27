// psnap.cpp — the phase snapshots of test mode: the original's DS at every phase against the mirror's.
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include "verify/psnap.h"
#include "debug/probes.h"
#include "engine/engine.h"
#include "engine/level.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "engine/words.h"
#include "headless/headless_dump.h"
#include "render.h"
#include "v2_callcount.h"   // M1 call-parity
#include "v2_ds_layout.h"
#include "v2_orig.h"
#include "v2_render_funcs.h"
#include "verify/ds_verify.h"
#include "verify/judge.h"
#include "verify/vm_trace.h"

extern uint64_t v2_psnap_async86_count;
extern uint64_t v2_psnap_stale_count;
// Orig FS snapshot after chunk 3 decompress (saved by seg000, compared by v2_load_level_data)
uint8_t v2_orig_fs_after_chunk3[8192];
bool v2_orig_fs_after_chunk3_valid = false;
// Orig GS tiledata snapshot after sub_11204 (saved by seg000, compared by v2_load_level_data)
uint8_t v2_orig_gs_tiledata_snapshot[4096];
bool v2_orig_gs_tiledata_snapshot_valid = false;
// Orig FS snapshot after sub_173c7 (saved by seg000)
uint8_t v2_orig_fs_after_173c7[0x6000];
bool v2_orig_fs_after_173c7_valid = false;

// Generic per-phase divergence trap.
//   shadow: v2 shadow DS to compare against v2_vm_real_ds_ptr
//   label : checkpoint name (printed in output)
//   watch : array of DS word addresses to compare (uint16_t reads)
//   n     : length of watch
//   found : caller-owned bool[n], set to true once that address has fired (one-shot per address)
// Prints "V2-DIVERGE[label]: addr=... real=... shadow=..." on first divergence per address.
// Caller controls scope (per-phase, per-frame, etc) by where they call it.
void v2_phase_diverge_trap(uint8_t* shadow, const char* label,
                                   const uint16_t* watch, size_t n, bool* found) {
    if (!v2_vm_real_ds_ptr) return;
    uint8_t* r = v2_vm_real_ds_ptr;
    for (size_t k = 0; k < n; k++) {
        if (found[k]) continue;
        uint16_t rv = ld16u(r + watch[k]);
        uint16_t sv = ld16u(shadow + watch[k]);
        if (rv != sv) {
            found[k] = true;
            fprintf(stderr, "V2-DIVERGE[%s]: addr=0x%04X real=%04X shadow=%04X\n",
                label, watch[k], rv, sv);
        }
    }
}

// Per-sub-function DS hash + byte snapshots from orig main thread. orig records
// hash AND full DS bytes AFTER each sub_1386b/1625d/15546/13916/1064b on real_ds.
// v2 phase_post_vm compares its shadow hash AFTER the matching v2 sub-function
// (v2_postvm_check_hash). On hash mismatch dumps timepoint-aligned byte diffs.
// PSNAP MAIN_AFTER_* indices (17..21) provide byte-level coverage at same
// boundaries via watch list; hash check is catch-all safety net for non-watched.
//
// Index → orig sub:
//   0: sub_1386b (gravity / velocity apply)
//   1: sub_1625d (ground detection / Y snap)
//   2: sub_15546 (collision detection VM)
//   3: sub_13916 (collision resolution)
//   4: sub_1064b (camera follow)
uint32_t v2_orig_post_vm_ds_hash[5] = {0,0,0,0,0};
static uint8_t v2_orig_post_vm_ds_bytes[5][0x10000];
static bool    v2_orig_post_vm_ds_valid[5] = {0};
int v2_orig_post_vm_frame = 0; // bumps on each idx=0 record (once per game frame)
// The former snap-pair hold + spin-pump + AIL-checkpoint scaffolding
// is GONE: the audible path is the sink instance (audio thread, sample-clock
// ticks — v2_ail.cpp), and the real+shadow verify pair is back on purely
// frame-based ticks at the phase barriers, where no snap race exists.

void v2_record_orig_post_vm_hash(int idx) {
    if (idx < 0 || idx >= 5) return;
    if (!v2_vm_real_ds_ptr) return;
    if (idx == 0) v2_orig_post_vm_frame++;
    v2_orig_post_vm_ds_hash[idx] = v2_ds_hash(v2_vm_real_ds_ptr);
    memcpy(v2_orig_post_vm_ds_bytes[idx], v2_vm_real_ds_ptr, 0x10000);
    v2_orig_post_vm_ds_valid[idx] = true;
}
// Invalidate post-VM snapshots taken during orig main loop. Called from v2_load_level_11080
// (level transition) so v2_postvm_check_hash doesn't fire false positives from
// previous frame's main loop snapshot vs v2's sub_115d2 internal state.
void v2_invalidate_postvm_snaps() {
    for (int i = 0; i < 5; i++) v2_orig_post_vm_ds_valid[i] = false;
}
uint8_t* v2_orig_post_vm_bytes(int idx) {
    if (idx < 0 || idx >= 5 || !v2_orig_post_vm_ds_valid[idx]) return nullptr;
    return v2_orig_post_vm_ds_bytes[idx];
}

// ============================================================================
// Universal phase snapshot infrastructure (extended verify).
// Captures orig DS at well-defined phase boundaries (FRAME_BEGIN, PRE_VM_END,
// VM_END, POST_VM_END, RENDER1/2/3_END, POST_FLIP1/2/3_END). v2 compares its
// shadow against the corresponding snapshot at its phase entry. On first
// divergence in any watched address, dumps phase name + diff list + main VM
// trace + collision ring → bisects exactly which phase introduced drift.
// ============================================================================
// V2PhaseSnapIdx: the enum is in verify/psnap.h.
static const char* v2_psnap_names[V2_PSNAP_COUNT] = {
    "FRAME_BEGIN", "PRE_VM_END", "VM_END", "POST_VM_END",
    "RENDER1_END", "POST_FLIP1_END", "RENDER2_END", "POST_FLIP2_END",
    "RENDER3_END", "POST_FLIP3_END",
    "T_SF1_VM_END", "T_SF1_POSTVM_END", "T_SF1_PF1_END", "T_SF1_PF2_END",
    "T_SF2_PF_END", "T_SF3_PF_END", "T_SF4_END",
    "MAIN_AFTER_1386B", "MAIN_AFTER_1625D", "MAIN_AFTER_15546",
    "MAIN_AFTER_13916", "MAIN_AFTER_1064B"
};
static uint8_t v2_psnap_ds[V2_PSNAP_COUNT][0x10000];
static bool    v2_psnap_valid[V2_PSNAP_COUNT] = {0};
static int     v2_psnap_frame[V2_PSNAP_COUNT] = {0};

// Variant D: render thread patches all stored phase snapshots in lockstep with
// real+shadow word_30bbe updates. Maintains verify consistency without
// excluding 0x86DE/0x86DC from snapshot model. Called at the point v2_shadow_input_or/
// v2_shadow_input_and_not report (engine/input.cpp: v2_watch_input_bit; the listener is verify/watch.cpp).
//
// Race notes:
// - snapshot memcpy in v2_record_orig_phase_snap: large copy (~64KB). If render
//   thread patches during memcpy, snapshot may have inconsistent 0x86DE byte.
//   Acceptable because next render write will re-patch and verify only compares
//   the watched addresses (0x86DC/0x86DE) which we atomic-or.
// - Per-snap atomic ensures no torn write on the 16-bit value.
void v2_patch_all_snaps_input(uint16_t bit, bool press) {
    for (int i = 0; i < V2_PSNAP_COUNT; i++) {
        if (!v2_psnap_valid[i]) continue;
        uint16_t* p_30bbe = reinterpret_cast<uint16_t*>(&v2_psnap_ds[i][0x86DE]);
        if (press) __atomic_or_fetch(p_30bbe, bit, __ATOMIC_RELAXED);
        else       __atomic_and_fetch(p_30bbe, (uint16_t)~bit, __ATOMIC_RELAXED);
    }
}

// Watch list: every word/byte we want monitored for obj 0 Y drift + sub-sprite
// allocation pool selector + collision scratch + viewport. Sized for "wide net":
// catches drift in obj 0 fields, vp_y, working scratches, sub-sprite pool key.
static const uint16_t v2_psnap_watch[] = {
    0x0032, 0x0034, 0x0036, 0x0038, 0x003A,   // scratch ds:0x32..3A
    0x0042,                                     // current obj index
    0x0044, 0x0046,                             // viewport X, Y
    0x006C, 0x006E,                             // working pos (X, Y)
    0x0078, 0x007A, 0x007C, 0x0080,             // anim PC tracking + sub-sprite range
    0x008A,                                     // accumulator
    0x0334, 0x032E, 0x032F,                     // game state flags
    0x0356, 0x0358,                             // bit flags
    0x0372, 0x0374, 0x0376, 0x0378,             // table_end, sub-sprite pool, prio counter
    0x038C, 0x038E, 0x0390,                     // collision mask/counter/state
    0x039A, 0x039C, 0x039E, 0x03A0,             // shake X amp/dir, Y amp/dir
    0x03A2, 0x03A4,                             // shake counters
    // obj 0 specific Y-fields:
    OBJ_Y_PREV,  // Y_prev
    0x14E4,  // Y_start neighbor word read (legacy _postvm_diverge_trap migration — covers byte 14E4-14E5)
    OBJ_BBOX_Y0,  // Y_start bound (anti-aliased word at 14E5)
    0x150C,  // Y_end neighbor word read (legacy trap migration — covers byte 150C-150D)
    OBJ_BBOX_Y1,  // Y_end bound
    OBJ_BBOX_X0,  // X_start
    OBJ_BBOX_X1,  // X_end
    OBJ_WORLD_X,  // parent X
    0x1764,  // parent Y neighbor word read (legacy trap migration — covers byte 1764-1765)
    OBJ_WORLD_Y,  // parent Y
    OBJ_SPRITE_BASE,  // sprite base
    OBJ_VEL_X,  // X velocity
    OBJ_VEL_Y,  // Y velocity
    OBJ_MOVED_BY,  // who moves it
    OBJ_COLL_BITS,  // collision flag bits
    OBJ_DIRTY_MODE,  // mode
    OBJ_FLAGS,
    OBJ_SUB_SLOT, OBJ_SUB_END, OBJ_SUB_COUNT,  // sub-sprite range start/end/count
    // === Tier 1: missing obj 0 fields (physics/anim) ===
    OBJ_HALF_W,  // half_width
    OBJ_HALF_H,  // half_height
    OBJ_SPAWN_IDX,
    OBJ_TYPE,  // the type's record (bit15 set = a viking that died; HUD reads the sign only)
    OBJ_SPAWN_ARG,  // the word its maker gave it
    0x18AD,  // OBJ_EVENT of the object at 8
    0x18D5,  // OBJ_EVENT_ARG of the object at 8
    OBJ_ANIM_PC,  // animation pc (current bytecode position)
    OBJ_PC,  // collision-VM PC
    OBJ_CODE_SEG,  // collision-VM seg / active flag
    DS_SPRITE_RES_ID,  // the first sprite bank's chunk
    OBJ_FRAC_X,  // X velocity accumulator
    OBJ_FRAC_Y,  // Y velocity accumulator
    OBJ_TIMER,
    0x179D,  // OBJ_VEL_X_MAX of the object at 10h
    OBJ_VEL_X_MAX,
    OBJ_VEL_Y_MAX,
    OBJ_PARTNER,
    OBJ_SUB_ANIM_PTR,  // sub-sprite anim ptr
    DS_SPRITE_RES_BASE,  // the first sprite bank's place
    0x1235,  // redraw words of the sprite slots at E8h,
    0x125D,  // 110h and
    0x1285,  // 138h: past the table
    OBJ_WIDTH,
    OBJ_HEIGHT,
    OBJ_HEALTH,
    OBJ_DAMAGE,
    OBJ_KIND,
    OBJ_CLASS_BITS,
    0x142D,  // OBJ_MOVED_BY of the object at 10h
    0x143D,  // ... and at 20h
    OBJ_PARENT,
    OBJ_CHILD,
    OBJ_X_PREV,  // X_prev (paired with 0x13CD Y_prev)
    OBJ_MOVED_BY,
    // === Tier 1: vikings 2 + 4 (di=2, di=4) — all key Y/X/anim fields ===
    // viking 2 (di=2)
    0x1767, 0x14E7, 0x150F, 0x1537, 0x155F, 0x173F, 0x1857, 0x1947, 0x196F,
    0x141F, 0x13F7, 0x114F, 0x1587, 0x1A87, 0x1AAF, 0x1AD7, 0x14BF, 0x1497,
    0x16C7, 0x16EF, 0x169F, 0x18AF, 0x18D7, 0x132F, 0x1357, 0x12AF,
    0x19BF, 0x19E7, 0x1717, 0x179F, 0x178F, 0x17B7, 0x1997, 0x1AFF,
    0x12EF, 0x1237, 0x125F, 0x1287, 0x1447, 0x146F, 0x15AF, 0x15D7,
    0x15FF, 0x1627, 0x142F, 0x143F, 0x1807, 0x182F, 0x13A7,
    0x13CF, // Y_prev viking 2
    // viking 4 (di=4)
    0x1769, 0x14E9, 0x1511, 0x1539, 0x1561, 0x1741, 0x1859, 0x1949, 0x1971,
    0x1421, 0x13F9, 0x1151, 0x1589, 0x1A89, 0x1AB1, 0x1AD9, 0x14C1, 0x1499,
    0x16C9, 0x16F1, 0x16A1, 0x18B1, 0x18D9, 0x1331, 0x1359, 0x12B1,
    0x19C1, 0x19E9, 0x1719, 0x17A1, 0x1791, 0x17B9, 0x1999, 0x1B01,
    0x12F1, 0x1239, 0x1261, 0x1289, 0x1449, 0x1471, 0x15B1, 0x15D9,
    0x1601, 0x1629, 0x1431, 0x1441, 0x1809, 0x1831, 0x13A9,
    0x13D1, // Y_prev viking 4
    // === Tier 1: level/page/HUD state ===
    DS_LEVEL, 0x25AF, 0x25C9, DS_LEVEL_FLAGS, 0x25A4, 0x25A6, 0x25B7,    // level + dimensions
    DS_PIXEL_PAN, 0x92EF, 0x92F1, DS_PAGE_DRAW, DS_PAGE_SHOWN, DS_PAGE_BG,            // page state + saved scroll
    0x257B, 0x257D, 0x257F, 0x2581,                            // saved/current viewport
    // 0xA39C (word_3287C, vsync counter) — EXCLUDED from watch.
    // Set to 1 by sub_16775 (page flip), DEC'd by VBL render callback (sub_1797b)
    // running on a separate timer thread. orig real DS reflects live VBL timing
    // (race-driven), v2 shadow does not — divergence is intrinsic timing artifact,
    // not a game-state bug. PSNAP would otherwise flood every phase with diff=-1.
    // === Tier 2: gravity/scroll/shake ===
    0x3D8, 0x3DA, 0x3DC, 0x3DE,                                // scroll direction flags
    0x3CC, 0x3CE, 0x3D0, 0x3D2,                                // gravity counters
    0x342, 0x343, 0x344, 0x345, 0x346, 0x347, 0x348,           // palette shade RGB+flag
    0x394, 0x396,                                              // scroll lock flags
    0x3B6, 0x3B8, 0x3BA,                                       // input fields (word_28896/28898/2889a) — see FRAME_BEGIN skip in v2_compare_phase_snap
    0x3C2, 0x3CC,                                              // viking active state, gravity
    0x34E, 0x350,                                              // scroll offset latch
    // === Tier 2: UI/HUD/sound ===
    DS_GLYPH_DIRTY,                                                     // glyph dirty flag
    DS_SPRITE_FORCE, DS_TEXT_FULLSCREEN, 0x956A,                                     // global force flags
    DS_UI_THROTTLE,                                                     // UI throttle
    0x86DC, 0x86DE,                                             // input keys snapshot
    0x423, 0x425, 0x427, 0x429, 0x42B, 0x42D, 0x42F,           // viking item slots
    0x431, 0x433, 0x435, 0x437, 0x439, 0x43B, 0x43D,           // viking HUD healthbar prev
    0x414, 0x416, 0x418, 0x41A, 0x41C, 0x41E,                  // selector slot tracking
    // Object data bytes — open bug (f2580 divergence at 0x0441/0x0443)
    // + the HUD item slot 0x03E4/0x03FC
    0x0440, 0x0441, 0x0443, 0x0445, 0x0447, 0x0449,            // word_28920..28929
    0x03E4, 0x03E6, 0x03E8, 0x03EA, 0x03EC, 0x03EE,            // HUD item state
    0x03F0, 0x03F2, 0x03F4, 0x03F6, 0x03F8, 0x03FA, 0x03FC,
    // === Tier 3: main objects 0x06..0x2E (parent Y, X, flags) ===
    // parent Y (di + 0x1765) for slots 0x06..0x2E
    0x176B, 0x176D, 0x176F, 0x1771, 0x1773, 0x1775, 0x1777, 0x1779, 0x177B,
    0x177D, 0x177F, 0x1781, 0x1783, 0x1785, 0x1787, 0x1789, 0x178B, OBJ_VEL_X_MAX,
    0x178F, 0x1791, 0x1793,
    // parent X (di + 0x173D) for slots 0x06..0x2E
    0x1743, 0x1745, 0x1747, 0x1749, 0x174B, 0x174D, 0x174F, 0x1751, 0x1753,
    0x1755, 0x1757, 0x1759, 0x175B, 0x175D, 0x175F, 0x1761, 0x1763,
    // === Sub-sprite Y values for slots 0x30..0x4A ===
    // (Y at di + 0x74D, diverged in TRANSITION verify at 0x77D-0x789, 0x795/0x797)
    0x077D, 0x077F, 0x0781, 0x0783, 0x0785, 0x0787, 0x0789,  // slots 0x30..0x3C
    0x078B, 0x078D, 0x078F, 0x0791, 0x0793, 0x0795, 0x0797,  // slots 0x3E..0x4A
    // Sub-sprite X (di + 0x64D)
    0x067D, 0x067F, 0x0681, 0x0683, 0x0685, 0x0687, 0x0689,
    0x068B, 0x068D, 0x068F, 0x0691, 0x0693, 0x0695, 0x0697,
    // Sub-sprite flags (di + 0x44D)
    0x047D, 0x047F, 0x0481, 0x0483, 0x0485, 0x0487, 0x0489,
    0x048B, 0x048D, 0x048F, 0x0491, 0x0493, 0x0495, 0x0497,
    // Sub-sprite mode (di + 0x114D)
    0x117D, 0x117F, 0x1181, 0x1183, 0x1185, 0x1187, 0x1189,
    0x118B, 0x118D, 0x118F, 0x1191, 0x1193, 0x1195, 0x1197,
    // Sub-sprite Y_start (di + 0x14E5)
    0x1515, 0x1517, 0x1519, 0x151B, 0x151D, 0x151F, 0x1521,
    0x1523, 0x1525, 0x1527, 0x1529, 0x152B, 0x152D, 0x152F,
    // Sub-sprite Y_end (di + 0x150D)
    0x153D, 0x153F, 0x1541, 0x1543, 0x1545, 0x1547, 0x1549,
    0x154B, 0x154D, 0x154F, 0x1551, 0x1553, 0x1555, 0x1557,
    // Sub-sprite type/half_W (di + 0x0C4D)
    0x0C7D, 0x0C7F, 0x0C81, 0x0C83, 0x0C85, 0x0C87, 0x0C89,
    0x0C8B, 0x0C8D, 0x0C8F, 0x0C91, 0x0C93, 0x0C95, 0x0C97,
};
static const int v2_psnap_watch_count = (int)(sizeof(v2_psnap_watch)/sizeof(v2_psnap_watch[0]));


// ---- M1 call-parity channel (docs2/VERIFICATION_GAPS_ANALYSIS) ----
// Cumulative per-procedure call counters on both mirror sides. The orig
// vector is snapshotted alongside each phase snap; v2's vector is compared
// against the snapshot at the same logical point. Catches calls invisible
// to state diffs (SFX, vsync waits, renders — divergence classes A/D).
// (The counters themselves and the two hit functions stand in debug/callcount.cpp — the game counts its mirrors'
// calls too: the V2_CC_TRACE stream of a game run is compared with a test-mode run's, tests/m2_golden_compare.py.)
static uint32_t v2_cc_snap[V2_PSNAP_COUNT][CC_COUNT] = {{0}};
static const char* v2_cc_names[CC_COUNT] = {
    "10130", "16775", "1183d", "118ad", "120d1", "11f47", "11f93", "121b9",
    "121f6", "1de05", "1dd9c", "1c8f1", "1cd7d", "165aa", "16661", "108c8",
    "1450b", "14590", "1265b", "11569", "13809", "12ce4", "1406d",
};

// Called by orig at each phase boundary (from seg000 hooks).
void v2_record_orig_phase_snap(int phase_idx) {
    if (phase_idx < 0 || phase_idx >= V2_PSNAP_COUNT) return;
    if (!v2_vm_real_ds_ptr) return;
    static bool _first[V2_PSNAP_COUNT] = {0};
    if (!_first[phase_idx]) {
        _first[phase_idx] = true;
        fprintf(stderr, "V2-PSNAP-RECORD-FIRST[%d %s]: recorded f=%d\n",
            phase_idx, v2_psnap_names[phase_idx], v2_orig_post_vm_frame);
    }
    v2_judge_add(V2_JS_PSNAP_RECORD);
    memcpy(v2_psnap_ds[phase_idx], v2_vm_real_ds_ptr, 0x10000);
    v2_psnap_valid[phase_idx] = true;
    v2_psnap_frame[phase_idx] = v2_orig_post_vm_frame;
    memcpy(v2_cc_snap[phase_idx], v2_cc_orig, sizeof(v2_cc_orig));  // M1 vector
    // Soft watchpoint (letter classes): report which phase window
    // rewrote the watched page byte (armed by v2_a2_snapshot_page, V2_A2_WP).
    {
        static uint32_t prev_sum = 0;
        static uint8_t* prev_ptr = nullptr;
        static int hits = 0;
        if (v2_a2_softwp_ptr) {
            uint32_t cur = 0;
            for (int i = 0; i < 32; i++) cur = cur * 131u + v2_a2_softwp_ptr[i];
            if (v2_a2_softwp_ptr == prev_ptr && cur != prev_sum && hits < 60) {
                hits++;
                fprintf(stderr, "A2WP-HIT[f%d]: %08X->%08X seen at snap=%d(%s)\n",
                    v2_orig_post_vm_frame, prev_sum, cur, phase_idx, v2_psnap_names[phase_idx]);
            }
            prev_sum = cur;
            prev_ptr = v2_a2_softwp_ptr;
        }
        // Real FS cell word dynamics at every phase point (letter cell).
        static uint16_t prev_fsw = 0xFFFF;
        static uint8_t* prev_fsp = nullptr;
        static int fs_hits = 0;
        if (v2_a2_softwp_fs_ptr) {
            uint16_t w = ld16u(v2_a2_softwp_fs_ptr);
            if (v2_a2_softwp_fs_ptr == prev_fsp && w != prev_fsw && fs_hits < 80) {
                fs_hits++;
                fprintf(stderr, "A2WP-FS[f%d]: %04X->%04X at snap=%d(%s)\n",
                    v2_orig_post_vm_frame, prev_fsw, w, phase_idx, v2_psnap_names[phase_idx]);
            }
            prev_fsw = w;
            prev_fsp = v2_a2_softwp_fs_ptr;
            // Tile-anim tick phase map: which snap window rewrites REAL tile
            // 0xC0's first bytes (the f459 flame class).
            {
                static int t_hits = 0;
                static uint32_t t_prev = 0xFFFFFFFF;
                uint8_t* _rds2 = v2_m2c_base ? v2_m2c_base + v2_fntest_game_ds_linear() : nullptr;
                uint16_t gseg = _rds2 ? ld16u(_rds2 + DS_SEG_TILEGFX) : 0;
                if (gseg && v2_m2c_base) {
                    uint8_t* gb = v2_m2c_base + ((uint32_t)gseg << 4) + 0xC0 * 64;
                    uint32_t cs = 0;
                    for (int i = 0; i < 16; i++) cs = cs * 131u + gb[i];
                    if (t_prev != 0xFFFFFFFF && cs != t_prev && t_hits < 40) {
                        t_hits++;
                        fprintf(stderr, "TILEC0-TICK[f%d]: at snap=%d(%s)\n",
                            v2_orig_post_vm_frame, phase_idx, v2_psnap_names[phase_idx]);
                    }
                    t_prev = cs;
                }
            }
            // Sprite-data anim tick map: which snap window rewrites the REAL
            // sprite bytes at [obj+94D]:[obj+84D] of the traced object (f459
            // flame: segment data are ANIMATED in place, shadow copy frozen).
            {
                static int s_hits = 0;
                static uint32_t s_prev = 0xFFFFFFFF;
                uint8_t* _rds3 = v2_m2c_base ? v2_m2c_base + v2_fntest_game_ds_linear() : nullptr;
                if (_rds3 && v2_objtrace_di != 0xFFFF) {
                    uint16_t sseg = ld16u(_rds3 + (uint16_t)(v2_objtrace_di + OBJ_SPRITE_SEG));
                    uint16_t soff = ld16u(_rds3 + (uint16_t)(v2_objtrace_di + OBJ_SPRITE_OFF));
                    if (sseg) {
                        uint8_t* sp = v2_m2c_base + ((uint32_t)sseg << 4);
                        uint32_t cs2 = 0;
                        for (int i = 0; i < 32; i++) cs2 = cs2 * 131u + sp[(uint16_t)(soff - 1 + i)];
                        if (s_prev != 0xFFFFFFFF && cs2 != s_prev && s_hits < 40) {
                            s_hits++;
                            fprintf(stderr, "SPRDATA-TICK[f%d]: %04X:%04X at snap=%d(%s)\n",
                                v2_orig_post_vm_frame, sseg, soff, phase_idx, v2_psnap_names[phase_idx]);
                        }
                        s_prev = cs2;
                    }
                }
            }
            // Real-vs-shadow FS drift detector for the same cell word.
            static int drift_hits = 0;
            if (drift_hits < 40) {
                uint16_t sw = ld16u(g_engine.mem.fs + v2_a2_softwp_fs_moff);
                if (sw != w) {
                    drift_hits++;
                    fprintf(stderr, "A2WP-FSDRIFT[f%d]: real=%04X shadow=%04X at snap=%d(%s)\n",
                        v2_orig_post_vm_frame, w, sw, phase_idx, v2_psnap_names[phase_idx]);
                }
            }
        }
    }
}

// Compare v2 shadow against snapshot for previous phase. Dumps first divergence
// in watched addresses → tells you which phase introduced the drift.
// Called from v2 phase entry. `prev_phase_idx` = the phase whose end snapshot
// we expect v2 shadow to match BEFORE this phase modifies anything.
// C3-lite: per-phase divergence stats for final report.
// _compares: total v2_compare_phase_snap calls. _diverges: calls that found ≥1 diff.
static uint64_t v2_psnap_compare_count[V2_PSNAP_COUNT] = {0};
static uint64_t v2_psnap_diverge_count[V2_PSNAP_COUNT] = {0};

void v2_compare_phase_snap(int prev_phase_idx, const char* my_phase_name) {
    if (prev_phase_idx < 0 || prev_phase_idx >= V2_PSNAP_COUNT) return;
    static bool _first_call[V2_PSNAP_COUNT] = {0};
    if (!_first_call[prev_phase_idx]) {
        _first_call[prev_phase_idx] = true;
        fprintf(stderr, "V2-PSNAP-COMPARE-FIRST[at %s, prev=%s, valid=%d]: f=%d\n",
            my_phase_name, v2_psnap_names[prev_phase_idx],
            v2_psnap_valid[prev_phase_idx] ? 1 : 0, v2_orig_post_vm_frame);
    }
    if (!v2_psnap_valid[prev_phase_idx]) return;
    // Stale-snap gate (№52 part 3): a blocking loop can run BETWEEN the
    // snapped orig point and this compare (e.g. FRAME_BEGIN → 10138/11BA5
    // loops → PRE_VM of the SAME frame). The loop's per-iter mirrors
    // legally rewrite DS (page flips → 92F7/F9/FB), so comparing against a
    // snap that is >2 ticks old only measures the loop length, not parity
    // (observed snap_age=1147 phantom). The loop itself is verified by the
    // per-iter lockstep + the next FRESH snap pairs. Visible, never silent.
    {
        int age = g_engine.game_frame - v2_psnap_frame[prev_phase_idx];
        if (age > 2) {
            v2_psnap_stale_count++;
            static int stale_prints = 0;
            if (stale_prints < 4) {
                stale_prints++;
                fprintf(stderr, "V2-PSNAP-STALE[%llu]: prev=%s at %s age=%d — "
                        "blocking loop ran since the snap; compare skipped\n",
                        (unsigned long long)v2_psnap_stale_count,
                        v2_psnap_names[prev_phase_idx], my_phase_name, age);
            }
            return;
        }
    }
    v2_psnap_compare_count[prev_phase_idx]++;
    v2_judge_add(V2_JS_PSNAP_COMPARE);
    // M1 call-parity: v2's cumulative call vector must equal the orig vector
    // captured with this snap. A skew names the exact procedure whose call
    // count diverged — even when the call has no DS trace.
    // The pre-mirror prefix (title/logo/intro up to the FIRST compared snap)
    // is modelled by v2 through the DS/VGA channels, not call-for-call — its
    // orig-side counts are captured once as a VISIBLE base (logged, never a
    // silent skip) and subtracted; any skew after that point is real.
    {
        static bool cc_base_taken = false;
        static int64_t cc_base[CC_COUNT] = {0};
        if (!cc_base_taken) {
            cc_base_taken = true;
            char buf[512]; int off = 0;
            for (int id = 0; id < CC_COUNT; id++) {
                cc_base[id] = (int64_t)v2_cc_snap[prev_phase_idx][id] - (int64_t)v2_cc_v2[id];
                if (cc_base[id])
                    off += snprintf(buf + off, sizeof(buf) - off, " %s%+lld",
                                    v2_cc_names[id], (long long)cc_base[id]);
            }
            fprintf(stderr, "V2-CALLPAR-BASE[f%d %s]:%s\n",
                    v2_orig_post_vm_frame, v2_psnap_names[prev_phase_idx],
                    off ? buf : " (all zero)");
        }
        static int cc_prints[CC_COUNT] = {0};
        v2_judge_add(V2_JS_CALL_PARITY);
        for (int id = 0; id < CC_COUNT; id++) {
            int64_t o = (int64_t)v2_cc_snap[prev_phase_idx][id] - cc_base[id];
            int64_t v = (int64_t)v2_cc_v2[id];
            if (o != v && cc_prints[id] < 4) {
                cc_prints[id]++;
                fprintf(stderr,
                    "V2-CALLPAR[f%d %s]: sub_%s orig=%lld v2=%lld (%+lld)\n",
                    v2_orig_post_vm_frame, v2_psnap_names[prev_phase_idx],
                    v2_cc_names[id], (long long)o, (long long)v, (long long)(v - o));
            }
        }
    }
    // Architectural phase-misalignment skip: at FRAME_BEGIN snap, orig captures
    // real_ds BEFORE its own sub_12352 runs (seg000:1961). v2 at PRE_VM entry
    // has already received V2_PHASE_INPUT_UPDATE signal (fired at end of orig
    // sub_12352, seg000:5939), so shadow input fields = POST-sub_12352 state.
    // Snap=pre vs shadow=post differs by design. Input fields are still verified
    // at all later PSNAP points (PRE_VM_END, VM_END, etc.) where snap+shadow are
    // at same logical timepoint.
    auto skip_addr = [&](uint16_t addr) -> bool {
        if (prev_phase_idx == V2_PSNAP_FRAME_BEGIN) {
            if (addr == 0x3B6 || addr == 0x3B8 || addr == 0x3BA) return true;
        }
        return false;
    };
    // Async INT9 pair word_30bbc/30bbe: render thread updates it at its own
    // tick — a snap taken mid-frame can differ from shadow by pure timing
    // (it fired PRE_VM_END on the replay's FINAL frame). DS-verify already
    // skips this pair in v2_ds_skip_ranges. PSNAP soft-skips it
    // SYMMETRICALLY but keeps the event VISIBLE (never-weaken-verify rule):
    // logged + counted in the summary, just not fatal.
    auto soft_skip_async = [&](uint16_t addr, uint16_t snap_v, uint16_t shadow_v) -> bool {
        if (addr != 0x86DC && addr != 0x86DE) return false;
        if (snap_v == shadow_v) return false;
        v2_psnap_async86_count++;
        static int prints = 0;
        if (prints < 4) {
            prints++;
            fprintf(stderr, "V2-PSNAP-ASYNC86[%llu]: phase=%s addr=0x%04X snap=%04X shadow=%04X (INT9 race, soft-skip)\n",
                    (unsigned long long)v2_psnap_async86_count,
                    v2_psnap_names[prev_phase_idx], addr, snap_v, shadow_v);
        }
        return true;
    };
    // Per-(phase, address) one-shot to avoid log flooding.
    static bool _found[V2_PSNAP_COUNT][512] = {};
    const uint8_t* snap = v2_psnap_ds[prev_phase_idx];
    uint8_t* shadow = v2_vm_shadow_ds;
    int wn = (v2_psnap_watch_count > 512) ? 512 : v2_psnap_watch_count;
    bool first = true;
    bool any_diff_this_call = false;
    for (int wi = 0; wi < wn; wi++) {
        uint16_t addr = v2_psnap_watch[wi];
        if (skip_addr(addr)) continue;
        uint16_t snap_v = ld16u(snap + addr);
        uint16_t shadow_v = ld16u(shadow + addr);
        if (soft_skip_async(addr, snap_v, shadow_v)) continue;
        if (snap_v != shadow_v) any_diff_this_call = true;
        if (_found[prev_phase_idx][wi]) continue;
        if (snap_v != shadow_v) {
            _found[prev_phase_idx][wi] = true;
            if (first) {
                fprintf(stderr, "V2-PSNAP-DIVERGE[after %s, at %s entry, f=%d snap_age=%d]:\n",
                    v2_psnap_names[prev_phase_idx], my_phase_name, v2_psnap_frame[prev_phase_idx],
                    g_engine.game_frame - v2_psnap_frame[prev_phase_idx]);
                first = false;
            }
            fprintf(stderr, "  addr=0x%04X orig_snap=%04X shadow=%04X (diff=%+d)\n",
                addr, snap_v, shadow_v, (int16_t)(shadow_v - snap_v));
#ifdef HEADLESS
            char buf[200];
            snprintf(buf, sizeof(buf), "phase=%s addr=0x%04X orig=%04X v2=%04X (diff=%+d)",
                v2_psnap_names[prev_phase_idx], addr, snap_v, shadow_v, (int16_t)(shadow_v - snap_v));
            headless_dump_divergence("PSNAP", v2_psnap_frame[prev_phase_idx], buf);
#endif
        }
    }
    if (any_diff_this_call) v2_psnap_diverge_count[prev_phase_idx]++;
}

uint64_t v2_psnap_async86_count = 0;
uint64_t v2_psnap_stale_count = 0;   // №52 part 3: stale-snap compare skips (visible)
void v2_dump_psnap_summary() {
    fprintf(stderr, "\n========== PSNAP DIVERGENCE SUMMARY ==========\n");
    fprintf(stderr, "%-22s %10s %10s %8s\n", "phase", "compares", "diverges", "rate%");
    int total_c = 0, total_d = 0;
    for (int i = 0; i < V2_PSNAP_COUNT; i++) {
        uint64_t c = v2_psnap_compare_count[i];
        uint64_t d = v2_psnap_diverge_count[i];
        total_c += c; total_d += d;
        if (c == 0) continue;
        double rate = (double)d * 100.0 / (double)c;
        fprintf(stderr, "%-22s %10llu %10llu %7.1f%%\n",
                v2_psnap_names[i], (unsigned long long)c, (unsigned long long)d, rate);
    }
    fprintf(stderr, "%-22s %10d %10d %7.1f%%\n", "TOTAL", total_c, total_d,
            total_c ? (double)total_d * 100.0 / (double)total_c : 0.0);
    if (v2_psnap_async86_count)
        fprintf(stderr, "async INT9 0x86DC/DE soft-skips: %llu (visible, non-fatal)\n",
                (unsigned long long)v2_psnap_async86_count);
    fprintf(stderr, "==============================================\n");
#ifndef V2_ONLY
    v2_judge_report();   // how much every sensor compared (tests/judge_alive.sh); the game build has no judge
#endif
}

// Compare v2 shadow hash against orig snapshot at the same sub-function boundary.
// On mismatch, dumps timepoint-aligned byte diffs (shadow vs orig snapshot bytes
// recorded at the same sub-function boundary on orig side).
// One-shot per idx to keep output clean — useful as "first divergence" tool.
void v2_postvm_check_hash(uint8_t* shadow, const char* label, int idx) {
    static bool first_seen[5] = {0};
    if (!g_engine.in_phase_post_vm) return; // skip when called from sub_11080 / init paths
    if (idx < 0 || idx >= 5) return;
    if (first_seen[idx]) return;
    if (!v2_orig_post_vm_ds_valid[idx]) return;
    v2_judge_add(V2_JS_POSTVM_HASH);
    uint32_t h_orig = v2_orig_post_vm_ds_hash[idx];
    uint32_t h_v2 = v2_ds_hash(shadow);
    if (h_v2 == h_orig) return;
    first_seen[idx] = true;
    fprintf(stderr, "V2-POSTVM-HASH[%s pre=%d post=%d rec=%d]: v2=%08X orig=%08X DIVERGE\n",
        label, g_engine.game_frame, g_engine.post_vm_iter, v2_orig_post_vm_frame, h_v2, h_orig);
    // Timepoint-aligned byte diff: orig snapshot at idx vs shadow now (v2 finished
    // its sub-function with same idx). Same logical time-point on both sides.
    uint8_t* o = v2_orig_post_vm_ds_bytes[idx];
    int dc = 0;
    for (uint32_t j = 0; j < 0x10000 && dc < 24; j++) {
        if (v2_ds_hash_skip(j & ~3u)) continue;
        if (o[j] != shadow[j]) {
            fprintf(stderr, "  BYTE-DIFF[%d]: addr=0x%04X orig_snap=%02X shadow=%02X\n",
                dc, j, o[j], shadow[j]);
            dc++;
        }
    }
    // Dump v2 collision-VM ring buffer for current and previous frame.
    v2_coll_ring_dump(v2_orig_post_vm_frame, "V2-COLL-RING-DUMP");
    orig_coll_ring_dump(v2_orig_post_vm_frame, "ORIG-COLL-RING-DUMP");
}

// Snapshot of orig DS taken right after orig sub_115d2 completes.
// Used by v2 to compare sub_115d2 output (exact same point in execution).
uint8_t v2_115d2_snapshot[0x10000];
bool v2_115d2_snapshot_valid = false;

// Called from seg000 right after orig sub_115d2 completes.
// Saves exact orig DS state for v2 comparison.
void v2_save_115d2_snapshot(uint8_t* orig_ds) {
    memcpy(v2_115d2_snapshot, orig_ds, 0x10000);
    v2_115d2_snapshot_valid = true;
}
