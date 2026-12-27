// probes_text.cpp — the probes taken out of the text and command-queue functions (engine/text.cpp): the one-off
// traces of closed investigations — a glyph landing in 8200h..82FFh, the text pointer lookups, the clears of the
// glyph list, the command loop's queue pointers of both sides. They print in every run, as they did.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "debug/probes.h"
#include "app/log.h"
#include "engine/engine.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_render_funcs.h"   // v2_m2c_base, v2_current_ds_val

// sub_1241e: the glyph byte is stored.
void v2_probe_glyph_put(uint16_t addr, uint8_t ch, uint16_t si_col, uint16_t di_row, uint16_t row_off) {
    if (addr >= 0x8200 && addr <= 0x82FF) {
        // the engine's game_frame: engine/engine.h
        v2_log(Log::Probe, "V2-1241E-WRITE[f%d]: addr=%04X val=%02X si_col=%04X di_row=%04X row_off=%04X\n",
                g_engine.game_frame, addr, (uint8_t)ch, si_col, di_row, row_off);
    }
}

// sub_12515: word_2850A is written.
void v2_probe_text_lookup(uint16_t ax, uint16_t si, uint16_t text_off) {
    { 
      v2_log(Log::Probe, "V2-2850A-HELPER[f%d]: ax_in=%04X seg001_off=%04X text_off=%04X\n",
              g_engine.game_frame, ax, si, text_off); }
}

// sub_12816 at its entry, before the dirty flag is cleared.
void v2_probe_glyph_list_clear(GameState& g) {
    // the engine's game_frame: engine/engine.h
    v2_log(Log::Probe, "V2-DLG-CLR[f%d]: sub_12816 lvl=%04X 956B_before=%02X\n",
        g.eng.game_frame, g.level(), g.glyph_dirty_b());
}

// sub_1086f: a command is about to be dispatched.
void v2_probe_cmd_loop(GameState& g, uint16_t bx_read, uint16_t bx_write, uint16_t cmd_type) {
    v2_log(Log::Probe, "V2-1086f[lv=%04X]: rd=%04X wr=%04X cmd=%d\n", g.level(), bx_read, bx_write, cmd_type);
}
