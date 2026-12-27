// ds_verify.cpp — the DS and segment comparisons of test mode, and the skip set they share.
#include <cstdint>
#include <cstdio>
#include "verify/ds_verify.h"
#include "debug/probes.h"
#include "engine/camera.h"
#include "engine/ds_hash.h"
#include "engine/engine.h"
#include "engine/fntest.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/vm_core.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "engine/words.h"
#include "headless/headless_dump.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_hash_hot.h"   // (IV) -O2 island for the replay-verify hash kernels
#include "v2_render_funcs.h"
#include "verify/judge.h"
#include "verify/psnap.h"

// (The mirror's own invariants — #5 object table consistency, #6 VGA page state, #9 object cross-references — stand
// in debug/invariants.cpp: every build runs them.)
// (The verify skip ranges — the table v2_ds_skip_ranges, v2_ds_hash_skip over it — and v2_ds_hash stand in
// engine/ds_hash.cpp: the game's co-op frame check and its DS hash diagnostic take the same hash over the same set.)

// ============================================================================
// Audio slot leak detector (B2).
// Proactively detects stale handles in DS slot table (ds:0x990C..0x991E)
// BEFORE the FRAME_BEGIN cleanup hides them. Frame-level signal is much faster
// than ear-test for catching bugs like the elevator/platform sound regression
// A slot holding handle X where X is no longer active in the pool means
// the natural-end of that SFX wasn't propagated back to DS by the AIL ISR
// (which SDL port can't replicate without race). Reports also when the count
// of "DS-tracked slots" disagrees with "pool active SFX count" — net leak.
// Per-slot persistence counter flags chronic leaks (>60 frames stale).
// ============================================================================
static const uint16_t v2_audio_slot_h_off[4] = {0x990E, 0x9910, 0x9912, 0x9914};
static const uint16_t v2_audio_slot_s_off[4] = {0x9918, 0x991A, 0x991C, 0x991E};

// Per-(side, slot) stale-frame counters: side=0 real, 1=shadow. Reset on clear.
[[maybe_unused]] static int v2_audio_stale_streak[2][4] = {{0}};
// Per-(side, slot) one-shot first-leak log gate.
[[maybe_unused]] static bool v2_audio_first_leak_logged[2][4] = {{false}};

// v2_verify_audio_slots (SDL-pool leak checker) removed with the pools —
// the native driver owns slot lifecycle; the DS-vs-DS symmetry check remains.

// Symmetry verify: orig + v2 DS slot tables must show identical staleness pattern
// (same handles in same slots, same active/stale state). If diverged, v2's cleanup
// logic isn't synced with orig's DS slot state. Called once at FRAME_BEGIN after
// individual side verifies. Only meaningful in test mode. Caller passes both
// pointers.
void v2_verify_audio_slots_symmetry(uint8_t* real_ds, uint8_t* shadow_ds, int frame) {
    if (!real_ds || !shadow_ds) return;
    v2_judge_add(V2_JS_AUDIO_SLOTS);
    for (int i = 0; i < 4; i++) {
        uint16_t r_h = ld16u(real_ds   + v2_audio_slot_h_off[i]);
        uint16_t s_h = ld16u(shadow_ds + v2_audio_slot_h_off[i]);
        uint16_t r_s = ld16u(real_ds   + v2_audio_slot_s_off[i]);
        uint16_t s_s = ld16u(shadow_ds + v2_audio_slot_s_off[i]);
        if (r_h != s_h || r_s != s_s) {
            static bool _logged[4] = {false};
            if (!_logged[i]) {
                _logged[i] = true;
                fprintf(stderr, "V2-AUDIO-ASYMMETRY[f%d]: slot=%d real(h=%04X,s=%04X) != shadow(h=%04X,s=%04X)\n",
                    frame, i, r_h, r_s, s_h, s_s);
#ifdef HEADLESS
                char buf[128];
                snprintf(buf, sizeof(buf), "slot=%d real(h=%04X,s=%04X) shadow(h=%04X,s=%04X)", i, r_h, r_s, s_h, s_s);
                headless_dump_divergence("audio-sym", frame, buf);
#endif
            }
        }
    }
}
int v2_fntest_ds_skip(uint32_t addr) {
    return v2_ds_hash_skip(addr) ? 1 : 0;
}

// ============================================================================
// ============================================================================
// Post-game-loop verification functions
// ============================================================================

// The far walk against the original's own memory (engine/memory.h v2_far_get). Around the end of every allocation
// the original made — its last 32 bytes, the control block DOS put behind it, the first 32 bytes of the next
// allocation — the byte the mirror finds at a far address must be the original's at that address: the order of the
// allocations, their sizes and the control blocks between them are what the walk models. Once, after the init — the
// allocations never move. Behind the last allocation lies free memory: only its own last bytes are compared.
static void v2_vm_verify_far_seams() {
    static const uint16_t seg_words[] = { DS_SEG_TILEGFX, DS_SEG_GS, DS_SEG_TILEDATA, DS_SEG_TILEMAP, DS_SEG_FS,
                                          DS_SEG_SPRITE, DS_SEG_SOUND_BASE, DS_SEG_CHUNK, DS_SEG_ANIM };
    if (!v2_m2c_base) return;
    int diffs = 0;
    for (uint16_t word : seg_words) {
        const uint16_t seg = ld16u(v2_vm_real_ds_ptr + word);
        const uint16_t paragraphs = seg ? v2_get_alloc_size_para(seg) : 0;
        if (!paragraphs) continue;
        const bool has_next = v2_get_alloc_size_para((uint16_t)(seg + paragraphs + 1)) != 0;
        const uint16_t tail = (uint16_t)(seg + paragraphs - 2);   // 32 bytes before the allocation's end
        const int n = has_next ? 32 + 16 + 32 : 32;
        v2_judge_add(V2_JS_FAR_SEAMS, (uint64_t)n);
        for (int k = 0; k < n; k++) {
            const uint8_t orig = v2_m2c_base[(uint32_t)tail * 16u + (uint32_t)k];
            const uint8_t mine = v2_far_get(tail, (uint16_t)k, g_game);
            if (orig == mine) continue;
            if (diffs < 16)
                fprintf(stderr, "V2-FAR-SEAM: %04X:%04X — byte %d from 32 before the end of the allocation at %04X (%04X paragraphs): orig=%02X v2=%02X\n",
                        tail, k, k, seg, paragraphs, orig, mine);
            diffs++;
        }
    }
    if (diffs) {
        fprintf(stderr, "V2-FAR-SEAM: %d bytes differ\n", diffs);
#ifdef HEADLESS
        char buf[64]; snprintf(buf, sizeof(buf), "%d bytes around the allocations' ends", diffs);
        headless_dump_divergence("far-seam", 0, buf);
#endif
    }
}

// Post-init verification: compare ALL segments after init, before game loop.
void v2_vm_verify_after_init(uint16_t ds_val) {
    if (!v2_vm_real_ds_ptr || !g_engine.world_loaded) return;
    v2_judge_add(V2_JS_AFTER_INIT);
    uint8_t* real = v2_vm_real_ds_ptr;
    uint8_t* shadow = v2_vm_shadow_ds;
    printf("V2-INIT-VERIFY: shadow 92F7=%04X 92F9=%04X 92FB=%04X\n",
           v2gs(shadow).page_draw(), v2gs(shadow).page_shown(), v2gs(shadow).page_bg());
    printf("V2-INIT-VERIFY: real   92F7=%04X 92F9=%04X 92FB=%04X\n",
           v2gs(real).page_draw(), v2gs(real).page_shown(), v2gs(real).page_bg());
    printf("V2-INIT-VERIFY: Comparing all segments after init...\n");
    int ds_diffs = 0;
    int ds_expected = 0;
    // Init-time extra skip ranges (in addition to v2_ds_skip_ranges).
    // These diverge at INIT only (before alloc tracking / op_55 / mutex fixes
    // catch up). Per-frame verify (v2_ds_hash) covers them via mirror mechanisms.
    static const VerifySkip v2_ds_init_extra_skips[] = {
        {0x2E5C, 0x2E7C, "segment addresses (fake seq vs DOS-alloc) — wider than runtime 0x2E6A..0x2E70"},
        {0x8638, 0x863C, "PRNG seed dword_30b19 (time() vs INT21/2Ch)"},
        // 0xA39C in main skip table — runtime VGA interrupt race covers init too
        {0xA39A, 0xA39A, "render counter neighbor (race at init)"},
        {0x1354, 0x1354, "obj 0 active/code_seg low word (fake vs real seg)"},
        {0x1356, 0x1356, "obj 0 active/code_seg high word"},
    };
    auto is_skipped = [&](uint32_t off) -> bool {
        for (const auto& r : v2_ds_skip_ranges)
            if (off >= r.start && off <= r.end) return true;
        for (const auto& r : v2_ds_init_extra_skips)
            if (off >= r.start && off <= r.end) return true;
        return false;
    };
    for (uint32_t i = 0; i < 0x10000; i += 2) {
        if (ld16u(real + i) != ld16u(shadow + i)) {
            if (is_skipped(i)) { ds_expected++; continue; }
            // ---- Unexpected diffs ----
            if (ds_diffs < 30)
                printf("  DS[0x%04X]: real=0x%04X shadow=0x%04X\n",
                       (uint16_t)i, ld16u(real+i), ld16u(shadow+i));
            ds_diffs++;
        }
    }
    printf("  DS: %d unexpected diffs, %d expected diffs\n", ds_diffs, ds_expected);

    auto cmp_seg = [&](const char* name, uint8_t* shadow_buf, uint32_t size, uint16_t ds_addr) {
        uint16_t seg = ld16u(real + ds_addr);
        if (!seg || !v2_m2c_base) { printf("  %s: segment=0 (skip)\n", name); return; }
        uint8_t* real_buf = v2_m2c_base + (uint32_t)seg * 16;
        int diffs = 0;
        for (uint32_t i = 0; i < size; i += 2) {
            if (ld16u(real_buf + i) != ld16u(shadow_buf + i)) diffs++;
        }
        printf("  %s: %d diffs (seg=0x%04X)\n", name, diffs, seg);
    };
    // Compare segments using ALLOC sizes (not full 64KB — reading past alloc hits adjacent segments)
    cmp_seg("TILEMAP", g_engine.mem.tilemap, 0x3130, DS_SEG_TILEMAP);       // 0x313 para
    cmp_seg("TILEGFX", g_engine.mem.tilegfx, 0x8B80, DS_SEG_TILEGFX);       // 0x8B8 para
    cmp_seg("ANIMDATA", g_engine.mem.animdata, 0xC000, DS_SEG_ANIM);      // 0xC00 para
    cmp_seg("GS", g_engine.mem.gs, 0x2000, DS_SEG_GS);                  // 0x200 para
    // shadow_sound now mirrors full 0xE47-paragraph buffer at ds:0x992C, not just chunk 3.
    cmp_seg("SOUND", g_engine.mem.sound, 0xE470, 0x992C);            // 0xE47 para
    cmp_seg("CHUNK", g_engine.mem.chunk, V2_CHUNK_SHADOW_SIZE, DS_SEG_CHUNK); // 0x2ABA para
    cmp_seg("GS_TILEDATA", g_engine.mem.gs_tiledata, 0x3600, 0x2E5D); // 0x360 para
    printf("  v2_vm_tile_dirty_13fc2 calls: %d\n", g_engine.tile_dirty_calls);
    // FS detailed diffs — dump first 20, track range
    {
        uint16_t seg = v2gs(real).seg_fs();
        if (seg && v2_m2c_base) {
            uint8_t* rb = v2_m2c_base + (uint32_t)seg * 16;
            int cnt = 0;
            uint32_t first_diff = 0xFFFF, last_diff = 0;
            int total = 0;
            int real_nonzero = 0, shadow_nonzero = 0;
            for (uint32_t i = 0; i < 0xC080; i += 2) {
                uint16_t rv = ld16u(rb+i);
                uint16_t sv = ld16u(g_engine.mem.fs+i);
                if (rv != sv) {
                    total++;
                    if (i < first_diff) first_diff = i;
                    if (i > last_diff) last_diff = i;
                    if (rv != 0) real_nonzero++;
                    if (sv != 0) shadow_nonzero++;
                    if (cnt < 20) {
                        printf("  FS[0x%04X]: real=%04X shadow=%04X\n",
                               (uint16_t)i, rv, sv);
                    }
                    cnt++;
                }
            }
            printf("  FS diffs: total=%d range=[0x%04X..0x%04X] real_nonzero=%d shadow_nonzero=%d\n",
                   total, (uint16_t)first_diff, (uint16_t)last_diff, real_nonzero, shadow_nonzero);
            // Check: cols and rows
            uint16_t fs_cols = v2gs(real).map_bp();
            uint16_t fs_rows = v2gs(real).map_height();
            uint16_t stride = v2gs(real).fs_page_stride();
            printf("  FS layout: cols=%d rows=%d used=%d stride=0x%04X\n",
                   fs_cols, fs_rows, fs_rows*fs_cols*8, stride);
        }
    }
    // FS: v2_scroll_init_173c7 fills rows*cols*8 bytes. Rest is VGA 3-page data (sub_16ded).
    // Compare only the portion v2 fills: rows * (cols*4 + cols*4) = rows * cols * 8.
    {
        uint16_t fs_cols = v2gs(shadow).map_bp();
        uint16_t fs_rows = v2gs(shadow).map_height();
        uint32_t fs_used = (uint32_t)fs_rows * fs_cols * 8;
        if (fs_used > 0xC080) fs_used = 0xC080;
        cmp_seg("FS(used)", g_engine.mem.fs, fs_used, DS_SEG_FS);
        // Also show total for reference
        cmp_seg("FS(total)", g_engine.mem.fs, 0xC080, DS_SEG_FS);
    }
    // Full DS compare: shadow vs real
    {
        int ds_diffs = 0;
        for (uint32_t i = 0; i < 0x10000; i += 2) {
            uint16_t rv = ld16u(real + i);
            uint16_t sv = ld16u(shadow + i);
            if (rv != sv) {
                if (v2_ds_hash_skip(i)) continue;  // centralized skip list
                if (ds_diffs < 50) {
                    printf("V2-INIT-DS: 0x%04X: real=%04X shadow=%04X\n", (uint16_t)i, rv, sv);
                }
                ds_diffs++;
            }
        }
        printf("V2-INIT-DS: total diffs=%d\n", ds_diffs);
    }
    v2_vm_verify_far_seams();
    printf("V2-INIT-VERIFY: Done.\n");
}

// #1: Full DS compare after game loop (sub_1386b..sub_1064b)
void v2_vm_verify_game_loop(uint16_t ds_val) {
    if (!v2_vm_real_ds_ptr) return;
    v2_hw_wp_drain(); // drain HW watchpoint right before comparison
    uint8_t* real = v2_vm_real_ds_ptr;
    uint8_t* shadow = v2_vm_shadow_ds;
    static int gl_err = 0;
    static int gl_frame = 0;
    gl_frame++;
    if (!g_engine.frame_active) {
        printf("V2-GAMELOOP[%d]: SKIPPED (transition frame, g_engine.frame_active=false) real_level=0x%04X shadow_level=0x%04X real_0334=0x%04X shadow_0334=0x%04X\n",
               gl_frame, v2gs(real).level(), v2gs(shadow).level(),
               v2gs(real).frame_flags(), v2gs(shadow).frame_flags());
        return;
    }
    v2_judge_add(V2_JS_GAMELOOP);
    for (uint32_t i = 0; i < 0x10000 && gl_err < 200; i += 2) {
        uint16_t rv = ld16u(real + i);
        uint16_t sv = ld16u(shadow + i);
        if (rv != sv) {
            if (v2_ds_hash_skip(i)) continue;  // centralized skip list
            printf("V2-GAMELOOP[%d]: DS DIFF at 0x%04X: real=0x%04X shadow=0x%04X\n",
                   gl_frame, (uint16_t)i, rv, sv);
            // On FIRST ever diff, dump VM post-state for debugging
            { static bool _first_diff = false;
              if (!_first_diff) { _first_diff = true;
                fprintf(stderr, "V2-FIRST-DIFF[f%d]: addr=0x%04X real=%04X shadow=%04X level=%04X\n",
                    gl_frame, (uint16_t)i, rv, sv, v2gs(shadow).level());
                // Dump nearby DS for context
                for (int j = -4; j <= 4; j += 2) {
                    uint16_t a = (uint16_t)(i + j);
                    fprintf(stderr, "  DS[%04X]: real=%04X shadow=%04X\n", a,
                        ld16u(real + a), ld16u(shadow + a));
                }
#ifdef HEADLESS
                char buf[160];
                snprintf(buf, sizeof(buf), "addr=0x%04X real=%04X v2=%04X (level=0x%04X)",
                    (uint16_t)i, rv, sv, v2gs(shadow).level());
                headless_dump_divergence("gameloop", gl_frame, buf);
#endif
              }
            }
            gl_err++;
        }
    }
    // Full per-segment compare — shadow_X vs orig m+seg*16, bounded by alloc size.
    // Table-driven: all 7 segments use same helper (unified step 10).
    // log_zero_period: > 0 enables "0 diffs every N frames" log (for steady-state segs);
    // max_diffs: how many byte diffs to print before truncate; bound is shadow buffer size.
    if (v2_m2c_base) {
        struct SegCmp {
            uint16_t ds_off; uint8_t* buf; uint32_t buf_size; const char* name;
            int max_diffs; int log_zero_period;
        };
        SegCmp segs[] = {
            {DS_SEG_TILEGFX, g_engine.mem.tilegfx,     V2_TILEGFX_SHADOW_SIZE,  "TILEGFX",     5,   0},
            {DS_SEG_GS, g_engine.mem.gs,          V2_GS_SHADOW_SIZE,       "GS_MASKS",    5,   0},
            {DS_SEG_TILEMAP, g_engine.mem.tilemap,     V2_TILEMAP_SHADOW_SIZE,  "TILEMAP",     5,   0},
            {DS_SEG_FS, g_engine.mem.fs,          V2_FS_SHADOW_SIZE,       "FS",          5,   0},
            // SOUND: shadow_sound mirrors real ds:0x992C buffer (0xE47 paragraphs of
            // chunks 1+2+3 + sub_10E85 padding), compare from base 0x992C, not 0x2E6B.
            {0x992C, g_engine.mem.sound,       V2_SOUND_SHADOW_SIZE,    "SOUND",       5,   0},
            {DS_SEG_ANIM, g_engine.mem.animdata,    V2_ANIMDATA_SHADOW_SIZE, "ANIMDATA",   10,  30},
            // GS_TILEDATA: beyond alloc size, real m2c memory contains MCB / adjacent
            // segment data via raddr_ aliasing — bound strictly by alloc size.
            {0x2E5D, g_engine.mem.gs_tiledata, V2_GS_TILEDATA_SIZE,     "GS-TILEDATA",10,  30},
        };
        for (size_t si = 0; si < sizeof(segs)/sizeof(segs[0]); si++) {
            auto& s = segs[si];
            uint16_t seg = ld16u(real + s.ds_off);
            if (!seg) continue;
            // The sound arena keeps the window the whole function had, its first 200 calls: the arena opens with the
            // driver's image, which the original's driver works in and the mirror's does not (its interpreter instance
            // runs a copy of the blob, v2_ail_interp.cpp) — a standing difference of five lines a frame that also
            // spends the five-line budget of the arena's other parts. The two driver images want a compare of their own.
            if (s.ds_off == 0x992C && gl_frame > 200) continue;
            uint16_t size_para = v2_get_alloc_size_para(seg);
            uint32_t sz = (uint32_t)size_para * 16;
            if (sz == 0 || sz > s.buf_size) sz = s.buf_size;
            uint8_t* rs = v2_m2c_base + (uint32_t)seg * 16;
            int d = 0;
            for (uint32_t i = 0; i < sz && d < s.max_diffs; i++) {
                if (rs[i] != s.buf[i]) {
                    if (d == 0)
                        fprintf(stderr, "V2-GAMELOOP[%d]: %s DIFFS (alloc=%u):\n",
                                gl_frame, s.name, sz);
                    fprintf(stderr, "  %s[0x%04X]: real=%02X shadow=%02X\n",
                            s.name, (uint16_t)i, rs[i], s.buf[i]);
                    d++;
                }
            }
            // Periodic 0-diff log (steady-state segs like ANIMDATA / GS_TILEDATA)
            if (d == 0 && s.log_zero_period > 0) {
                static int last_zero_frame[8] = {-1,-1,-1,-1,-1,-1,-1,-1};
                static int zero_count[8] = {0};
                if (last_zero_frame[si] != gl_frame) {
                    last_zero_frame[si] = gl_frame;
                    if ((zero_count[si]++ % s.log_zero_period) == 0)
                        fprintf(stderr, "V2-GAMELOOP[%d]: %s 0 diffs in alloc=%u bytes\n",
                                gl_frame, s.name, sz);
                }
            }
        }
    }
}

// Sub-sprite field verify — compare specific fields for all active sub-sprites
void v2_vm_verify_subsprites(uint16_t ds_val) {
    if (!v2_vm_real_ds_ptr) return;
    uint8_t* r = v2_vm_real_ds_ptr;
    uint8_t* s = v2_vm_shadow_ds;
    static int ss_frame = 0;
    ss_frame++;
    // Only check when we have active objects
    uint16_t te = v2gs(s).obj_count();
    if (te == 0) return;
    v2_judge_add(V2_JS_SUBSPRITES);

    static int ss_errs = 0;
    // Field offsets to check: flags, mode, sprite_base, X, Y
    struct { uint16_t off; const char* name; } fields[] = {
        {OBJ_SPRITE_FLAGS, "flags"}, {OBJ_DIRTY_MODE, "mode"}, {0x054D, "sprite"},
        {OBJ_SPRITE_X, "X"}, {OBJ_SPRITE_Y, "Y"}, {OBJ_SPRITE_OFF, "data_ptr"},
        {OBJ_SPRITE_SEG, "spr_seg"}, {OBJ_SUB_SRC_BASE, "base_off"}, {OBJ_SUB_SRC_SEG, "base_seg"},
    };
    // Check slots 0..0x100 (all possible sub-sprites)
    for (uint16_t slot = 0; slot < 0x100 && ss_errs < 100; slot += 2) {
        uint16_t r_flags = ld16u(r + slot + OBJ_SPRITE_FLAGS);
        uint16_t s_flags = ld16u(s + slot + OBJ_SPRITE_FLAGS);
        // Only check active sub-sprites (either side has flags != 0)
        if (r_flags == 0 && s_flags == 0) continue;
        for (auto& f : fields) {
            uint16_t rv = ld16u(r + slot + f.off);
            uint16_t sv = ld16u(s + slot + f.off);
            if (rv != sv) {
                fprintf(stderr, "V2-SS[f%d]: slot=%04X %s: real=%04X shadow=%04X\n",
                    ss_frame, slot, f.name, rv, sv);
                ss_errs++;
            }
        }
    }
}

// FS segment verify — compare shadow FS with real FS
void v2_vm_verify_fs(uint16_t ds_val) {
    if (!v2_vm_real_ds_ptr || !v2_m2c_base) return;
    static int fs_frame = 0;
    fs_frame++;

    uint16_t fs_seg = ld16u(v2_vm_real_ds_ptr + DS_SEG_FS);
    if (fs_seg == 0) return;
    v2_judge_add(V2_JS_FS);
    uint8_t* real_fs = v2_m2c_base + ((uint32_t)fs_seg << 4);
    uint8_t* shad_fs = g_engine.mem.fs;

    // FS grid: 0x2B columns × 0x19 rows (hardcoded in sub_1DE05), word per tile
    uint16_t cols = 0x2B; // 43 tiles wide
    uint16_t rows = 0x19; // 25 tiles tall
    uint32_t used = (uint32_t)cols * rows * 2;
    if (used > V2_FS_SHADOW_SIZE) used = V2_FS_SHADOW_SIZE;

    int diffs = 0;
    static int fs_errs = 0;
    for (uint32_t i = 0; i < used && fs_errs < 100; i += 2) {
        uint16_t rv = ld16u(real_fs + i);
        uint16_t sv = ld16u(shad_fs + i);
        if (rv != sv) {
            if (diffs == 0)
                fprintf(stderr, "V2-FS-VERIFY[f%d]: cols=%d rows=%d used=%d seg=%04X\n",
                    fs_frame, cols, rows, used, fs_seg);
            if (diffs < 10)
                fprintf(stderr, "  FS[0x%04X]: real=%04X shadow=%04X\n", (uint16_t)i, rv, sv);
            diffs++;
            fs_errs++;
        }
    }
    if (diffs > 0)
        fprintf(stderr, "V2-FS-VERIFY[f%d]: total diffs=%d\n", fs_frame, diffs);
}

// #2: Collision bits verify after sub_15546: every object's collision word in the mirror right after its sub_15546
// against the original's DS as it was right after its own (step 2 of the post-VM chain's records, verify/psnap.h).
// Called from the mirror's chain (v2_game_loop_post_vm) — the original has finished its whole chain by then, its live
// DS is two steps further. In the POST_VM phase only, as v2_postvm_check_hash: the level-init paths run the same chain
// against no record of theirs.
void v2_vm_verify_collision(uint8_t* shadow) {
    if (!g_engine.in_phase_post_vm) return;
    uint8_t* real = v2_orig_post_vm_bytes(2);
    if (!real) return;
    v2_judge_add(V2_JS_COLLISION);
    static int coll_err = 0;
    uint16_t table_end = v2gs(real).obj_count();
    for (uint16_t si = 0; (int16_t)si < (int16_t)table_end && coll_err < 20; si += 2) {
        uint16_t r_bits = ld16u(real + si + OBJ_COLL_BITS);
        uint16_t s_bits = ld16u(shadow + si + OBJ_COLL_BITS);
        if (r_bits != s_bits) {
            fprintf(stderr, "V2-COLLISION[f%d]: obj=%d bits DIFF: real=0x%04X shadow=0x%04X\n", g_engine.game_frame, si, r_bits, s_bits);
#ifdef HEADLESS
            if (coll_err == 0) {
                char buf[96];
                snprintf(buf, sizeof(buf), "after sub_15546: obj=%d collision bits real=%04X v2=%04X", si, r_bits, s_bits);
                headless_dump_divergence("collision", g_engine.game_frame, buf);
            }
#endif
            coll_err++;
        }
    }
}

// #3: Tilemap verify — compare shadow tilemap with real FS segment
void v2_vm_verify_tilemap(uint16_t ds_val) {
    if (!v2_vm_real_ds_ptr || !v2_m2c_base) return;
    uint16_t tile_seg = ld16u(v2_vm_real_ds_ptr + DS_SEG_TILEMAP);
    if (tile_seg == 0) return;
    v2_judge_add(V2_JS_TILEMAP);
    uint8_t* real_tm = v2_m2c_base + (uint32_t)tile_seg * 16;
    // Bound by actual alloc size (not shadow buffer size) — reads past alloc hit
    // adjacent segment's MCB header / data, producing m2c flat-memory false positives.
    uint16_t size_para = v2_get_alloc_size_para(tile_seg);
    uint32_t cmp_size = size_para ? (uint32_t)size_para * 16 : V2_TILEMAP_SHADOW_SIZE;
    if (cmp_size > V2_TILEMAP_SHADOW_SIZE) cmp_size = V2_TILEMAP_SHADOW_SIZE;
    static int tm_err = 0;
    for (uint32_t i = 0; i < cmp_size && tm_err < 20; i += 2) {
        uint16_t rv = ld16u(real_tm + i);
        uint16_t sv = ld16u(g_engine.mem.tilemap + i);
        if (rv != sv) {
            printf("V2-TILEMAP: DIFF at 0x%04X: real=0x%04X shadow=0x%04X\n", (uint16_t)i, rv, sv);
            tm_err++;
        }
    }
}

// #4: Object spawn table coverage — objects in viewport should exist in object table
[[maybe_unused]] static void v2_vm_verify_spawn_coverage(uint8_t* shadow) {
    static int spawn_err = 0;
    uint16_t vp_x = v2gs(shadow).viewport_x();
    uint16_t vp_y = v2gs(shadow).viewport_y();
    uint16_t table_end = v2gs(shadow).obj_count();
    for (uint16_t di_off = 0; ; di_off += 0x0E) {
        uint16_t sx = ld16u(shadow + di_off + DS_SPAWN_TABLE);
        if (sx == 0xFFFF) break;
        uint16_t sy = ld16u(shadow + di_off + (DS_SPAWN_TABLE + 2));
        uint16_t hw = ld16u(shadow + di_off + (DS_SPAWN_TABLE + 4));
        uint16_t hh = ld16u(shadow + di_off + (DS_SPAWN_TABLE + 6));
        // Check if in viewport (rough)
        if ((int16_t)(sx + hw) < (int16_t)vp_x) continue;
        if ((int16_t)(sx - hw) > (int16_t)(vp_x + g_engine.view_w)) continue;   // 0x140 = W
        if ((int16_t)(sy + hh) < (int16_t)vp_y) continue;
        if ((int16_t)(sy - hh) > (int16_t)(vp_y + 0xC0)) continue;
        // In viewport — check if spawned
        uint16_t spawn_idx = di_off / 0x0E;
        bool found = false;
        for (uint16_t si = 0; (int16_t)si < (int16_t)table_end; si += 2) {
            if (ld16u(shadow + si + OBJ_CODE_SEG) == 0) continue;
            if (ld16u(shadow + si + OBJ_SPAWN_IDX) == spawn_idx) { found = true; break; }
        }
        if (!found && spawn_err < 10) {
            printf("V2-SPAWN: obj spawn_idx=%d at (%d,%d) in viewport but NOT in object table\n",
                   spawn_idx, sx, sy);
            spawn_err++;
        }
    }
}

// #7: Tile graphics verify — compare shadow tilegfx with real segment
static void v2_vm_verify_tilegfx(uint8_t* real_ds) {
    if (!v2_m2c_base) return;
    uint16_t tgfx_seg = v2gs(real_ds).seg_tilegfx();
    if (tgfx_seg == 0) return;
    uint8_t* real_tg = v2_m2c_base + (uint32_t)tgfx_seg * 16;
    uint16_t size_para = v2_get_alloc_size_para(tgfx_seg);
    uint32_t cmp_size = size_para ? (uint32_t)size_para * 16 : V2_TILEGFX_SHADOW_SIZE;
    if (cmp_size > V2_TILEGFX_SHADOW_SIZE) cmp_size = V2_TILEGFX_SHADOW_SIZE;
    static int tg_err = 0;
    for (uint32_t i = 0; i < cmp_size && tg_err < 10; i += 2) {
        if (ld16u(real_tg + i) != ld16u(g_engine.mem.tilegfx + i)) {
            printf("V2-TILEGFX: DIFF at 0x%04X: real=0x%04X shadow=0x%04X\n",
                   (uint16_t)i, ld16u(real_tg + i), ld16u(g_engine.mem.tilegfx + i));
            tg_err++;
        }
    }
}

// #10: Sprite base verify — object sprite_base points to valid resource
static void v2_vm_verify_sprite_bases(uint8_t* shadow) {
    static int spr_err = 0;
    uint16_t table_end = v2gs(shadow).obj_count();
    for (uint16_t si = 0; (int16_t)si < (int16_t)table_end && spr_err < 10; si += 2) {
        if (ld16u(shadow + si + OBJ_CODE_SEG) == 0) continue;
        uint16_t sprite_base = ld16u(shadow + si + OBJ_SPRITE_BASE);
        // sprite_base should be in the loaded resource table ds:0x12ED
        if (sprite_base == 0) continue; // 0 is valid (no sprite / 0xFFFF chunk)
        bool found = false;
        for (uint16_t rdi = 0; rdi < 0x40; rdi += 2) {
            if (ld16u(shadow + rdi + DS_SPRITE_RES_BASE) == sprite_base) { found = true; break; }
        }
        if (!found && spr_err < 10) {
            printf("V2-SPRITE: obj=%d sprite_base=0x%04X not in resource table ds:DS_SPRITE_RES_BASE\n",
                   si, sprite_base);
            spr_err++;
        }
    }
}

// #11: Animation data segment verify (0x2E67) — should be read-only
static void v2_vm_verify_animdata(uint8_t* real_ds) {
    if (!v2_m2c_base || !g_engine.mem.animdata_valid) return;
    uint16_t anim_seg = v2gs(real_ds).seg_anim();
    if (anim_seg == 0) return;
    uint8_t* real_ad = v2_m2c_base + (uint32_t)anim_seg * 16;
    uint16_t size_para = v2_get_alloc_size_para(anim_seg);
    uint32_t cmp_size = size_para ? (uint32_t)size_para * 16 : V2_ANIMDATA_SHADOW_SIZE;
    if (cmp_size > V2_ANIMDATA_SHADOW_SIZE) cmp_size = V2_ANIMDATA_SHADOW_SIZE;
    static int ad_err = 0;
    for (uint32_t i = 0; i < cmp_size && ad_err < 10; i += 2) {
        if (ld16u(real_ad + i) != ld16u(g_engine.mem.animdata + i)) {
            printf("V2-ANIMDATA: DIFF at 0x%04X: real=0x%04X shadow=0x%04X\n",
                   (uint16_t)i, ld16u(real_ad + i), ld16u(g_engine.mem.animdata + i));
            ad_err++;
        }
    }
}

// #12: GS segment verify (0x2E61) — tile masks, should be read-only
static void v2_vm_verify_gs(uint8_t* real_ds) {
    if (!v2_m2c_base || !g_engine.mem.gs_valid) return;
    uint16_t gs_seg = v2gs(real_ds).seg_gs();
    if (gs_seg == 0) return;
    uint8_t* real_gs = v2_m2c_base + (uint32_t)gs_seg * 16;
    uint16_t size_para = v2_get_alloc_size_para(gs_seg);
    uint32_t cmp_size = size_para ? (uint32_t)size_para * 16 : V2_GS_SHADOW_SIZE;
    if (cmp_size > V2_GS_SHADOW_SIZE) cmp_size = V2_GS_SHADOW_SIZE;
    static int gs_err = 0;
    for (uint32_t i = 0; i < cmp_size && gs_err < 10; i += 2) {
        if (ld16u(real_gs + i) != ld16u(g_engine.mem.gs + i)) {
            printf("V2-GS: DIFF at 0x%04X: real=0x%04X shadow=0x%04X\n",
                   (uint16_t)i, ld16u(real_gs + i), ld16u(g_engine.mem.gs + i));
            gs_err++;
        }
    }
}

// #14: Chunk buffer segment verify (0x2E77)
static void v2_vm_verify_chunk(uint8_t* real_ds) {
    if (!v2_m2c_base || !g_engine.mem.chunk_valid) return;
    uint16_t chunk_seg = v2gs(real_ds).seg_chunk();
    if (chunk_seg == 0) return;
    uint8_t* real_ch = v2_m2c_base + (uint32_t)chunk_seg * 16;
    uint16_t size_para = v2_get_alloc_size_para(chunk_seg);
    uint32_t cmp_size = size_para ? (uint32_t)size_para * 16 : V2_CHUNK_SHADOW_SIZE;
    if (cmp_size > V2_CHUNK_SHADOW_SIZE) cmp_size = V2_CHUNK_SHADOW_SIZE;
    static int ch_err = 0;
    for (uint32_t i = 0; i < cmp_size && ch_err < 10; i += 2) {
        if (ld16u(real_ch + i) != ld16u(g_engine.mem.chunk + i)) {
            printf("V2-CHUNK: DIFF at 0x%04X: real=0x%04X shadow=0x%04X\n",
                   (uint16_t)i, ld16u(real_ch + i), ld16u(g_engine.mem.chunk + i));
            ch_err++;
        }
    }
}

// Combined: verify all segments at once.
// Not verified here (intentional gaps):
//   FS-vs-ES cross-check — ES holds raw tile indices (1 word/tile), FS holds
//     RENDERED tile data (4 bytes × 2 rows/tile). Different formats; byte-compare
//     meaningless. Coverage: verify_tilemap (ES) + verify_fs (FS) separately.
//   SOUND segment — v2 doesn't load XMIDI via shadow (SDL audio boundary), chunk_id
//     diverges by design. Game code reads sound seg ONLY in sub_177bb (commented
//     in v2). Coverage: v2_audit_* event-level SFX/music tracking.
void v2_vm_verify_all_segments(uint16_t ds_val) {
    if (!v2_vm_real_ds_ptr) return;
    v2_judge_add(V2_JS_SEGMENTS);
    v2_vm_verify_tilegfx(v2_vm_real_ds_ptr);
    v2_vm_verify_sprite_bases(v2_vm_shadow_ds);
    v2_vm_verify_animdata(v2_vm_real_ds_ptr);
    v2_vm_verify_gs(v2_vm_real_ds_ptr);
    v2_vm_verify_chunk(v2_vm_real_ds_ptr);
}

// Post-VM DS compare: check specific fields that appear as diffs at GAMELOOP
// Universal per-phase DS verify. Call at END of each phase.
// Compares full DS, reports first mismatch with phase name.
int v2_phase_verify_frame = 0;
void v2_phase_verify(const char* phase) {
    // Per-phase divergence trap. Uses generic v2_phase_diverge_trap; watch list and
    // found state are static here so the trap fires once per (address, run).
    static const uint16_t watch[] = { 0x0034, 0x077C, 0x14E4, 0x150C, 0x1764 };
    static bool found[sizeof(watch)/sizeof(watch[0])] = {0};
    char label[64];
    snprintf(label, sizeof(label), "PHASE-%s f%d", phase, v2_phase_verify_frame);
    v2_judge_add(V2_JS_PHASE_TRAP);
    v2_phase_diverge_trap(v2_vm_shadow_ds, label,
                           watch, sizeof(watch)/sizeof(watch[0]), found);
}

// ============================================================================
// Per-frame divergence detector: the first time a column of an object differs, by name of the column. Runs at
// FRAME_END.
// ============================================================================
void v2_frame_end_verify() {
    if (!v2_vm_real_ds_ptr) return;
    static int _frame = 0; _frame++;
    if (_frame < 5) return; // skip boot transitions
    v2_judge_add(V2_JS_FRAME_END);

    uint8_t* s = v2_vm_shadow_ds;
    uint8_t* r = v2_vm_real_ds_ptr;
    uint16_t lvl = v2gs(s).level();

    // ---- 1) The objects' columns ----
    // The type (another record means the orig has made another object in the slot, or a viking died on one side),
    // who moves it, the timer, the velocities, the place in its script and in its animation: each across all slots.
    static const uint16_t per_obj_offsets[] = {
        OBJ_TYPE, OBJ_MOVED_BY, OBJ_TIMER, OBJ_VEL_Y, OBJ_VEL_X, OBJ_PC, OBJ_ANIM_PC,
    };
    static bool per_obj_logged[sizeof per_obj_offsets / sizeof per_obj_offsets[0]][256] = {};
    int field_idx = 0;
    for (uint16_t off : per_obj_offsets) {
        for (int oi = 0; oi < 0xFE; oi += 2) {
            uint16_t sv = ld16u(s + oi + off);
            uint16_t rv = ld16u(r + oi + off);
            if (sv != rv && !per_obj_logged[field_idx][oi]) {
                per_obj_logged[field_idx][oi] = true;
                fprintf(stderr,
                  "V2-FE-OBJ-DIVERGE[f%d]: obj=%02X +0x%04X real=%04X shadow=%04X (lvl=%04X)\n",
                  _frame, oi, off, rv, sv, lvl);
            }
        }
        field_idx++;
    }

    // ---- 2) Global accumulator (ds:0x8A) divergence ----
    {
        uint16_t sv = v2gs(s).accumulator(), rv = v2gs(r).accumulator();
        static bool logged = false;
        if (sv != rv && !logged) {
            logged = true;
            fprintf(stderr, "V2-FE-ACC-DIVERGE[f%d]: ds:0x8A real=%04X shadow=%04X (lvl=%04X)\n",
              _frame, rv, sv, lvl);
        }
    }

    // ---- 3) Per-frame DS hash divergence summary (every 30 frames) ----
    if (_frame % 30 == 0) {
        // Count diff bytes (excluding skip-list addresses)
        int total_diff = 0;
        for (uint32_t i = 0; i < 0x10000; i++) {
            if (v2_ds_hash_skip(i & ~3u)) continue;
            if (s[i] != r[i]) total_diff++;
        }
        if (total_diff > 0) {
            fprintf(stderr, "V2-FE-DS-DIFF[f%d]: %d bytes differ (lvl=%04X)\n",
              _frame, total_diff, lvl);
        }
    }
}
// Per-object slice — fields at scattered offsets, summed via hash for quick localization.
uint32_t v2_obj_hash(uint8_t* ds, uint16_t obj_idx) {
    uint32_t h = 0;
    static const uint16_t offs[] = {
        OBJ_CODE_SEG, OBJ_PC, OBJ_ALT_PC, OBJ_MOVED_BY, OBJ_WIDTH, OBJ_HEIGHT, OBJ_BBOX_Y0, OBJ_BBOX_Y1,
        OBJ_BBOX_X0, OBJ_BBOX_X1, OBJ_FLAGS, OBJ_HEALTH, OBJ_DAMAGE, OBJ_KIND, OBJ_CLASS_BITS, OBJ_ANIM_DX,
        OBJ_ANIM_DY, OBJ_SPAWN_ARG, OBJ_SPAWN_IDX, OBJ_TYPE, OBJ_TIMER, OBJ_WORLD_X, OBJ_WORLD_Y, OBJ_VEL_X_MAX,
        OBJ_VEL_Y_MAX, OBJ_TILE_CLASS, OBJ_PARENT, OBJ_CHILD, OBJ_SPRITE_BASE, OBJ_STATE_187D, OBJ_EVENT, OBJ_EVENT_ARG,
        OBJ_STATE_18F5, 0x191D, OBJ_VEL_X, OBJ_VEL_Y, OBJ_FRAC_X, OBJ_FRAC_Y, OBJ_ANIM_PC, OBJ_SUB_SLOT,
        OBJ_SUB_END, OBJ_SUB_COUNT, OBJ_X_PREV, OBJ_Y_PREV, OBJ_COLL_BITS, OBJ_HALF_W, OBJ_HALF_H,
    };
    for (size_t k = 0; k < sizeof(offs) / sizeof(offs[0]); k++) {
        h = h * 131 + ld16u(ds + obj_idx + offs[k]);
    }
    return h;
}

// Bytecode (ES) content hash — hashes anim/code segment data bounded by alloc size.
// Returns 0 if segment not registered via DosMemAlloc (no safe size known).
uint32_t v2_es_hash(uint8_t* ds, uint16_t obj_idx) {
    if (!v2_m2c_base) return 0;
    uint16_t es_seg = ld16u(ds + obj_idx + OBJ_CODE_SEG);
    if (!es_seg) return 0;
    uint16_t size_para = v2_get_alloc_size_para(es_seg);
    if (size_para == 0) return 0;          // unknown size — skip (no bounds-safe access)
    uint32_t size_bytes = (uint32_t)size_para * 16;
    if (size_bytes > 0x10000) size_bytes = 0x10000;
    uint8_t* es_ptr = v2_m2c_base + (uint32_t)es_seg * 16;
    return v2h_mem_hash(es_ptr, size_bytes);   // (IV) -O2 kernel
}

// FS render-buffer hash — bounded by alloc size. Reads m2c flat memory.
uint32_t v2_fs_hash(uint8_t* ds) {
    if (!v2_m2c_base) return 0;
    uint16_t fs_seg = v2gs(ds).seg_fs();
    if (!fs_seg) return 0;
    uint16_t size_para = v2_get_alloc_size_para(fs_seg);
    if (size_para == 0) return 0;
    uint32_t size_bytes = (uint32_t)size_para * 16;
    if (size_bytes > 0xC080) size_bytes = 0xC080;
    uint8_t* fs_ptr = v2_m2c_base + (uint32_t)fs_seg * 16;
    return v2h_mem_hash(fs_ptr, size_bytes);   // (IV) -O2 kernel
}

// V2 FS shadow buffer hash.
uint32_t v2_fs_hash_shadow() {
    uint16_t fs_seg = v2gs(v2_vm_shadow_ds).seg_fs();
    if (!fs_seg) return 0;
    uint16_t size_para = v2_get_alloc_size_para(fs_seg);
    if (size_para == 0) return 0;
    uint32_t size_bytes = (uint32_t)size_para * 16;
    if (size_bytes > 0xC080) size_bytes = 0xC080;
    return v2h_mem_hash(g_engine.mem.fs, size_bytes);   // (IV) -O2 kernel
}
