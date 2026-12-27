// probes_hud.cpp — the probes taken out of the HUD's and the active viking's functions (engine/hud.cpp): the
// blink gate of sub_10813 (forensics and the earlier one-off traces). Closed investigations' instruments: the
// env-gated ones are silent otherwise, the counted ones print their first few lines in every run, as they did.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "debug/probes.h"
#include "app/log.h"
#include "debug/vars.h"
#include "engine/engine.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/words.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_obj_view.h"

// sub_10813 at its entry: the flag byte_2AA9A and the active viking are read.
void v2_probe_blink_entry(GameState& g, uint8_t flag_9a, uint16_t active) {
    // Forensics (V2_10813_LOG=1): entry state of the SHADOW blink gate —
    // pairs with ORIG-10813 in seg000 to find where the verdicts split.
    {
        static const bool _bl = dbg::is_set("V2_10813_LOG");
        if (_bl) {
            // the engine's game_frame: engine/engine.h
            v2_log(Log::Probe, "V2-10813[f%d]: flag=%02X act=%04X vx=%04X wx=%04X wy=%04X 3B6=%04X 3B8=%04X\n",
                    g.eng.game_frame, flag_9a, active,
                    g.obj_at(active).world_x(),
                    g.viewport_x(), g.viewport_y(),
                    g.input_keys(), g.input_edges());
        }
    }
}

// sub_10813 past its flag gate.
void v2_probe_blink_pre(GameState& g, uint8_t flag_9a, uint16_t active, uint16_t prev) {
    { uint16_t _lv = g.level(); static int _dm2=0;
      if (_lv == 0x002B && _dm2 < 10) { _dm2++;
      v2_log(Log::Probe, "V2-PRE-BLINK[%d]: lv=%04X 117D=%04X 117F=%04X flag=%02X act=%d prev=%d blink=%04X\n",
        _dm2, _lv, g.render_117d(), g.render_117f(),
        flag_9a, active, prev, g.blink_counter()); } }
}

// sub_10813: the active viking is on screen.
void v2_probe_blink_on_screen(GameState& g, uint8_t flag_9a, uint16_t active, uint16_t prev) {
    { static int _dbg = 0; if (_dbg < 5) { _dbg++;
      uint16_t s_val = g.obj_at(0).sub_slot();
      v2_log_out(Log::Probe, "V2-DBG-10813: active=%d prev=%d flag=%02X 414D=%02X [1A85]=%04X\n",
        active, prev, flag_9a, g.byte(DS_PROBE_414D) /* diag probe INSIDE level_pal_chunks (color #x of pal slot) — raw by intent */, s_val); } }
}

// sub_10813: the blink hides the active viking's sub-sprite — the mode word it is about to write.
void v2_probe_blink_hide(GameState& g, uint16_t sub_di) {
    { uint16_t _ta = (uint16_t)(sub_di + OBJ_DIRTY_MODE);
      if (_ta >= 0x117D && _ta <= 0x1181) { static int _bh=0; if(_bh<5){_bh++;
        v2_log(Log::Probe,"V2-BLINK-HIDE: sub_di=%04X addr=%04X was=%04X\n",sub_di,_ta,g.word(_ta));} } }
}

// sub_10813: the blink shows the sub-sprite again.
void v2_probe_blink_show(GameState& g, uint16_t sub_di) {
    { uint16_t _ta = (uint16_t)(sub_di + OBJ_DIRTY_MODE);
      if (_ta >= 0x117D && _ta <= 0x1181) { static int _bs=0; if(_bs<5){_bs++;
        v2_log(Log::Probe,"V2-BLINK-SHOW: sub_di=%04X addr=%04X was=%04X\n",sub_di,_ta,g.word(_ta));} } }
}
