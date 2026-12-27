// probes_camera.cpp — the probes taken out of the camera and scroll functions (engine/camera.cpp): the LVX trace of
// the scroll limits (V2_LVX_TRACE) and the level's FS build of sub_173c7.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "debug/probes.h"
#include "app/log.h"
#include "app/lvx.h"
#include "debug/vars.h"
#include "engine/camera.h"
#include "engine/engine.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_lvx.h"
#include "v2_render_funcs.h"

// sub_113b0: the scroll limits are set (and pinned on a camera-locked LVX slot).
void v2_probe_lvx_scroll_limits(GameState& g, uint16_t fl, const V2LvxEntry* lx, uint16_t width, uint16_t height) {
    if (dbg::is_set("V2_LVX_TRACE"))
        v2_log(Log::Probe, "LVX-TRACE scroll_limits: level=%u (level_load=%u) flags=%04X pin %u,%u map %ux%u view %d -> limits %u,%u\n",
                g.level(), g.level_load(), fl, lx ? lx->pin_x : 0, lx ? lx->pin_y : 0,
                width, height, g.eng.view_w, g.scroll_limit_x(), g.scroll_limit_y());
}

// sub_173c7 on a tile level: the map width is read.
void v2_probe_173c7_dims(GameState& g, uint16_t cols) {
    v2_log_out(Log::Probe, "V2-173C7: cols=%d rows=%d bp=%d flag=%02X\n", cols, g.map_height(), cols*4, g.level_flags_b());
}

// sub_173c7: the GS words are about to be copied behind the tile map.
void v2_probe_173c7_gscopy(uint16_t di_dest) {
    v2_log(Log::Probe, "V2-173C7-GSCOPY: di_dest=%04X (0x78 words → %04X..%04X)\n",
            di_dest, di_dest, di_dest + 0x78*2);
}
