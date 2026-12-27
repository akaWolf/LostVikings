// vm_gen.h — the script VM's state, which the engine's VM files (vm_core, vm_ops,
// vm_collision, vm_anim) and the generated executors share.
//
// The transpiled world-script executors (src/sdl/gen/chunk_01cN.gen.inc, the
// anim executors anim_01cN.gen.inc; tools/data/gen_transpile.py) used to be
// #included into the engine's single translation unit. That unit (54 MB of
// generated source) needs more than 7 GB under gcc -O2 — the GitHub runners lost
// the Windows builds to it, and a local gcc build was impossible. They now compile
// per chunk in src/sdl/gen/exec_01cN.cpp, which include this header: the VM
// state (struct V2VM) with the accumulator's proxy, the anim command ring, the executor
// macros (G_PRE/G_POST) and the declarations of every engine helper the
// generated code calls (v2_vm_gen_decls.gen.inc, kept by
// tools/data/gen_vm_decls.py). Nothing here changes behaviour: the helpers
// merely gained external linkage, the executors are the same instruction
// blocks in piece functions.
#ifndef V2_VM_GEN_H
#define V2_VM_GEN_H
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "v2_render_funcs.h"  // v2_m2c_base
#include "v2_ds_layout.h"
#include "v2_gamestate.h"     // GameState: the state a VM runs on
#include "v2_obj_view.h"      // ObjRef (its u16 / w16 / w8 are defined in engine/vm_core.cpp)
#include "engine/loop.h"      // the engine's game_frame (the game-frame counter)
#include "engine/watch.h"     // the instruction's two watch points of the macros below
#include "debug/probes.h"     // v2_probe_obj_trace of G_POST
#include "engine/words.h"

// (the text accessors v2_text_ptr_of / v2_text_byte the inlined op 41/44 call
// are declared with the other helpers in v2_vm_gen_decls.gen.inc, generated
// by tools/data/gen_vm_decls.py from the executors' calls)
// The accumulator — the word at ds:[8Ah] the scripts compute in — as the VM has it: `vm.acc = v`, `vm.acc &= m`,
// `if (vm.acc == v)`. It is the field of the state the VM runs on: a store goes into the carrier's member, and
// into the image where the state has one, as a store through g.accumulator(v) does; a VM over a unit's image has
// its accumulator there.
// Where a call takes anything (a variadic one) it is read as its word: (uint16_t)vm.acc.
struct V2Acc {
    GameState& g;
    operator uint16_t() const        { return g.accumulator(); }
    V2Acc& operator=(uint16_t v)     { g.accumulator(v); return *this; }
    V2Acc& operator&=(uint16_t v)    { return *this = (uint16_t)((uint16_t)*this & v); }
    V2Acc& operator<<=(int sh)       { return *this = (uint16_t)((uint16_t)*this << sh); }
};

extern uint16_t v2_trace_object;      // V2_TRACE_OBJECT=<hex>: G_POST prints that object's steps (v2_probe_obj_trace, debug/probes.h)

// The anim commands run so far — by the anim cmd loop and by the anim executors alike (engine/vm_anim.cpp).
// Free-running: test mode's listener takes each frame's share (verify/watch.cpp, v2_watch_vm_end).
extern uint32_t v2_v2_anim_cmd_count;
extern uint64_t v2_op_anim_count[32]; // anim cmds (cmd <= 0x1A)
// Debug ring buffer for anim cmd trace (last N commands before error)
struct AnimCmdTrace {
    uint8_t cmd;
    uint16_t handler;
    uint16_t bx_before;
    uint16_t bx_after;
};
extern AnimCmdTrace v2_anim_trace[16];
extern int v2_anim_trace_idx;

// ============================================================================
// VM State
// ============================================================================
struct V2VM {
    GameState& g;         // The state the scripts run on: every operand read and store of the VM goes through it
    V2Acc acc;            // The accumulator: that state's word at ds:[8Ah]
    V2Seg es;             // The code segment: an instruction's bytes at es:[pc], wherever the offset falls (engine/memory.h)
    uint8_t* cs_base = nullptr; // CS segment base (seg000 = m2c_base + 0x1A20)
    uint16_t obj = 0;     // Current object index
    uint16_t pc = 0;      // Bytecode pointer
    bool running = false; // False when opcode 0x00 yields
    bool carry = false;   // Carry flag (set by animation load functions)
    int slot = 0;         // Object slot index (obj / 2)
    explicit V2VM(GameState& state) : g(state), acc{state} {}
    // Shadow SI register: NOT carried across opcodes — the orig
    // dispatcher rewrites si = opcode*2 at every fetch (loc_142a6). Handlers'
    // local si writers (channel getters, 12515 tail) update it; the op
    // 41/44/45 ch6/7 escapes store it into [bx+0x1DA9].
    uint16_t si_track = 0;
    // Shadow DI register: mirrors the 8086 DI value the orig VM
    // carries across opcodes/objects. Written by the deterministic DI writers
    // (ch3 field addressing, search scans, per-opcode MOV di sites) and read
    // by the ch6/7 escape paths of op 41/44/45, which store the STALE di into
    // the command buffer word [bx+0x1DAB] (the orig continues through the
    // wrapper writes with whatever di held at escape time).
    uint16_t di_track = 0;
    // DX clobber model for the ch4 getter (sub_12312 Path1, divergence №40):
    // MOV edx,15A4E35h (0x231E) + MUL edx (0x2324) leave EDX = high32 of
    // seed*0x15A4E35 — the real 386 destroys DX inside the RNG fetch. Opcode
    // bodies that keep a value in DX across a later dispatch (op27 X @0x4F11,
    // op29 Y @0x5025) must replace it with ch4_mul_dx when the LAST dispatch
    // took the ch4 Path1 route. Path2 (LFSR, [0x42C]!=0) clobbers only AX.
    // (EAX's high half also survives as low16(new_seed) after ROR — no 16-bit
    // VM path ever reads it, so it is not modelled.)
    // The dispatcher clears the flag before every dispatch.
    bool     ch4_mul_clobber = false;
    uint16_t ch4_mul_dx = 0;

    // Bytecode read helpers
    uint8_t  read_u8()  { uint8_t  v = es[pc]; pc += 1; return v; }
    uint16_t read_u16() { uint16_t v = es.word(pc); pc += 2; return v; }

    // DS read: the state's word at an address (at FFFFh its high byte is the one behind the segment, as the
    // original's read takes it)
    uint16_t ds_read(uint16_t addr) {
        uint16_t v = g.word(addr);
        // co-op (v2_coop.h): the executing object's view of the input / active-viking words
        if (g_v2_coop_players > 1 && V2_COOP_VIRT(addr)) v = v2_coop_view(addr, v, g);
        return v;
    }

    // DS write: the state's word at an address
    void ds_write(uint16_t addr, uint16_t val) {
        // The store is reported while a listener is armed (engine/watch.h) — the V2_NEXTLVL_TRACE=1
        // forensics channel of the writes into DS_LEVEL_LOAD listens here.
        if (v2_watch_ds_write_armed) v2_watch_ds_write(obj, pc, addr, val, g);
        // (interpreter bodies and helpers reach the fields with computed addresses: the state's store puts
        // the word into the members that own its bytes)
        // A word at the segment's last byte (FFFFh): the original's store — MOV [ea], reg with a 16-bit ea —
        // puts the low byte there and the high byte into the byte behind the segment, which is no part of the
        // DS; the state keeps it (v2_gamestate.h, V2_DS_BEHIND) and its store puts the two bytes so. (The store
        // was dropped whole — the unit of sub_16235 found it once its wrapper ran this function: [di+1B25h] at
        // FFFFh — and then stored the low byte alone, while the state had nowhere to keep the other.)
        g.word(addr, val);
    }

    // DS byte write
    void ds_write_b(uint16_t addr, uint8_t val) {
        // a uint16_t address is always inside the segment
        g.byte(addr, val);
    }

    // Field access for current object
    uint16_t field_r(uint16_t offset) { return ds_read(obj + offset); }
    void     field_w(uint16_t offset, uint16_t val) { ds_write(obj + offset, val); }
    // An object's columns by name (v2_obj_view.h), read and stored through ds_read / ds_write like the two above:
    // the object at a slot — vm.obj_at(di).world_x() — and the one this VM runs — vm.self().partner(vm.acc).
    ObjRef   obj_at(uint16_t slot_) { return ObjRef{*this, slot_}; }
    ObjRef   self() { return ObjRef{*this, obj}; }

    // Global access
    uint16_t global_r(uint16_t offset) { return ds_read(offset); }
    void     global_w(uint16_t offset, uint16_t val) { ds_write(offset, val); }
};

// The engine's helpers the generated code calls (external linkage; the list is
// derived from the generated files by tools/data/gen_vm_decls.py).
#include "gen/v2_vm_gen_decls.gen.inc"

// Entry points of the per-chunk translation units (src/sdl/gen/exec_01cN.cpp).
bool v2_gen_exec_1c1_entry(V2VM& vm);
bool v2_gen_exec_1c2_entry(V2VM& vm);
bool v2_gen_exec_1c3_entry(V2VM& vm);
bool v2_gen_exec_1c4_entry(V2VM& vm);
bool v2_gen_exec_1c5_entry(V2VM& vm);
bool v2_gen_exec_1c6_entry(V2VM& vm);
bool v2_gen_anim_1c1_entry(V2VM& vm, uint16_t& anim_bx);
bool v2_gen_anim_1c2_entry(V2VM& vm, uint16_t& anim_bx);
bool v2_gen_anim_1c3_entry(V2VM& vm, uint16_t& anim_bx);
bool v2_gen_anim_1c4_entry(V2VM& vm, uint16_t& anim_bx);
bool v2_gen_anim_1c5_entry(V2VM& vm, uint16_t& anim_bx);
bool v2_gen_anim_1c6_entry(V2VM& vm, uint16_t& anim_bx);

#ifdef V2_GENCODE
// The executor macros: every generated instruction is G_PRE(pc, op) ... G_POST(pc, op). An instruction reports
// itself at its two ends (engine/watch.h, v2_watch_vm_step_begin / _end) as the interpreter's loop does: test mode
// records its trace there — the DS hashes before, the record after — and the game is built without a listener.
// An object's pass has no count of instructions: it ends when an instruction ends it (sub_1424C's loop, loc_142A6,
// has none either — a script that never yields runs on, here as there).
#define G_PRE(PC, OP) \
        { const uint16_t _pcb = (PC); \
          const uint16_t _accb = vm.acc; \
          const V2WatchStep _ws = v2_watch_vm_step_begin(vm.g, vm.obj); \
          v2_pcdump_note(vm.g, (PC), (OP)); \
          vm.pc = (uint16_t)((PC) + 1); \
          vm.si_track = (uint16_t)((OP) << 1);
#define G_POST(PC, OP) \
          v2_watch_vm_step_end(_ws, vm.g, vm.obj, vm.slot, (OP), _pcb, vm.pc, _accb, vm.acc, vm.es.seg); \
          if (vm.obj == v2_trace_object) v2_probe_obj_trace(vm, (OP), _pcb, _accb); \
          if (!vm.running) return true; }
#endif // V2_GENCODE

#endif // V2_VM_GEN_H
