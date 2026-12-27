// render_compare.cpp — the pixel compare of the final page (A2) and the palette probe.
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include "verify/render_compare.h"
#include "debug/probes.h"
#include "debug/dumps.h"
#include "debug/vars.h"
#include "engine/engine.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "headless/headless_dump.h"
#include "render.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_orig.h"
#include "v2_render_funcs.h"
#include "verify/judge.h"
#include "engine/tile_words.h"
#include "engine/words.h"

// ============================================================================
// Render buffer compare (A2): viewport region pixel-level orig vs v2 verify.
// Catches render-only bugs (dialog cut-off, palette anim) that don't
// surface as DS divergence. Called at end of v2_phase_render3 after both orig
// and v2 have finished drawing this frame's final page.
// Orig side is CRTC-unfolded via v2_fetch_orig_page: drawBuffer is
// VGA Mode X memory ×4, rows scan from myOffset with pitch 0x56 bytes (CRTC
// offset reg 0x13 = 0x2B words) — NOT a flat 320-wide framebuffer.
// ============================================================================
// Dirty-lag classification counters — printed by the
// headless render-diff summary.
uint64_t v2_render_lag_frames = 0, v2_render_lag_px = 0;
void v2_verify_render_buf(int frame) {
    // Determinism: the caller passes the engine's game_frame, which is inflated
    // by v2_blocking_loop_tick() inside the viking-switch / pause blocking loops
    // (the max-frames guard). Those loops spin a WALL-CLOCK-variable number of
    // times, so the same replay produced different frame labels across runs even
    // though the pixel content is identical (proven: hard-diff multisets match
    // run-to-run). This counter advances once per render3 — the engine bumps it
    // right before this compare (v2_phase_render3: the sound sink's frame mode
    // counts by it too) — one per
    // real game frame, deterministic per replay — and drives every divergence /
    // A2 label below. the engine's game_frame is left untouched (input-replay tagging
    // and the headless max-frames guard still need its blocking-loop cadence).
    frame = g_engine.render_frame;
    if (!myDrawInfo) return;
    uint32_t page_offset = myDrawInfo->myOffset * 4 + myDrawInfo->myPixelOffset;
    // CRTC unfold of the visible page (pitch 0x56 bytes/row).
    static uint8_t orig_unfold[320 * 176];
    if (!v2_fetch_orig_page(orig_unfold, sizeof(orig_unfold))) return;
    v2_judge_add(V2_JS_RENDER_A2);
    const uint8_t* orig_pixels = orig_unfold;
    // Is the myOffset(CRTC) vs ds:92F9(SHOWN-role) lag constant? Log per
    // frame: roles + myOffset + scroll_x. Env V2_PAGELOG.
    static const bool pagelog = dbg::is_set("V2_PAGELOG");
    if (pagelog && v2_vm_get_shadow_ds() && v2_m2c_base) {
        uint8_t* rds4 = v2_m2c_base + v2_fntest_game_ds_linear();
        uint16_t scx = ld16u(rds4 + 0x2581);
        static int _pn = 0;
        if (scx != 0 && _pn < 50) { _pn++;
            uint16_t shown = ld16u(rds4 + 0x92F9);
            // base for the SHOWN role via the page-VGA LUT (row 0): [shown - 0x7608]
            [[maybe_unused]] uint16_t base_shown = ld16u(rds4 + (uint16_t)(shown - 0x7608));
            uint8_t gdirty = rds4[0x956B];       // glyph dirty flag (1e0c7 entry gate)
            uint16_t thr98dc = ld16u(rds4 + 0x98DC);  // 1e0c7 throttle counter (caps flush at 4)
            uint8_t c25cf = rds4[0x25CF];
            uint8_t g_first = 0; uint16_t g_at = 0;
            for (uint16_t p = 0; p < 0x370; p++) if (rds4[0x956C + p]) { g_first = rds4[0x956C + p]; g_at = p; break; }
            fprintf(stderr, "PAGELOG f%d: scroll_x=%d 956B=%d 98DC(throttle)=%d 25CF&E0=%02X | glyph@%d=%02X\n",
                    frame, scx, gdirty, thr98dc, c25cf & 0xE0, g_at, g_first);
        }
    }
    // shadow-VGA: the A2 sensor compares the shadow-VGA CRTC window — the same
    // byte-parity channel V2_VGAPARITY verifies (intro 0 hard, scenarios
    // PASS). Before the first page flip (no CRTC yet) fall back to the clean
    // display frame.
    static uint8_t v2_vga_win[320 * 176];
    const uint8_t* v2_frame =
        v2_vga_fetch_page(v2_vga_win, sizeof(v2_vga_win)) ? v2_vga_win
                                                          : g_engine.frame.render_buf;
    // Tile-anim phase parity (the f459 class): checksum tile 0xC0's 64
    // bytes in the REAL vs SHADOW tile-graphics segments at verify time.
    if (v2_objtrace_di != 0xFFFF && v2_m2c_base) {
        static int _tc = 0;
        if (_tc < 24) {
            uint8_t* _rds = v2_m2c_base + v2_fntest_game_ds_linear();
            uint16_t gr = v2gs(_rds).seg_tilegfx();
            uint8_t* shd2 = v2_vm_get_shadow_ds();
            uint16_t gs = shd2 ? ld16u(shd2 + DS_SEG_TILEGFX) : 0;
            uint8_t* rb = gr ? v2_m2c_base + ((uint32_t)gr << 4) : nullptr;
            uint8_t* sb = gs ? v2_resolve_segment(gs, g_game) : nullptr;
            if (rb && sb) {
                int sr = 0, ss = 0;
                for (int i = 0; i < 64; i++) { sr += rb[0xC0 * 64 + i]; ss += sb[0xC0 * 64 + i]; }
                if (sr != ss || _tc < 4) {
                    _tc++;
                    fprintf(stderr, "TILE-C0[f%d]: real=%d shadow=%d%s\n",
                        frame, sr, ss, sr != ss ? "  <-- PHASE DRIFT" : "");
                }
            }
        }
    }
    // 3-page rotation ring: last 3 distinct myOffset values. The orig dirty
    // channels repaint a changed object on [obj+0x114D]-low-byte pages only
    // (sub_1dd9c: DEC per draw; the 0x202 sub-sprite channel grants just TWO
    // repaints) — so one rotation page legitimately lags one animation phase
    // behind on DOS hardware too. Classify each diff pixel: if the v2 value
    // matches ANY rotation page, orig has already painted that phase
    // somewhere — a legit dirty-lag ("lag"); if it matches NO page, it is a
    // real render divergence ("hard").
    static uint32_t _pg_ring[3] = {0, 0, 0};
    if (_pg_ring[0] != myDrawInfo->myOffset) {
        _pg_ring[2] = _pg_ring[1]; _pg_ring[1] = _pg_ring[0]; _pg_ring[0] = myDrawInfo->myOffset;
    }

    // Hash viewport region (rows 0-175, HUD has separate page-flip logic)
    uint32_t h_orig = 0, h_v2 = 0;
    int viewport_diff = 0;
    [[maybe_unused]] int first_diff_x = -1, first_diff_y = -1;
    for (int y = 0; y < 176; y++) {
        for (int x = 0; x < 320; x++) {
            uint8_t o = orig_pixels[y * 320 + x];
            uint8_t v = v2_frame[y * 320 + x];
            h_orig = h_orig * 131u + o;
            h_v2   = h_v2   * 131u + v;
            if (o != v) {
                if (viewport_diff == 0) { first_diff_x = x; first_diff_y = y; }
                viewport_diff++;
            }
        }
    }
    // shadow-VGA: byte parity of the shadow VGA (covered bytes) vs the real
    // drawBuffer. Env V2_VGAPARITY. Zero diffs = every migrated writer is
    // byte-exact at its orig addresses.
    static const bool vgaparity = dbg::is_set("V2_VGAPARITY");
    if (vgaparity) {
        static uint64_t vp_sum = 0; static int vp_frames = 0, vp_bad = 0;
        int d = v2_vga_parity_check(myDrawInfo->drawBuffer, 6);
        vp_sum += (uint64_t)d; vp_frames++; if (d) vp_bad++;
        static int _vp = 0;
        if (d || ++_vp % 100 == 0)
            fprintf(stderr, "VGAPARITY[f%d]: vp=%d hud=%d (frames=%d bad=%d cum=%llu)\n",
                    frame, d, v2_vga_parity_hud, vp_frames, vp_bad, (unsigned long long)vp_sum);
    }
    // Compare render_buf (clean tiles, NO glyph/emu overlay) vs orig, to
    // measure whether the emu glyph/page layer helps or hurts. Env V2_RBUF_CMP.
    static const bool rbuf_cmp = dbg::is_set("V2_RBUF_CMP");
    if (rbuf_cmp) {
        static uint64_t rbuf_sum = 0, emu_sum = 0; [[maybe_unused]] static int rbuf_frames = 0;
        int rd = 0;
        for (int i = 0; i < 320*176; i++) if (orig_pixels[i] != g_engine.frame.render_buf[i]) rd++;
        rbuf_sum += rd; emu_sum += viewport_diff; rbuf_frames++;
        static int _rc = 0;
        if (++_rc % 50 == 0 || rd != viewport_diff)
            fprintf(stderr, "RBUF-CMP[f%d]: render_buf-diff=%d emu-diff=%d | cum rbuf=%llu emu=%llu\n",
                    frame, rd, viewport_diff, (unsigned long long)rbuf_sum, (unsigned long long)emu_sum);
    }
    if (h_orig == h_v2) return;
    // Split the diff into hard vs dirty-lag using the alternate pages.
    int hard_diff = 0, lag_diff = 0;
    int first_hard_x = -1, first_hard_y = -1;
    {
        const uint8_t* alt[2] = {nullptr, nullptr};
        static uint8_t altbuf[2][320 * 176];
        int nalt = 0;
        for (int r = 1; r < 3 && nalt < 2; r++) {
            if (!_pg_ring[r]) continue;
            bool ok = true;
            for (uint32_t y = 0; y < 176 && ok; y++) {
                uint32_t base = (_pg_ring[r] + y * 0x56u) * 4u + myDrawInfo->myPixelOffset;
                if (base + 320 > sizeof(myDrawInfo->drawBuffer)) { ok = false; break; }
                memcpy(altbuf[nalt] + y * 320, myDrawInfo->drawBuffer + base, 320);
            }
            if (ok) { alt[nalt] = altbuf[nalt]; nalt++; }
        }
        for (int y = 0; y < 176; y++) {
            for (int x = 0; x < 320; x++) {
                uint8_t o = orig_pixels[y * 320 + x];
                uint8_t v = v2_frame[y * 320 + x];
                if (o == v) continue;
                bool legit = false;
                for (int a = 0; a < nalt && !legit; a++)
                    if (alt[a][y * 320 + x] == v) legit = true;
                if (legit) lag_diff++;
                else {
                    if (hard_diff == 0) { first_hard_x = x; first_hard_y = y; }
                    hard_diff++;
                }
            }
        }
    }
    v2_render_lag_frames += (lag_diff > 0);
    v2_render_lag_px += (uint64_t)lag_diff;
    if (hard_diff == 0) return;   // pure dirty-lag frame — counted in the summary
    // Class-C aid (env V2_A2_DUMP=1): on the FIRST hard frame dump both frames
    // as PGM + raw drawBuffer + (orig,v2) pixel-pair histogram + Y-shift
    // autodetect — identifies the diverging layer.
    {
        static const bool _dump_on = dbg::is_set("V2_A2_DUMP");
        static const int _dump_hard = dbg::num_if_set("V2_A2_DUMP_HARD", -1);   // env V2_A2_DUMP_HARD=N: dump the first frame whose hard==N (any layer, event-based)
        static const int _dump_hard_min = dbg::num_if_set("V2_A2_DUMP_HARD_MIN", -1); // env V2_A2_DUMP_HARD_MIN=N: dump the first frame whose hard>=N
        static bool dumped = false;
        bool want = _dump_on && !dumped &&
                    (_dump_hard_min >= 0 ? hard_diff >= _dump_hard_min :
                     (_dump_hard < 0 ? true : hard_diff == _dump_hard));
        if (want) {
            dumped = true;
            // Compute orig glyph screen_y for buffer rows 2-7 using THIS
            // frame's myOffset + shown page, definitively (no page-pair ambiguity).
            if (v2_vm_get_shadow_ds() && v2_m2c_base) {
                uint8_t* rds3 = v2_m2c_base + v2_fntest_game_ds_linear();
                uint16_t scrx = ld16u(rds3 + 0x2581);
                uint16_t pg9  = ld16u(rds3 + 0x92F9);
                uint32_t moff = myDrawInfo->myOffset;
                fprintf(stderr, "A2-GLYPHY: scr_x=%d 92F9=%04X myOffset=%04X\n", scrx, pg9, moff);
                for (int r = 2; r <= 7; r++) {
                    uint16_t rs = (uint16_t)(r + scrx);
                    uint16_t d2 = (uint16_t)(rs*2 + pg9);
                    uint16_t vr = ld16u(rds3 + (uint16_t)(d2 - 0x7608));
                    fprintf(stderr, "  row%d rs=%d vga_row=%04X orig_screen_y=%d (v2 draws at %d)\n",
                            r, rs, vr, ((int)vr - (int)moff)/86, r*8);
                }
            }
            char a2_path[512];
            FILE* fo = fopen(dbg::dump_path(a2_path, sizeof a2_path, "v2_a2_orig.pgm"), "wb");
            if (fo) { fprintf(fo, "P5\n320 176\n255\n"); fwrite(orig_pixels, 1, 320*176, fo); fclose(fo); }
            FILE* fv = fopen(dbg::dump_path(a2_path, sizeof a2_path, "v2_a2_v2.pgm"), "wb");
            if (fv) { fprintf(fv, "P5\n320 176\n255\n"); fwrite(v2_frame, 1, 320*176, fv); fclose(fv); }
            // v2 render_buf (clean tiles, NO glyph/sprite overlay) — tests
            // whether the dialog box FRAME comes from tiles (matches orig y39) or glyph.
            { FILE* fr = fopen(dbg::dump_path(a2_path, sizeof a2_path, "v2_a2_renderbuf.pgm"), "wb");
              if (fr) { fprintf(fr, "P5\n320 176\n255\n"); fwrite(g_engine.frame.render_buf, 1, 320*176, fr); fclose(fr); } }
            FILE* fb = fopen(dbg::dump_path(a2_path, sizeof a2_path, "v2_a2_drawbuffer.bin"), "wb");
            if (fb) { fwrite(myDrawInfo->drawBuffer, 1, 65536*4, fb); fclose(fb); }
            // FS tilemap first rows: real vs shadow (title-scene tile-channel probe)
            {
                uint8_t* shd2 = v2_vm_get_shadow_ds();
                uint8_t* rds2 = v2_m2c_base ? v2_m2c_base + v2_fntest_game_ds_linear() : nullptr;
                if (shd2 && rds2) {
                    uint16_t fs_r = ld16u(rds2 + DS_SEG_FS);
                    uint16_t fs_s = ld16u(shd2 + DS_SEG_FS);
                    uint8_t* fr = v2_m2c_base + ((uint32_t)fs_r << 4);
                    uint8_t* fh = v2_resolve_segment(fs_s, g_game);
                    fprintf(stderr, "V2-A2-FS: real_seg=%04X shadow_seg=%04X\n", fs_r, fs_s);
                    // tilegfx tile #0 (64B) both sides + chunk plane row-0 heads
                    uint16_t tg_r = ld16u(rds2 + DS_SEG_TILEGFX);
                    uint16_t tg_s = ld16u(shd2 + DS_SEG_TILEGFX);
                    uint8_t* tr = v2_m2c_base + ((uint32_t)tg_r << 4);
                    uint8_t* ts = v2_resolve_segment(tg_s, g_game);
                    fprintf(stderr, "V2-A2-TILE0: real_seg=%04X shadow_seg=%04X\n  real  :", tg_r, tg_s);
                    for (int i = 0; i < 32 && tr; i++) fprintf(stderr, "%02X", tr[i]);
                    fprintf(stderr, "\n  shadow:");
                    for (int i = 0; i < 32 && ts; i++) fprintf(stderr, "%02X", ts[i]);
                    fprintf(stderr, "\n");
                    uint8_t* shc2 = v2_vm_get_shadow_chunk();
                    uint16_t psz = ld16u(shd2 + DS_DECOMP_SIZE);
                    fprintf(stderr, "V2-A2-CHUNKROW0: plane_size=%04X planes:", psz);
                    for (int p = 0; p < 4 && shc2; p++) {
                        fprintf(stderr, " p%d=", p);
                        for (int i = 0; i < 6; i++) fprintf(stderr, "%02X", shc2[(uint32_t)psz*p + i]);
                    }
                    fprintf(stderr, "\n");
                    for (int r = 4; r <= 8 && fr && fh; r++) {
                        fprintf(stderr, "  row%d real:", r);
                        for (int c = 8; c < 21; c++) fprintf(stderr, " %04X", ld16u(fr + (r*43+c)*2));
                        fprintf(stderr, " | sh:");
                        for (int c = 8; c < 21; c++) fprintf(stderr, " %04X", ld16u(fh + (r*43+c)*2));
                        fprintf(stderr, "\n");
                    }
                }
            }
            fprintf(stderr, "V2-A2-DUMPCTX: myOffset=%05X pixelOff=%u\n",
                    (unsigned)myDrawInfo->myOffset, (unsigned)myDrawInfo->myPixelOffset);
            static uint32_t pairs[256*256];
            memset(pairs, 0, sizeof(pairs));
            for (int y = 0; y < 176; y++)
                for (int x = 0; x < 320; x++) {
                    uint8_t o = orig_pixels[y*320+x], v = v2_frame[y*320+x];
                    if (o != v) pairs[o*256+v]++;
                }
            fprintf(stderr, "V2-A2-HIST[f%d]: top diff pairs (orig->v2 count):\n", frame);
            for (int k = 0; k < 10; k++) {
                uint32_t best = 0, bi = 0;
                for (uint32_t i = 0; i < 256*256; i++) if (pairs[i] > best) { best = pairs[i]; bi = i; }
                if (!best) break;
                fprintf(stderr, "  %02X->%02X : %u\n", bi>>8, bi&0xFF, best);
                pairs[bi] = 0;
            }
            // Y-shift autodetect: best dy in [-24,24] maximizing v2[y]==orig[y+dy].
            {
                int best_dy = 0; uint32_t best_m = 0;
                for (int dy = -24; dy <= 24; dy++) {
                    uint32_t m = 0;
                    for (int y = 0; y < 176; y++) {
                        int oy2 = y + dy; if (oy2 < 0 || oy2 >= 176) continue;
                        for (int x = 0; x < 320; x += 2)
                            if (v2_frame[y*320+x] == orig_pixels[oy2*320+x]) m++;
                    }
                    if (m > best_m) { best_m = m; best_dy = dy; }
                }
                fprintf(stderr, "V2-A2-YSHIFT[f%d]: best dy=%+d (match=%u of %u) — v2[y]==orig[y+dy]\n",
                        frame, best_dy, best_m, 176u*160u);
            }
            // Dump the v2 CRTC window + all 3 orig pages (offsets 0/0x34/0x68)
            // for offline diff.
            {
                FILE* fv = fopen(dbg::dump_path(a2_path, sizeof a2_path, "v2_a2_vga_win.pgm"), "wb");
                if (fv) { fprintf(fv, "P5\n320 176\n255\n");
                          fwrite(v2_frame, 1, 320*176, fv); fclose(fv); }
            }
            for (int p = 0; p < 3; p++) {
                char fn[512];
                static const uint32_t offs[3] = {0x0000, 0x0034, 0x0068};
                static uint8_t pg[320*176];
                bool ok = true;
                for (uint32_t y = 0; y < 176 && ok; y++) {
                    uint32_t base = (offs[p] + y * 0x56u) * 4u + myDrawInfo->myPixelOffset;
                    if (base + 320 > sizeof(myDrawInfo->drawBuffer)) { ok = false; break; }
                    memcpy(pg + y*320, myDrawInfo->drawBuffer + base, 320);
                }
                if (ok) {
                    dbg::dump_path(fn, sizeof(fn), "v2_a2_orig_p%d.pgm", p);
                    FILE* fr = fopen(fn, "wb");
                    if (fr) { fprintf(fr, "P5\n320 176\n255\n"); fwrite(pg, 1, 320*176, fr); fclose(fr); }
                }
            }
        }
    }
    // Aid (env V2_HARD_OBJDUMP=1): on the first hard events dump the
    // live object table from BOTH sides (shadow vs real DS) plus the viewport
    // state — identifies which object owns the hard bbox and whether the two
    // sides disagree on its position/sprite-phase fields at compare time.
    {
        static int _od = -1;
        if (_od == -1) _od = dbg::is_set("V2_HARD_OBJDUMP") ? 8 : 0;
        if (_od > 0) {
            _od--;
            // Dump the obj-trace ring (writers: orig 1dd9c/renderer, v2 layers)
            for (uint32_t i = (v2_objtrace_n > 256 ? v2_objtrace_n - 256 : 0); i < v2_objtrace_n; i++) {
                V2ObjTrace& e = v2_objtrace_ring[i % 256];
                fprintf(stderr, "  OT[%u] %s a=%d b=%d c=%d d=%d\n", e.seq, e.tag, e.a, e.b, e.c, e.d);
            }
            uint8_t* sh = v2_vm_get_shadow_ds();
            uint8_t* rl = v2_m2c_base ? v2_m2c_base + v2_fntest_game_ds_linear() : nullptr;
            if (!sh) return;
            fprintf(stderr, "V2-HARD-OBJ[f%d]: hard=%d first=(%d,%d) myOff=0x%X "
                    "sh vp=(%d,%d) sc=(%04X,%04X) | rl vp=(%d,%d) sc=(%04X,%04X)\n",
                    frame, hard_diff, first_hard_x, first_hard_y, myDrawInfo->myOffset,
                    ld16s(sh + 0x44), ld16s(sh + 0x46),
                    v2gs(sh).scroll_col(), v2gs(sh).scroll_row(),
                    rl ? ld16s(rl + 0x44) : -1, rl ? ld16s(rl + 0x46) : -1,
                    rl ? v2gs(rl).scroll_col() : 0xDEAD, rl ? v2gs(rl).scroll_row() : 0xDEAD);
            for (int obj = 0; obj <= 0xFE; obj += 2) {
                uint16_t sf = ld16u(sh + obj + OBJ_SPRITE_FLAGS);
                uint16_t rf = rl ? ld16u(rl + obj + OBJ_SPRITE_FLAGS) : 0;
                if (!(sf & SPRF_ACTIVE) && !(rf & SPRF_ACTIVE)) continue;
                fprintf(stderr, "  obj=%02X sh[fl=%04X xy=(%d,%d) spr=%04X:%04X sz=%04X rd=%04X pc=%04X]"
                        " rl[fl=%04X xy=(%d,%d) spr=%04X:%04X sz=%04X rd=%04X pc=%04X]%s\n",
                        obj, sf,
                        ld16s(sh + obj + OBJ_SPRITE_X), ld16s(sh + obj + OBJ_SPRITE_Y),
                        ld16u(sh + obj + OBJ_SPRITE_SEG), ld16u(sh + obj + OBJ_SPRITE_OFF),
                        ld16u(sh + obj + OBJ_STRIP_COUNT), ld16u(sh + obj + OBJ_DIRTY_MODE),
                        ld16u(sh + obj + OBJ_ANIM_PC),
                        rf,
                        rl ? ld16s(rl + obj + OBJ_SPRITE_X) : 0, rl ? ld16s(rl + obj + OBJ_SPRITE_Y) : 0,
                        rl ? ld16u(rl + obj + OBJ_SPRITE_SEG) : 0, rl ? ld16u(rl + obj + OBJ_SPRITE_OFF) : 0,
                        rl ? ld16u(rl + obj + OBJ_STRIP_COUNT) : 0, rl ? ld16u(rl + obj + OBJ_DIRTY_MODE) : 0,
                        rl ? ld16u(rl + obj + OBJ_ANIM_PC) : 0,
                        (rl && (sf != rf ||
                                ld16u(sh + obj + OBJ_SPRITE_X) != ld16u(rl + obj + OBJ_SPRITE_X) ||
                                ld16u(sh + obj + OBJ_SPRITE_Y) != ld16u(rl + obj + OBJ_SPRITE_Y) ||
                                ld16u(sh + obj + OBJ_SPRITE_OFF) != ld16u(rl + obj + OBJ_SPRITE_OFF)))
                            ? "  <-- SH/RL DIFF" : "");
            }
        }
    }
    // Throttle log: first 10 then every 60 frames
    static int _logged = 0;
    if (_logged < 10 || _logged % 60 == 0) {
        uint8_t* shd = v2_vm_get_shadow_ds();
        if (!shd) shd = (uint8_t*)&frame; // never: keeps printf safe
        fprintf(stderr, "V2-RENDER-DIVERGE[f%d]: hard=%d lag=%d (first hard @ x=%d y=%d) "
                "orig_hash=%08X v2_hash=%08X page_off=0x%X roles=%04X/%04X/%04X "
                "vp=(%d,%d) shake=(%d,%d) sc=(%04X,%04X)\n",
                frame, hard_diff, lag_diff, first_hard_x, first_hard_y, h_orig, h_v2, page_offset,
                v2gs(shd).page_draw(), v2gs(shd).page_shown(), v2gs(shd).page_bg(),
                ld16s(shd + 0x44), ld16s(shd + 0x46),
                ld16s(shd + DS_SHAKE_X), ld16s(shd + DS_SHAKE_Y),
                v2gs(shd).scroll_col(), v2gs(shd).scroll_row());
        // Pixel dump of the traced object's 24x16 area, orig vs v2,
        // on divergent frames (event-based, first 3).
        if (v2_objtrace_di != 0xFFFF) {
            static int _adump = 0;
            uint8_t* shd2 = v2_vm_get_shadow_ds();
            if (shd2 && _adump < 3) {
                int16_t ox = ld16s(shd2 + (uint16_t)(v2_objtrace_di + OBJ_SPRITE_X));
                int16_t oyw = ld16s(shd2 + (uint16_t)(v2_objtrace_di + OBJ_SPRITE_Y));
                int16_t vx = ld16s(shd2 + 0x44), vy = ld16s(shd2 + 0x46);
                int sx = ox - vx, sy = oyw - vy;
                if (first_hard_x >= sx - 8 && first_hard_x < sx + 40 &&
                    first_hard_y >= sy - 8 && first_hard_y < sy + 40) {
                    _adump++;
                    for (int yy = 0; yy < 16; yy++) {
                        int Y = sy + yy;
                        if (Y < 0 || Y >= 176) continue;
                        fprintf(stderr, "  A23-o y=%d:", Y);
                        for (int xx = 0; xx < 24; xx++) fprintf(stderr, " %02X", orig_pixels[Y*320 + sx + xx]);
                        fprintf(stderr, "\n  A23-v y=%d:", Y);
                        for (int xx = 0; xx < 24; xx++) fprintf(stderr, " %02X", v2_frame[Y*320 + sx + xx]);
                        fprintf(stderr, "\n");
                    }
                }
            }
        }
    }
    _logged++;
    first_diff_x = first_hard_x; first_diff_y = first_hard_y;
    viewport_diff = hard_diff;
    // Aid (env V2_RENDER_ALT_PAGE=1): on a divergent frame, re-unfold
    // the orig side from the OTHER two pages of the 3-page rotation and count
    // diffs against the same v2 frame. If an alternate page matches (or is
    // drastically closer), the residual classes are a page-selection lag of
    // the sensor (myOffset already advanced), not a render divergence.
    {
        static const bool _alt = dbg::is_set("V2_RENDER_ALT_PAGE");
        if (_alt) {
            static uint32_t ring[3] = {0, 0, 0};   // last 3 distinct myOffset values
            uint32_t cur = myDrawInfo->myOffset;
            if (ring[0] != cur) { ring[2] = ring[1]; ring[1] = ring[0]; ring[0] = cur; }
            static int _alt_logged = 0;
            if (_alt_logged < 40) {
                _alt_logged++;
                char line[256]; int pos = 0;
                pos += snprintf(line + pos, sizeof(line) - (size_t)pos,
                                "V2-ALT-PAGE[f%d]: cur=0x%X diff=%d", frame, cur, viewport_diff);
                for (int r = 1; r < 3 && ring[r]; r++) {
                    int d = 0;
                    for (int y = 0; y < 176 && d >= 0; y++) {
                        uint32_t base = (ring[r] + (uint32_t)y * 0x56u) * 4u + myDrawInfo->myPixelOffset;
                        if (base + 320 > sizeof(myDrawInfo->drawBuffer)) { d = -1; break; }
                        const uint8_t* rowp = &myDrawInfo->drawBuffer[base];
                        const uint8_t* vrow = &v2_frame[y * 320];
                        for (int x = 0; x < 320; x++) if (rowp[x] != vrow[x]) d++;
                    }
                    pos += snprintf(line + pos, sizeof(line) - (size_t)pos,
                                    " | alt0x%X=%d", ring[r], d);
                }
                fprintf(stderr, "%s\n", line);
            }
        }
    }
    // Classification aid (env V2_RENDER_DIFF_DUMP=1): one-shot PPM pair + top
    // orig→v2 color pairs on the FIRST divergence event of the run.
#ifdef HEADLESS
    {
        static int _dumped = 0;
        static long _dump_at = -2;   // Nth divergence EVENT to dump (default 1st)
        if (_dump_at == -2) { const char* e = dbg::var("V2_RENDER_DIFF_DUMP_AT"); _dump_at = e ? strtol(e, 0, 0) : 1; }
        // Multi-dump mode (V2_RENDER_DIFF_DUMP=multi): PPM pair for the first
        // event of up to 6 distinct divergent frames, filenames carry frame no.
        static int _multi = -1;
        if (_multi == -1) { const char* e = dbg::var("V2_RENDER_DIFF_DUMP"); _multi = (e && !strcmp(e, "multi")) ? 1 : 0; }
        if (_multi && _dumped < 6) {
            static int _last_f = -1;
            if (frame != _last_f) {
                _last_f = frame;
                _dumped++;
                char pn[512];
                dbg::dump_path(pn, sizeof(pn), "v2_rdiff_f%d_orig.ppm", frame);
                headless_write_ppm(pn, orig_pixels, 320, 176, nullptr);
                dbg::dump_path(pn, sizeof(pn), "v2_rdiff_f%d_v2.ppm", frame);
                headless_write_ppm(pn, v2_frame, 320, 176, nullptr);
            }
        }
        if (!_dumped && dbg::is_set("V2_RENDER_DIFF_DUMP") && _logged >= _dump_at) {
            _dumped = 1;
            char rd_path[512];
            headless_write_ppm(dbg::dump_path(rd_path, sizeof rd_path, "v2_rdiff_orig.ppm"), orig_pixels, 320, 176, nullptr);
            headless_write_ppm(dbg::dump_path(rd_path, sizeof rd_path, "v2_rdiff_v2.ppm"), v2_frame, 320, 176, nullptr);
            struct Pair { uint8_t o, v; uint32_t n, at; };
            Pair top[6] = {};
            for (uint32_t i = 0; i < 320u * 176u; i++) {
                if (orig_pixels[i] == v2_frame[i]) continue;
                for (int k = 0; k < 6; k++) {
                    if (top[k].n && top[k].o == orig_pixels[i] && top[k].v == v2_frame[i]) { top[k].n++; break; }
                    if (!top[k].n) { top[k] = { orig_pixels[i], v2_frame[i], 1, i }; break; }
                }
            }
            for (int k = 0; k < 6 && top[k].n; k++)
                fprintf(stderr, "V2-RENDER-DIFF-PAIR: %02X->%02X n=%u sample@(%u,%u)\n",
                        top[k].o, top[k].v, top[k].n, top[k].at % 320, top[k].at / 320);
            // Tile-level forensics for the first diff cell — the map
            // word (from the REAL FS tilemap) and the current tile GFX row so
            // we can tell which side painted from the CURRENT tile-anim phase.
            if (v2_m2c_base) {
                uint8_t* rds = v2_m2c_base + v2_fntest_game_ds_linear();
                // v2_draw_tiles semantics: 8x8 tiles; scroll_x = ds:0x2581 is
                // the ROW scroll, scroll_y = ds:0x257F the COLUMN scroll.
                uint16_t row_sc = v2gs(rds).scroll_row();
                uint16_t col_sc = v2gs(rds).scroll_col();
                uint16_t fsseg = v2gs(rds).seg_fs();
                uint16_t gfxseg = v2gs(rds).seg_tilegfx();
                int trow = (first_diff_y >> 3) + row_sc;
                int tcol = (first_diff_x >> 3) + col_sc;
                uint16_t row_base = ld16u(rds + (uint16_t)(trow * 2 - LUT_ROW_BASE));
                uint16_t map_off = (uint16_t)((row_base + tcol) * 2u);
                uint8_t* fs_real = v2_m2c_base + (uint32_t)fsseg * 16;
                uint16_t mapw_real = ld16u(fs_real + map_off);
                uint8_t* sds = v2_vm_get_shadow_ds();
                uint8_t* fs_shad = sds ? v2_resolve_segment(fsseg, g_game) : nullptr;
                uint16_t mapw_shad = fs_shad ? ld16u(fs_shad + map_off) : 0xDEAD;
                uint8_t* gfx_shad = sds ? v2_resolve_segment(gfxseg, g_game) : nullptr;
                fprintf(stderr, "V2-RENDER-DIFF-TILE: t=(%d,%d) rowsc=%04X colsc=%04X fs=%04X gfx=%04X "
                        "map_off=%04X mapw real=%04X shadow=%04X\n",
                        tcol, trow, row_sc, col_sc, fsseg, gfxseg, map_off, mapw_real, mapw_shad);
                uint8_t* gr = v2_m2c_base + (uint32_t)gfxseg * 16 + RenderWord{mapw_real}.image();
                fprintf(stderr, "  gfx(real mapw) 0-15:");
                for (int b = 0; b < 16; b++) fprintf(stderr, " %02X", gr[b]);
                if (gfx_shad) {
                    uint8_t* gs = gfx_shad + RenderWord{mapw_shad}.image();
                    fprintf(stderr, "\n  gfx(shad mapw,shad seg) 0-15:");
                    for (int b = 0; b < 16; b++) fprintf(stderr, " %02X", gs[b]);
                }
                fprintf(stderr, "\n");
                // actual painted rows of that cell from both sides
                int bx = (first_diff_x & ~15), by = (first_diff_y & ~15);
                fprintf(stderr, "  orig rows y=%d..%d @x=%d:", by, by + 1, bx);
                for (int yy = by; yy < by + 2; yy++)
                    for (int xx = bx; xx < bx + 16; xx++)
                        fprintf(stderr, "%s%02X", (xx == bx) ? " | " : " ", orig_pixels[yy * 320 + xx]);
                fprintf(stderr, "\n  v2   rows          :");
                for (int yy = by; yy < by + 2; yy++)
                    for (int xx = bx; xx < bx + 16; xx++)
                        fprintf(stderr, "%s%02X", (xx == bx) ? " | " : " ", v2_frame[yy * 320 + xx]);
                fprintf(stderr, "\n");
            }
        }
    }
#endif
#ifdef HEADLESS
    // Render diff is NON-CRITICAL — pixel-level only, DS state can match.
    // Log to render_diffs.log inside dump dir, summary at clean exit.
    // Do NOT exit — game continues, real DS divergences still cause exit.
    headless_log_render_diff(frame, viewport_diff, first_diff_x, first_diff_y,
                              h_orig, h_v2);
#endif
}

void v2_verify_sprite_stream(int16_t slot, uint16_t seg, uint16_t start, uint32_t n, const uint8_t* mirror) {
    if (!v2_vm_real_ds_ptr || !v2_m2c_base || !mirror) return;
    v2_judge_add(V2_JS_SPRITE_STREAM);
    const uint8_t* orig = v2_m2c_base + (uint32_t)seg * 16;
    for (uint32_t i = 0; i < n; i++) {
        const uint16_t at = (uint16_t)(start + i);
        if (mirror[i] == orig[at]) continue;
        static int reports = 0;
        if (reports < 8) {
            reports++;
            fprintf(stderr, "V2-SPRITE-STREAM[f%d]: slot=%02X stream %04X:%04X, byte %u of %u (%04X:%04X): orig=%02X v2=%02X\n",
                    g_engine.game_frame, slot, seg, start, i, n, seg, at, orig[at], mirror[i]);
        }
#ifdef HEADLESS
        char buf[128];
        snprintf(buf, sizeof(buf), "slot=%02X %04X:%04X byte %u of %u: orig=%02X v2=%02X", slot, seg, start, i, n, orig[at], mirror[i]);
        headless_dump_divergence("sprite-stream", g_engine.game_frame, buf);
#endif
        return;
    }
}

// Class-C palette probe: compare the orig-DAC shadow (drawPalette,
// fed by the setPalette mirrors at every OUT 3C8/3C9 site incl. the negative-
// range burst and the blank pass) against the v2 palette MODEL (full ds:0x8202
// snapshot + the color-3 mirror from 0x7F0B — exactly what v2_swap_render_buf
// publishes). Event-based: prints the first probe events with details, keeps
// per-run totals for the coverage report. No frame-number triggers.
uint64_t v2_pal_probe_frames = 0, v2_pal_probe_diverged = 0, v2_pal_probe_colors = 0;
// (The viewport pixel diff itself is the long-standing A2 sensor
// v2_verify_render_buf at the END of render3 — after both sides painted the
// frame's final page. An extra POST_FLIP2-entry probe here was a duplicate at
// the wrong point and was removed; classification aids live in A2 now.)
#ifndef V2_ONLY
// Compiled out in V2_ONLY — no orig-DAC producer (see call site).
void v2_palette_probe(uint8_t* s) {
    uint8_t dac[768];
    v2_fetch_orig_dac(dac);
    v2_pal_probe_frames++;
    v2_judge_add(V2_JS_PALETTE);
    // v2 model = the shadow DAC: maintained by the v2 mirrors of
    // every orig OUT 3C8/3C9 site from shadow data — 1:1 with drawPalette's
    // construction on the orig side. (The old "0x8202 snapshot + color-3
    // mirror" model missed 10ffc bursts sourced from 0x7F02 under shade.)
    int bad = 0; int first_idx = -1;
    for (int i = 0; i < 256; i++) {
        uint8_t r = (uint8_t)(g_engine.video.dac[i*3+0] << 2);
        uint8_t g = (uint8_t)(g_engine.video.dac[i*3+1] << 2);
        uint8_t b = (uint8_t)(g_engine.video.dac[i*3+2] << 2);
        if (dac[i*3+0] != r || dac[i*3+1] != g || dac[i*3+2] != b) {
            if (first_idx < 0) first_idx = i;
            bad++;
        }
    }
    if (bad) {
        v2_pal_probe_diverged++;
        v2_pal_probe_colors += (uint64_t)bad;
        static int prints = 0;
        if (prints < 20) {
            prints++;
            int i = first_idx;
            fprintf(stderr, "V2-PAL-DIVERGE[POST_FLIP2]: colors=%d first idx=%02X "
                    "dac=%02X%02X%02X v2=%02X%02X%02X (303DE=%04X 303E0=%04X)\n",
                    bad, i, dac[i*3], dac[i*3+1], dac[i*3+2],
                    (uint8_t)(g_engine.video.dac[i*3]<<2), (uint8_t)(g_engine.video.dac[i*3+1]<<2),
                    (uint8_t)(g_engine.video.dac[i*3+2]<<2),
                    v2gs(s).pal_req(), v2gs(s).pal_src_ptr());
        }
    }
}
#endif  // !V2_ONLY
