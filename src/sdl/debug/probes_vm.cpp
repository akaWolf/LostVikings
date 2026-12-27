// probes_vm.cpp — the probes taken out of the script VM's opcode handlers (engine/vm_ops*.cpp): the one-off
// traces of closed investigations — op 0F's exits, jumps into the high half of the segment, the priority queue's
// appends, the writes of op 57 into the item slots and the mute words, the text channel. The env-gated ones are
// silent otherwise; the counted ones print their first lines in every run, as they did. Below them, those of the
// collision side (engine/vm_collision.cpp): the tile search's first match, the Y snaps of object 0, the collision
// VM's instructions that move object 0's Y.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "debug/probes.h"
#include "app/log.h"
#include "debug/vars.h"
#include "engine/engine.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/vm_gen.h"   // V2VM
#include "engine/words.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_obj_view.h"
#include "v2_render_funcs.h"   // v2_m2c_base
#include "verify/watch.h"      // v2_verify_orig_frame: the original's frame of the post-VM records (0 in the game)

// Op 0F (sub_1431c) at its entry, before [334] gets bit 0.
void v2_probe_op_0f(V2VM& vm) {
    { static int _vc = 0; if (++_vc <= 10)
        v2_log(Log::Probe, "V2-op_0F[%d]: pre=%d post=%d rec=%d obj=%d pc=%04X 334before=%04X\n",
            _vc, vm.g.eng.game_frame, vm.g.eng.post_vm_iter, v2_verify_orig_frame(),
            vm.obj, vm.pc, vm.g.frame_flags()); }
}

// sub_142cf (the simple jump) before the target is read.
void v2_probe_es_jump(V2VM& vm) {
    if (vm.pc >= 0xC000) { static int _h=0; _h++; if(_h<=5) v2_log(Log::Probe,"V2-ES-JUMP: pc=%04X obj=%d\n",vm.pc,vm.obj); }
}

// sub_1250b (the channel dispatch of the text ops): word_2850A is written.
void v2_probe_text_ptr(uint16_t out_mode, uint16_t result, uint16_t seg001_off, uint16_t text_ptr) {
    { static const bool _t = dbg::is_set("V2_CH_TRACE");
      if (_t) { 
      v2_log(Log::Probe, "V2-2850A-VMOP[f%d]: mode=%02X dispatch_result=%04X seg001_off=%04X text_ptr=%04X\n",
              g_engine.game_frame, (uint8_t)out_mode, result, seg001_off, text_ptr); } }
}

// Op 41: the box's width and height are read from the text record.
void v2_probe_text_box(V2VM& vm, uint16_t text_ptr, uint16_t w, uint16_t h) {
    // diag (V2_CMDQ_LOG=1): which text record a box shows — the scene
    // review pipeline maps the seg001 pointer back to the SMD line
    { static const bool _tl = dbg::is_set("V2_CMDQ_LOG");
      if (_tl) { 
        v2_log(Log::Probe, "V2-TEXT41[f%d obj=%02X]: ptr=%04X w=%u h=%u\n",
                vm.g.eng.game_frame, vm.global_r(DS_CUR_OBJ), text_ptr, w, h); } }
}

// The spawn ops' tail: the new object stands before its parent — it is about to be appended to the priority queue.
void v2_probe_prio_append(V2VM& vm, uint16_t idx376, uint16_t di_new) {
    { static int _p=0; _p++; if(_p<=200) v2_log(Log::Probe,"V2-PRIO-W[#%d]: ds:376=%04X writing di=%04X (parent ds:42=%04X)\n", _p, idx376, di_new, vm.global_r(DS_CUR_OBJ)); }
}

// The spawn ops' tail: the new object stands at or after its parent — no append.
void v2_probe_prio_skip(V2VM& vm, uint16_t di_new) {
    static int _ps=0; _ps++;
    if(_ps<=200) v2_log(Log::Probe,"V2-PRIO-SKIP[#%d]: di=%04X >= ds:42=%04X (no append)\n", _ps, di_new, vm.global_r(DS_CUR_OBJ));
}

// Op 57 (sub_146a3): the address is read, the accumulator is about to be stored there.
void v2_probe_op_57(V2VM& vm, uint16_t addr) {
    // V2-OP57-3E4: trap writes to item slot region (0x3E4 master + 0x3FC mirror)
    if (addr >= 0x3E4 && addr <= 0x413) {
        static int _op57 = 0; _op57++;
        if (_op57 <= 500)
            v2_log(Log::Probe,
              "V2-OP57-3E4[%d]: obj=%02X pc=%04X addr=%04X(slot=%d) val=%04X lvl=%04X\n",
              _op57, vm.obj, (uint16_t)(vm.pc - 2), addr, (addr - (DS_HUD_ITEMS)) / 2,
              (uint16_t)vm.acc,   // the proxy read as its word: an object through the varargs prints garbage
              vm.g.level());
    }
    // V2-OP57-302: trap writes to music mute flag (sound dispatch sees 0=play, 1=mute).
    // Anim script in cutscene levels writes 0 here to force-unmute music.
    if (addr == 0x302 || addr == 0x304) {
        // the engine's game_frame: engine/engine.h
        v2_log(Log::Probe,
          "V2-OP57-302[f%d]: obj=%02X pc=%04X addr=%04X val=%04X lvl=%04X — writing music mute\n",
          vm.g.eng.game_frame, vm.obj, (uint16_t)(vm.pc - 2), addr,
          (uint16_t)vm.acc, vm.g.level());
    }
}

// The tile search of the collision helpers (loc_15a87): a tile type equals the filter's — the search is about to
// answer with it.
void v2_probe_tile_search_match(V2VM& vm, uint16_t si, uint16_t y_start, uint8_t al, uint8_t fval, uint16_t filter_si,
                                uint16_t si_div16, uint16_t di_div16) {
    // Debug: compare shadow tilemap vs real tilemap
    static bool loc15a70_dbg = false;
    if (!loc15a70_dbg && v2_vm_real_ds_ptr) {
        loc15a70_dbg = true;
        uint16_t real_tile_seg = ld16u(v2_vm_real_ds_ptr + DS_SEG_TILEMAP);
        uint16_t di2 = di_div16 << 1, si2 = si_div16 << 1;
        uint16_t row_off_s = vm.g.word((uint16_t)(di2 - LUT_ROW_BASE));
        uint16_t shadow_tile = ld16u(vm.g.eng.mem.tilemap + si2 + row_off_s);
        uint16_t row_off_r = ld16u(v2_vm_real_ds_ptr + (uint16_t)(di2 - LUT_ROW_BASE));
        uint8_t* real_tm = v2_m2c_base + (uint32_t)real_tile_seg * 16;
        uint16_t real_tile = ld16u(real_tm + si2 + row_off_r);
        v2_log_out(Log::Probe, "V2-DBG-15A70: MATCH! si=%d di=%d al=%d fval=%d shadow_tile=0x%04X real_tile=0x%04X filter=%d obj=%d\n",
               si, y_start, al, fval, shadow_tile, real_tile, filter_si, vm.obj);
    }
}

// sub_15972 (the Y snap after a tile collision) at its entry.
void v2_probe_y_snap_tile(V2VM& vm, int16_t ax, uint16_t di) {
    if (di == 0) {
        static int _s15972 = 0; if (++_s15972 <= 30)
            v2_log(Log::Probe, "V2-15972[%d]: di=0 ax=%04X(s=%d) Y=%04X Y_end=%04X Y_start=%04X\n",
                _s15972, (uint16_t)ax, ax, vm.ds_read(OBJ_WORLD_Y), vm.ds_read(OBJ_BBOX_Y1), vm.ds_read(OBJ_BBOX_Y0));
    }
}

// sub_15DA8 (the Y snap after an object collision) at its entry.
void v2_probe_y_snap_obj(V2VM& vm, int16_t ax_dir, uint16_t si_partner, uint16_t di) {
    if (di == 0) {
        static int _s15da8 = 0; if (++_s15da8 <= 30)
            v2_log(Log::Probe, "V2-15DA8[%d]: di=0 ax_dir=%d si=%04X Y=%04X Y_end=%04X p_Y_end=%04X p_Y_start=%04X\n",
                _s15da8, ax_dir, si_partner, vm.ds_read(OBJ_WORLD_Y), vm.ds_read(OBJ_BBOX_Y1),
                vm.obj_at(si_partner).bbox_y1(), vm.obj_at(si_partner).bbox_y0());
    }
}

// The collision VM (sub_15569): an instruction of object 0 — its world Y before, and the line when it moved
// (the first 30).
uint16_t v2_probe_coll_step_begin(GameState& g, uint16_t obj_si) {
    uint16_t y_pre = (obj_si == 0) ? g.obj_at(0).world_y() : 0;
    return y_pre;
}
void v2_probe_coll_step_end(uint16_t y_pre, GameState& g, uint16_t obj_si, uint8_t opcode, uint16_t pc_before) {
    static int _coll0_trace = 0;
    if (obj_si == 0) {
        uint16_t y_post = g.obj_at(0).world_y();
        if (y_post != y_pre && _coll0_trace < 30) {
            _coll0_trace++;
            v2_log(Log::Probe, "V2-COLL-VM-Y[%d]: obj0 op=%02X pc=%04X Y %04X->%04X\n",
                _coll0_trace, opcode, pc_before, y_pre, y_post);
        }
    }
}

// The world-script VM, an instruction of the traced object has run (the interpreter's loop and the executors'
// G_POST test `obj == v2_trace_object` inline and call this): V2_TRACE_OBJECT=<hex>.
void v2_probe_obj_trace(V2VM& vm, uint8_t opcode, uint16_t pc_before, uint16_t acc_before) {
    v2_log(Log::Probe, "V2-OBJ-TRACE: obj=%02X op=%02X pc=%04X→%04X acc=%04X→%04X es=%04X\n",
        vm.obj, opcode, pc_before, vm.pc, acc_before, (uint16_t)vm.acc,
        vm.g.obj_at(vm.obj).code_seg());
}

// The anim frame runner at its entry (the object's anim pc is read): object 0 entering a frame whose first byte is
// no anim command — once.
void v2_probe_anim_frame_entry(V2VM& vm, uint16_t anim_bx, uint16_t di) {
    // Debug: log anim frame entry for problematic cases
    static bool anim_debug = false;
    if (!anim_debug && vm.obj == 0) {
        uint8_t first_byte = vm.es[anim_bx];
        if (first_byte > 0x1A) {
            anim_debug = true;
            v2_log_out(Log::Probe, "V2-VM: anim frame entry: obj=%d anim_bx=0x%04X first_byte=0x%02X timer(0x78)=0x%04X timer_saved(OBJ_ANIM_TIMER)=0x%04X\n",
                   vm.obj, anim_bx, first_byte, vm.ds_read(DS_ANIM_TIMER), vm.obj_at(di).anim_timer());
            v2_log_out(Log::Probe, "  es=%p code_seg=0x%04X\n", (void*)vm.es.base,
                   vm.obj_at(di).code_seg());
        }
    }
}
