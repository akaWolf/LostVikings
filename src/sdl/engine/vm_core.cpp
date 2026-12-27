// vm_core.cpp — the script VM: its state, the interpreter loop of one object (sub_1424c), the entry of the generated
// executors, the per-frame pass over the objects (sub_14207) and the tile-map accessors of the opcodes.
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#ifndef _WIN32
#include <unistd.h>    // _exit, close, syscall — some libcs pull these in transitively, Ubuntu's does not.
#endif
#include <SDL2/SDL.h>
#include "engine/vm_core.h"
#include "app/log.h"
#include "debug/coverage.h"
#include "debug/probes.h"
#include "debug/vars.h"
#include "engine/camera.h"
#include "engine/engine.h"
#include "engine/fntest.h"
#include "engine/level.h"
#include "engine/memory.h"
#include "engine/objects.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "engine/vm_ops.h"
#include "engine/tile_words.h"
#include "engine/words.h"
#include "render.h"
#include "v2_ail_interp.h"
#include "v2_coop.h"   // UX stage 8: per-player input words / active vikings (inert with one player)
#include "v2_ds_layout.h"
#include "v2_fn_test.h"
#include "v2_gamestate.h"
#include "v2_obj_view.h"
#include "v2_orig.h"
#include "v2_render_funcs.h"

// ============================================================================
// V2 Animation VM — independent reimplementation of sub_14207/sub_1424c
//
// The original VM (sub_1424c) is a bytecode interpreter that processes
// animation scripts for dynamic objects (intro screens, cutscenes, etc.).
// It dispatches opcodes via the off_30CAC table (216 opcodes, 0x00-0xD7).
//
// This v2 version reads the SAME bytecode and game data from DS segment,
// but renders to the engine's frame.render_buf instead of drawBuffer.
//
// The original VM continues to run for the first window.
// This VM runs in parallel for the second window.
// ============================================================================

// The interpreter loops survive ONLY for fn-test units (bytecode in a
// test segment outside the gen's domain). The unit runner raises this flag;
// battle builds keep it 0 and FATAL on any loop entry / gen miss.
int v2_fntest_loop_allowed = 0;
#ifdef V2_ONLY
// fn-test infrastructure lives in v2_fn_test.cpp + the m2c seg files, which
// are not part of the V2_ONLY build. The referencing paths are all gated by
// the oracle/verify context (never taken standalone) — link-level stubs.
int v2_fntest_vm_soft = 0;
uint16_t v2_fntest_fatal_msg = 0, v2_fntest_fatal_code = 0;
extern "C" uint32_t v2_fntest_game_ds_linear(void) { return 0; }
#endif

// (The accumulator lives in the DS at offset 0x8A — same as original: the word of the state a VM runs on, the
// VM's `acc` — engine/vm_gen.h. A VM over the main shadow and one over a replay's or a unit's image each have
// their own.)

// (The per-opcode execution trace for verification — the per-slot ring v2_vm_trace — is test mode's listener's:
// verify/vm_trace.cpp, written at v2_watch_vm_step_end.)

// Per-object detailed trace: set v2_trace_object to object index (0,2,4,...) to log every opcode.
// Set to 0xFFFF to disable. Traces to stderr with PC, opcode, accumulator, key DS reads.
uint16_t v2_trace_object = 0xFFFF;   // extern in engine/vm_gen.h (G_POST)

// (The shadow DI carried across objects within a VM pass — each object's entry di is the previous object's exit
// di / the priority-loop counter at sub_14207 — is the engine's vm_di_track, engine/engine.h.)

void v2_vm_pass_14207_init(GameState& g) {
    v2_clear_velocities_15517(g);
    g.prio_count(0);        // word_28856 = 0
    g.coll_phase(0);        // word_28870 = 0
}

// sub_14207 (eip 0x4207..0x424B): sub_15517 + the full per-object VM sweep
// with the priority drain queue. Extracted from THREE drifted inline copies
// The inlines hoisted the [376] drain bound — orig CMP di,[376]
// re-reads it LIVE every iteration (a drained object's spawn op at
// op site can append to the queue mid-drain). [372] is also
// re-read live (op_14 creates objects).
void v2_vm_pass_14207(GameState& g) {
    v2_vm_pass_14207_init(g);
    for (uint16_t si_v = 0; si_v < g.obj_count(); si_v += 2) {
        v2_vm_execute_object(g, si_v);
        if (g.prio_count() != 0) {
            // Priority drain — orig loops on the DI REGISTER (eip 0x4224-0x4239):
            //   MOV di,0; loc_14227: si=[di+0x378]; CALL sub_1424c; INC di;
            //   CMP di,[0x376] (live); JL loc_14227.
            // di lives THROUGH the call: an opcode writing di inside the
            // drained object (ch3 field address etc.) skews the counter — the
            // orig then exits early / indexes [di+0x378] by the skewed value.
            // Divergence #28: v2 used an independent C counter here.
            g.eng.vm_di_track = 0;                                   // MOV di,0
            while (true) {
                uint16_t di = g.eng.vm_di_track;
                uint16_t pobj = g.word((uint16_t)(di + DS_PRIO_QUEUE)) & 0xFF;
                v2_vm_execute_object(g, pobj);                    // may skew di_track
                g.eng.vm_di_track = (uint16_t)(g.eng.vm_di_track + 1);  // INC di
                if (!((int16_t)g.eng.vm_di_track <
                      (int16_t)g.prio_count()))                   // live CMP/JL
                    break;
            }
            g.prio_count(0);
        }
    }
}

// Per-frame update: PERSISTENT shadow — NO memcpy from real DS.
// v2 maintains its own state. Only trace counters and real_ds_ptr updated.
// (real_ds: the original's DS, where test mode has it — not the game's state.)
static void v2_vm_frame_update(GameState& g, uint8_t* real_ds) {
    // No sync copies needed — v2 runs in separate thread with barrier synchronization.
    // Each phase runs at the same time as the original → no timing artifacts.

    // Stage 4 II.c: evacuated members must equal their image bytes on every
    // frame boundary — any divergence means a writer bypassed the view.
    // wave 13 proof mode: V2_GS_IMAGE_REBUILD=1 rewrites the image FROM the
    // members first — a green full corpus in this mode proves the members
    // are the authoritative carrier (no reader depends on an image byte the
    // carrier cannot reproduce).
    // Under the sound driver's lock (2026-10-07): in the game build the driver's
    // timer ticks run on the audio thread and store into the ail_seq_states member
    // — the carrier's byte, then the image's (v2_ail_native.cpp fw8, through the
    // state) — so the check must not read between the two (the first run without
    // the lock: FATAL evac desync at 9980, member 0000 / image 0064, a volume
    // ramp's word mid-store). A state that is its own fields has no image: there
    // is nothing to rebuild or to compare, and both calls return at once.
    v2_ail_interp_lock();
    {
        static const bool _irb = dbg::is_set("V2_GS_IMAGE_REBUILD");
        if (_irb) v2_gs_image_render(g.ds);
    }
    v2_gs_evac_check(g.ds);
    v2_ail_interp_unlock();


    // word_3287C (DS:0xA39C): NOT reset here anymore. Render thread (under
    // shared mutex with orig render_callback) DECs shadow[0xA39C] atomically
    // with real[0xA39C] — manual reset was a legacy workaround that broke
    // synchronization. v2 now tracks orig tick-for-tick.

    // No level detection heuristics — level loading is driven by game logic
    // (sub_11080 → sub_111b1 → sub_11204 → v2_read_chunk).

    v2_watch_vm_frame_update();
#ifndef V2_ONLY
    v2_vm_real_ds_ptr = real_ds;
#endif
}

// Combined: init or update
void v2_vm_reset_frame_state(GameState& g, uint8_t* real_ds) {
    // v2_startup handles initialization via v2_load_exe_ds + sub_12948..sub_108b8.
    // If shadow not initialized yet, v2_startup will handle it.
    v2_vm_frame_update(g, real_ds);
}

// ============================================================================
// VM State — struct V2VM is defined in engine/vm_gen.h (shared with the generated
// executors' translation units src/sdl/gen/exec_01cN.cpp).
// ============================================================================

// ObjRef backend (declared in v2_obj_view.h): forwards through the VM
// accessors (the VM's one read path and its one store path, with their hooks).
uint16_t ObjRef::u16(uint16_t col) const { return vm.ds_read((uint16_t)(slot + col)); }
void     ObjRef::w16(uint16_t col, uint16_t v) const { vm.ds_write((uint16_t)(slot + col), v); }
void     ObjRef::w8(uint16_t col, uint8_t v) const { vm.ds_write_b((uint16_t)(slot + col), v); }

// ============================================================================
// Opcode table (216 entries)
// ============================================================================
V2VMOpFn v2_vm_optable[256];
bool v2_vm_table_initialized = false;

// ============================================================================
// Tile map helper functions — exact replicas of original sub_141ba/b3/e0/13fc2
// ============================================================================

// sub_141ba: Read tile from tile map at (si, di). Returns full 16-bit tile word.
// Bounds-checks si against ds:0x25DC, di against ds:0x25DE.
// Out of bounds: returns 0x400 (si) or 0 (di).
uint16_t v2_vm_tile_read_141ba(V2VM& vm, uint16_t si, uint16_t di) {
    if (si >= vm.ds_read(DS_MAP_BP)) return 0x400;   // bounds exits leave DI
    if (di >= vm.ds_read(DS_MAP_HEIGHT)) return 0;
    uint16_t di2 = di << 1;
    uint16_t si2 = si << 1;
    si2 += vm.ds_read((uint16_t)(di2 - LUT_ROW_BASE));
    vm.di_track = di2;   // orig SHL di,1 on the success path
    vm.si_track = si2;   // orig si*2 + row base
    // fn-test: a unit may point [2E63] at the game DS segment (see
    // v2_fntest_ds_seg_override) — read the scratch DS then, like the
    // oracle reads its own DS image through raddr.
    if (v2_fntest_ds_seg_override && v2_fntest_ds_seg_ptr &&
        vm.ds_read(DS_SEG_TILEMAP) == v2_fntest_ds_seg_override) {
        return ld16u(v2_fntest_ds_seg_ptr + si2);
    }
    // fn-test parity: like v2_resolve_segment, read the tilemap segment
    // [ds:0x2E63] linearly from m2c::m (the oracle's raddr does exactly
    // that; the shadow tilemap is not populated in the selftest process).
    if (v2_replay_verify_active && v2_m2c_base) {
        return ld16u(v2_m2c_base
                            + ((uint32_t)vm.ds_read(DS_SEG_TILEMAP) << 4) + si2);
    }
    // Read from shadow tile map
    if (vm.g.eng.mem.tilemap_valid && si2 < V2_TILEMAP_SHADOW_SIZE - 1) {
        return ld16u(vm.g.eng.mem.tilemap + si2);
    }
    return 0;
}

// sub_141b3: Read tile index (lower 10 bits) at (si, di).
uint16_t v2_vm_tile_low_141b3(V2VM& vm, uint16_t si, uint16_t di) {
    return MapCell{v2_vm_tile_read_141ba(vm, si, di)}.tile();
}

// sub_141a7: Read tile TYPE at (si, di) — the class of the 141ba word:
// AND 0xFC00; XCHG ah,al; SHR ax,2 (== high 6 bits >> 10).
uint16_t v2_vm_tile_type_141a7(V2VM& vm, uint16_t si, uint16_t di) {
    return MapCell{v2_vm_tile_read_141ba(vm, si, di)}.cls();
}

// sub_14199: Read tile TYPE at PIXEL coords — PUSH si/di; si>>=4; di>>=4;
// CALL 141a7; POP di/si (caller's registers preserved — by-value here).
// (No engine code calls this VM-channel form — the function tests' unit of sub_14199 does, engine/fntest/vm_core.inc;
// the game is built without the unit, hence [[maybe_unused]]. Its raw-shadow twin is v2_tile_type_at_14199, objects.cpp.)
[[maybe_unused]] static uint16_t v2_vm_tile_type_px_14199(V2VM& vm, uint16_t si, uint16_t di) {
    return v2_vm_tile_type_141a7(vm, (uint16_t)(si >> 4), (uint16_t)(di >> 4));
}

// sub_141e0: Write tile word ax to tile map at (si, di).
// push si, di; di*=2; si*=2; si+=ds:[di-0x7098]; es=ds:0x2E63; es:[si]=ax; pop di, si.
void v2_vm_tile_write_141e0(V2VM& vm, uint16_t si, uint16_t di, uint16_t ax) {
    // Write to shadow tile map (not real memory — original handles the real tile map).
    uint16_t di2 = di << 1;
    uint16_t si2 = si << 1;
    si2 += vm.ds_read((uint16_t)(di2 - LUT_ROW_BASE));
    // fn-test: [2E63]→game-DS override (see 141ba) — mirror the write into
    // the scratch DS so it is compared byte-for-byte against the oracle's.
    if (v2_fntest_ds_seg_override && v2_fntest_ds_seg_ptr &&
        vm.ds_read(DS_SEG_TILEMAP) == v2_fntest_ds_seg_override) {
        st16(v2_fntest_ds_seg_ptr + si2, ax);
        return;
    }
    if (vm.g.eng.mem.tilemap_valid && si2 < V2_TILEMAP_SHADOW_SIZE - 1) {
        st16(vm.g.eng.mem.tilemap + si2, ax);
    }
}

// sub_13fc2: Mark tile dirty — writes to DS tracking arrays + VGA pages.
// Writes: ds:0x32, ds:0x6C, ds:0x6E, tracking arrays at ds:[bx-0x78C*], ds:0x8734.
// Also writes 4 tile words to FS (VGA) pages — skipped for v2.
// Called with si=X_tile, di=Y_tile, ax=tile_value.
void v2_vm_tile_dirty_13fc2(V2VM& vm, uint16_t si, uint16_t di, uint16_t ax) {
    vm.g.eng.tile_dirty_calls++;
    vm.ds_write(DS_MODE_WORD, ax);
    uint16_t x_pix = si << 4;   // si * 16
    uint16_t y_pix = di << 4;   // di * 16
    vm.ds_write(DS_TEXT_COL, x_pix);
    vm.ds_write(DS_TEXT_ROW, y_pix);

    // Compute tile position for VGA page
    uint16_t di_q = y_pix >> 2;
    uint16_t si_q = x_pix >> 2;
    uint16_t row_base = vm.ds_read((uint16_t)(di_q - LUT_ROW_BASE));
    uint16_t bp_val = (row_base << 1) + si_q;

    // FS writes: original reads 4 tile words from ES (tilemap), writes to FS (render tilemap)
    // with OR 1 (RenderWord::MARK) at VGA page addresses.
    // ES = ds:0x2E63, FS = ds:0x2E69. May be same or different segments.
    // bx = (tile_value & 0x3FF) * 8 + ds:0x2E65
    // Page 1: fs:[bp] = es:[bx] | 1, fs:[bp+2] = es:[bx+2] | 1
    // Page 2: bp += ds:0x8F6C; fs:[bp] = es:[bx+4] | 1, fs:[bp+2] = es:[bx+6] | 1
    // v2: write to shadow tilemap (covers both ES and FS if same segment).
    // If FS != ES, verify_fs_vs_es will detect the difference.
    {
        // Original: bx = (ax & 0x3FF) * 8. Reads from GS tiledata at ds:[bx + ds:0x2E65].
        // BUT: the READ source is NOT tilemap — it's the GS tiledata area appended TO tilemap
        // at offset ds:0x2E65 (= decompressed tilemap size, where GS→ES copy was placed).
        // Reads: es:[bx], es:[bx+2], es:[bx+4], es:[bx+6] (from tilemap segment = GS copy area)
        // Writes: fs:[bp], fs:[bp+2], fs:[bp+stride], fs:[bp+stride+2] (to FS render tilemap)
        uint16_t bx_tile = MapCell{ax}.tile_data();
        bx_tile += vm.ds_read(DS_DECOMP_DI_END);
        // READ from tilemap (ES) at GS copy area
        uint16_t w0 = ld16u(vm.g.eng.mem.tilemap + bx_tile);
        uint16_t w1 = ld16u(vm.g.eng.mem.tilemap + bx_tile + 2);
        uint16_t w2 = ld16u(vm.g.eng.mem.tilemap + bx_tile + 4);
        uint16_t w3 = ld16u(vm.g.eng.mem.tilemap + bx_tile + 6);
        // WRITE to FS (render tilemap) with the mark: OR 1
        // Page 1: fs:[bp], fs:[bp+2]
        st16(vm.g.eng.mem.fs + bp_val, w0 | RenderWord::MARK);
        st16(vm.g.eng.mem.fs + (uint16_t)(bp_val + 2), w1 | RenderWord::MARK);
        // Page 2: fs:[bp + stride], fs:[bp + stride + 2]
        uint16_t bp2 = bp_val + vm.ds_read(DS_FS_PAGE_STRIDE);
        st16(vm.g.eng.mem.fs + bp2, w2 | RenderWord::MARK);
        st16(vm.g.eng.mem.fs + (uint16_t)(bp2 + 2), w3 | RenderWord::MARK);
        vm.si_track = w3;   // orig: last MOV si, es:[bx+6]
    }

    // Tracking arrays: store tile position + pixel coords.
    // NOTE: orig writes bp AFTER `add bp, ds:8F6Ch` (= bp_val + stride = bp2).
    // (eip 0x4035 in sub_13fc2: mov [bx-0x78CA], bp — bp here is post-add).
    uint16_t bp_after = bp_val + vm.ds_read(DS_FS_PAGE_STRIDE);
    uint16_t cx_count = vm.ds_read(DS_COUNTER_8734);
    uint16_t bx_idx = cx_count << 1;
    vm.ds_write((uint16_t)(bx_idx - 0x78CA), bp_after);
    vm.ds_write((uint16_t)(bx_idx - 0x78C8), x_pix);
    vm.ds_write((uint16_t)(bx_idx - 0x78C6), y_pix);

    // Register exits: orig SHL di,4 / SHR di,2 leaves di = di*4;
    // si ends as the last tile word read (es:[bx+6]); the bounds-check tail
    // (0x4047-0x406C) touches neither.
    vm.di_track = (uint16_t)(di << 4) >> 2;
    // w3 only exists on the tilemap-valid path; mirror orig: si written there.

    // Viewport bounds check — increment counter by 3 if tile visible
    uint16_t vx = (uint16_t)(x_pix - vm.ds_read(DS_VIEWPORT_X) + 0x10);
    if (vx <= (uint16_t)(vm.g.eng.view_w + 0x20)) {   // 0x160 = W + 0x20
        uint16_t vy = (uint16_t)(y_pix - vm.ds_read(DS_VIEWPORT_Y) + 0x10);
        if (vy <= 0xD0) {
            vm.ds_write(DS_COUNTER_8734, cx_count + 3);
        }
    }
}

// ============================================================================
// Execute VM for one animation object
// ============================================================================

// ============================================================================
// Stage 3A gencode: transpiled object code (fetch-decode loop unrolled into
// direct handler calls with static control flow). The generated functions
// live in src/sdl/gen/*.gen.inc, compiled per chunk in src/sdl/gen/exec_01cN.cpp (the
// handlers they call have external linkage). G_PRE/G_POST reproduce the interpreter loop's per-opcode side
// channels exactly (si_track seed, the instruction's two watch points — test mode's hash-before snaps,
// trace_record_v2_ext and per-slot trace ring), so a gencode binary verifies against the real side
// through the standard canon. Unknown pc returns false — the caller resumes
// the classic interpreter loop on coherent vm state.
// ============================================================================
#ifdef V2_GENCODE
int v2_gencode_enabled() {
    static const bool on = !dbg::is_zero("V2_GENCODE");
    return on;
}
// G_PRE / G_POST — the executor macros — live in
// engine/vm_gen.h with the generated executors (built per chunk in src/sdl/gen/exec_01cN.cpp).

// The executors themselves are compiled per chunk: src/sdl/gen/exec_01cN.cpp
// includes chunk_01cN.gen.inc + anim_01cN.gen.inc and exports the _entry points.

bool v2_gen_anim_dispatch(V2VM& vm, uint16_t& anim_bx) {
    if (!v2_gencode_enabled() || vm.g.eng.gen_tmpl_dirty) return false;
    { static bool _logged = false;
      if (!_logged) { _logged = true;
          v2_log(Log::Vm, "V2-GEN: anim dispatch active (chunk 0x%X, bx=%04X)\n",
                  vm.g.template_chunk(), anim_bx); } }
    switch (vm.g.template_chunk()) {
    case 0x1C1: return v2_gen_anim_1c1_entry(vm, anim_bx);
    case 0x1C2: return v2_gen_anim_1c2_entry(vm, anim_bx);
    case 0x1C3: return v2_gen_anim_1c3_entry(vm, anim_bx);
    case 0x1C4: return v2_gen_anim_1c4_entry(vm, anim_bx);
    case 0x1C5: return v2_gen_anim_1c5_entry(vm, anim_bx);
    case 0x1C6: return v2_gen_anim_1c6_entry(vm, anim_bx);
    default: return false;
    }
}

#endif // V2_GENCODE

void v2_vm_execute_object(GameState& g, uint16_t obj_idx) {
    v2_trace_object_env_init();

    uint16_t code_seg = g.obj_at(obj_idx).code_seg();
    if (!code_seg) return;

    // The object has code: its pass is entered (test mode compares the animation-update flag of both sides here).
    v2_watch_vm_object_entry(g, obj_idx);

    // Exact replica of sub_1424c init logic:
    // 1. Check timer flag (0x1000) + timer countdown
    uint16_t flags = g.obj_at(obj_idx).flags();
    if (flags & 0x1000) {
        uint16_t timer = g.obj_at(obj_idx).timer();
        if (timer != 0) {
            // Original: DEC [si+0x1715] then FALL THROUGH to loc_14266 (continue VM processing).
            // Does NOT skip execution — timer is just decremented.
            g.obj_at((uint16_t)(obj_idx)).timer(timer - 1);
        }
    }

    // 2. Store current obj to ds:0x42
    g.cur_obj(obj_idx);
    V2CoopExecGuard _coop_exec(g.eng.coop, obj_idx);    // co-op (v2_coop.h): this object's view of the input words while its code runs

    // 3. Clear ds:0x38E
    g.coll_bit_idx(0);

    int slot = obj_idx / 2;
    if (slot >= 128) return;

    // The object's pass begins, before its animation update: test mode records the pre-animation DS hash here
    // (the opcode=0xFE marker of its trace); the game is built without a listener.
    v2_watch_vm_object_begin(g, obj_idx, slot);

    // 4. Exact replica of sub_1424c loc_14270..loc_142a2
    // loc_14270: es = ds:[si+0x1355]  — ALWAYS set from code_seg
    uint16_t es_seg = code_seg;

    // loc_14274: test [si+0x1585], 0x200; JNZ → animation update
    // loc_1427C: cmp ds:0x32F, 0; JZ → skip to loc_142a2
    bool anim_update = (flags & 0x200) || g.transition() != 0;
    if (anim_update) {
        uint16_t anim_idx = g.obj_at(obj_idx).anim_idx();
        if (anim_idx & 0x8000) return;
        uint16_t bx_anim = anim_idx * 0x15;
        uint16_t anim_seg = g.seg_anim();
        es_seg = anim_seg;
        uint8_t* anim_es = v2_resolve_segment(anim_seg, g);
        uint16_t new_pc = ld16u(anim_es + bx_anim + 3);
        g.obj_at((uint16_t)(obj_idx)).pc(new_pc);
    }

    // loc_142a2: bx = [si+0x132D]  — read PC from shadow (may have been updated above)
    uint16_t init_pc = g.obj_at(obj_idx).pc();

    V2VM vm{g};                                                // the scripts run on the state this function was handed: every read and store goes through it
    vm.es = v2_resolve_segment(es_seg, g);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr; // seg000 CS base
    vm.obj = obj_idx;
    vm.slot = slot;
    vm.running = true;
    vm.carry = false;
    vm.pc = init_pc;

#ifdef V2_GENCODE
    // Stage 3A: transpiled dispatch for the world template chunk.
    // The generated model is TOTAL (rec_scan entries + anim continuations;
    // fallback counter 0/0 across canon 58 + monkey 37) — a false return
    // (pc outside the model) is a hard bug, not a fallback case.
    if (v2_gencode_enabled() && !g.eng.gen_tmpl_dirty
        && es_seg != 0 && es_seg == g.seg_anim()) {
        bool g_ok = false, g_known = true;
        switch (g.template_chunk()) {
        case 0x1C1: g_ok = v2_gen_exec_1c1_entry(vm); break;
        case 0x1C2: g_ok = v2_gen_exec_1c2_entry(vm); break;
        case 0x1C3: g_ok = v2_gen_exec_1c3_entry(vm); break;
        case 0x1C4: g_ok = v2_gen_exec_1c4_entry(vm); break;
        case 0x1C5: g_ok = v2_gen_exec_1c5_entry(vm); break;
        case 0x1C6: g_ok = v2_gen_exec_1c6_entry(vm); break;
        default: g_known = false; break;   // synthetic fn-test worlds
        }
        if (g_known) {
            if (!g_ok && !v2_fntest_loop_allowed) {
                fprintf(stderr, "FATAL: #96 pc 0x%04X outside the generated model "
                        "(obj=%d tmpl=0x%04X) — interpreter loop is retired\n",
                        vm.pc, obj_idx, g.template_chunk());
                need_quit = true; SDL_Delay(50); _exit(1);
            }
            if (g_ok) return;   // gen path is complete
            // fn-test: fall through to the loop below (unit worlds may stitch
            // template pcs the model doesn't claim).
        }
        // unknown chunk: synthetic world — loop below (the fn-test gate under it).
    }
    // The interpreter loop survives ONLY for the fn-test units (their
    // bytecode lives in a test segment the gen cannot claim) and
    // for a modded template chunk (g.eng.gen_tmpl_dirty). Battle builds on canon
    // data never reach it — guard against silent regressions.
    if (v2_gencode_enabled() && !v2_fntest_loop_allowed && !g.eng.gen_tmpl_dirty) {
        fprintf(stderr, "FATAL: #96 interpreter loop entered outside fn-test "
                "(obj=%d es=%04X pc=%04X)\n", obj_idx, es_seg, init_pc);
        need_quit = true; SDL_Delay(50); _exit(1);
    }
#endif
    // loc_142A6: fetch, dispatch, again — until an instruction ends the pass. The original's loop counts nothing,
    // and neither does this one (a count of 10000 instructions stood here and ended the pass silently).
    while (vm.running) {
        v2_interp_fallback_note(0, vm.pc);   // probe: ops executed by the loop
        uint16_t pc_before = vm.pc;
        uint16_t acc_before = vm.acc; // save BEFORE opcode
        // The instruction is about to run: test mode snapshots the DS hashes BEFORE the opcode here — they
        // travel to the instruction's end in the token. The game is built without a listener: traces are
        // never compared there, hashes would be pure overhead (~64KB scan per opcode ≈ 100MB/frame at
        // 1600 ops/frame).
        const V2WatchStep step_watch = v2_watch_vm_step_begin(g, obj_idx);
        uint8_t opcode = vm.read_u8();
        // Stage-1 disassembler ground truth (V2_PC_DUMP): shared helper —
        // the gencode path records the same stream from G_PRE.
        v2_pcdump_note(g, pc_before, opcode);
        // Orig loc_142A6: MOV si,es:[bx]; AND si,0xFF; SHL si,1 — si enters
        // every handler as opcode*2 (the shadow-register model).
        vm.si_track = (uint16_t)(opcode << 1);

        if (opcode > 0xD7) {
            if (v2_fntest_vm_soft) { v2_fntest_vm_soft = 2; return; }  // fn-test: soft abort → runner scores it
            fprintf(stderr, "FATAL: VM opcode 0x%02X > 0xD7 at pc=%04X obj=%d\n", opcode, pc_before, obj_idx);
            need_quit = true; SDL_Delay(50); _exit(1);
        }
        if (!v2_vm_optable[opcode]) {
            if (v2_fntest_vm_soft) { v2_fntest_vm_soft = 2; return; }
            fprintf(stderr, "FATAL: unimplemented VM opcode 0x%02X at pc=%04X obj=%d\n", opcode, pc_before, obj_idx);
            need_quit = true; SDL_Delay(50); _exit(1);
        }
        v2_vm_optable[opcode](vm);

        // Per-object detailed trace (configurable via v2_trace_object)
        if (obj_idx == v2_trace_object) v2_probe_obj_trace(vm, opcode, pc_before, acc_before);

        // The instruction has run: test mode records its trace entry here — for ALL opcodes, used by
        // trace_compare to find first divergence between orig and v2 — and the per-slot ring.
        v2_watch_vm_step_end(step_watch, g, obj_idx, vm.slot, opcode, pc_before, vm.pc,
                             acc_before, vm.acc, vm.es);
    }
    g.eng.vm_di_track = vm.di_track;   // persist exit di for the next object
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/vm_core.inc"
#endif
