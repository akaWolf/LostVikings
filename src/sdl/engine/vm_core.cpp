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

// sub_14207 (eip 0x4207..0x424B): the pass over the objects' scripts. Behind every object run the ones it has made in
// slots the pass has gone by — opcode 14h queues them (4FB1..4FBF) — and behind a queued one those it has queued in
// its turn: the queue's length is read anew each time (4235). The queue's counter is the pass's own: it lies on the
// stack while the object runs (422F push di, 4233 pop di), whatever the script does with the register; the object is
// entered with it (vm_di_track). Both loops run their body before the test, and both tests are signed.
// (Two forms stood here. The frame's, in v2_phase_vm, took the queue's length once: an object made by a queued one
// ran a frame late. This one, the transition's, let the script move the counter — a note of the time said that the
// original does.)
void v2_vm_pass_14207(GameState& g) {
    v2_clear_velocities_15517(g);                                              // 4207 call sub_15517
    g.prio_count(0);                                                           // 420A mov word ptr ds:376h, 0
    g.coll_phase(0);                                                           // 4210 mov word ptr ds:390h, 0
    uint16_t si = 0;                                                           // 4216 mov si, 0
    do {
        v2_vm_execute_object(g, si);                                           // 4219 call sub_1424C
        if (g.prio_count() != 0) {                                             // 421C cmp word ptr ds:376h, 0 / 4221 jz loc_14242
            uint16_t di = 0;                                                   // 4224 mov di, 0
            do {
                const uint16_t queued = g.word((uint16_t)(di + DS_PRIO_QUEUE)) & 0xFF;   // 4227 mov si, [di+378h] / 422B and si, 0FFh
                g.eng.vm_di_track = di;
                v2_vm_execute_object(g, queued);                               // 422F push di / 4230 call sub_1424C / 4233 pop di
                di++;                                                          // 4234 inc di
            } while ((int16_t)di < (int16_t)g.prio_count());                   // 4235 cmp di, ds:376h / 4239 jl loc_14227
            g.eng.vm_di_track = di;
            g.prio_count(0);                                                   // 423B mov word ptr ds:376h, 0
        }
        si += 2;                                                               // 4242 add si, 2
    } while ((int16_t)si < (int16_t)g.obj_count());                            // 4245 cmp si, ds:372h / 4249 jl loc_14219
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
// si and di are the registers: a cell of the map leaves its place in the map's segment and its row's in the table of
// rows in them; the bounds' exits leave them as they were.
static uint16_t v2_tile_read_141ba(GameState& g, uint16_t& si, uint16_t& di) {
    if (si >= g.map_bp()) return 0x400;                  // 41BA cmp si, ds:25DCh / jb / 41C0 mov ax, 400h
    if (di >= g.map_height()) return 0;                  // 41C4 cmp di, ds:25DEh / jb / 41CA mov ax, 0
    di <<= 1;                                            // 41CE shl di, 1
    si <<= 1;                                            // 41D0 shl si, 1
    si += g.word((uint16_t)(di - LUT_ROW_BASE));         // 41D2 add si, [di-7098h]
    // 41D7 mov es, ds:2E63h / 41DB mov ax, es:[si] — the word at that far address, wherever the segment word points
    // and whatever lies at the offset (engine/memory.h V2Seg). (fn-test: a unit may point [2E63] at the game DS segment —
    // v2_fntest_ds_seg_override — and the word is then its scratch DS's, like the oracle reads its own DS image
    // through raddr; under v2_replay_verify_active it is m2c::m's, where the oracle's raddr reads it.)
    return V2Seg(g, g.seg_tilemap()).word(si);
}
// ... for the scripts, whose VM follows the two registers.
uint16_t v2_vm_tile_read_141ba(V2VM& vm, uint16_t si, uint16_t di) {
    const bool on_map = si < vm.g.map_bp() && di < vm.g.map_height();
    const uint16_t ax = v2_tile_read_141ba(vm.g, si, di);
    if (on_map) { vm.di_track = di; vm.si_track = si; }
    return ax;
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
uint16_t v2_tile_type_at_14199(GameState& g, uint16_t x, uint16_t y) {
    uint16_t si = x >> 4, di = y >> 4;
    return MapCell{v2_tile_read_141ba(g, si, di)}.cls();
}

// sub_141e0: Write tile word ax to tile map at (si, di).
// push si, di; di*=2; si*=2; si+=ds:[di-0x7098]; es=ds:0x2E63; es:[si]=ax; pop di, si.
void v2_vm_tile_write_141e0(V2VM& vm, uint16_t si, uint16_t di, uint16_t ax) {
    uint16_t di2 = di << 1;                              // 41E2 shl di, 1
    uint16_t si2 = si << 1;                              // 41E4 shl si, 1
    si2 += vm.ds_read((uint16_t)(di2 - LUT_ROW_BASE));   // 41E6 add si, [di-7098h]
    // 41EB mov es, ds:2E63h / 41EF mov es:[si], ax — no bounds: a cell outside the map is stored wherever the offset
    // falls, in the map's segment or behind its allocation (engine/memory.h V2Seg). (fn-test: with [2E63] pointed at
    // the game DS — see 141ba — the word goes into the scratch DS, where it is compared with the oracle's.)
    V2Seg(vm.g, vm.ds_read(DS_SEG_TILEMAP)).word(si2, ax);
}

// sub_13fc2: a cell of the map has changed — its four render words go into the render map, marked.
// Writes: ds:0x32, ds:0x6C, ds:0x6E, tracking arrays at ds:[bx-0x78C*], ds:0x8734, four words at fs.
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

    // 3FE3..4028: bx = the cell's tile number times 8, behind the map (ds:2E65h: the copy of the tile data's head
    // sub_173C7 puts there); es = ds:2E63h, fs as sub_173C7 has left it. Four times: mov si, es:[bx+k] / mov fs:[bp+j], si /
    // or word fs:[bp+j], 1 — a word is read after the word before it has been stored, and the mark goes on in the
    // memory it was stored to; the second pair lies a row of the render map further (add bp, ds:8F6Ch, 400Fh).
    const uint16_t bx_tile = (uint16_t)(MapCell{vm.ds_read(DS_MODE_WORD)}.tile_data() + vm.ds_read(DS_DECOMP_DI_END));
    {
        const V2Seg es(vm.g, vm.ds_read(DS_SEG_TILEMAP)), fs(vm.g, vm.g.eng.mem.reg_fs);
        auto put = [&](uint16_t from, uint16_t to) -> uint16_t {
            const uint16_t w = es.word(from);
            fs.word(to, w);
            fs.word(to, fs.word(to) | RenderWord::MARK);
            return w;
        };
        put(bx_tile, bp_val);
        put((uint16_t)(bx_tile + 2), (uint16_t)(bp_val + 2));
        const uint16_t bp2 = bp_val + vm.ds_read(DS_FS_PAGE_STRIDE);
        put((uint16_t)(bx_tile + 4), bp2);
        vm.si_track = put((uint16_t)(bx_tile + 6), (uint16_t)(bp2 + 2));   // si keeps the last word read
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
    if (flags & OBJF_TIMER) {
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
    bool anim_update = (flags & OBJF_OUTSIDE) || g.transition() != 0;
    if (anim_update) {
        uint16_t type = g.obj_at(obj_idx).type();
        if (type & 0x8000) return;
        uint16_t record = type * 0x15;
        uint16_t anim_seg = g.seg_anim();
        es_seg = anim_seg;
        uint16_t new_pc = V2Seg(g, anim_seg).word((uint16_t)(record + 3));   // 4296 mov es, ds:2E67h / 429A mov ax, es:[bx+3]
        g.obj_at((uint16_t)(obj_idx)).pc(new_pc);
    }

    // loc_142a2: bx = [si+0x132D]  — read PC from shadow (may have been updated above)
    uint16_t init_pc = g.obj_at(obj_idx).pc();

    V2VM vm{g};                                                // the scripts run on the state this function was handed: every read and store goes through it
    vm.es = V2Seg(g, es_seg);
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
                             acc_before, vm.acc, vm.es.seg);
    }
    g.eng.vm_di_track = vm.di_track;   // persist exit di for the next object
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/vm_core.inc"
#endif
