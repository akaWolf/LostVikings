// world.cpp — the two worlds of test mode compared whole (verify/world.h).
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "verify/world.h"
#include "engine/ds_hash.h"
#include "engine/engine.h"
#include "engine/memory.h"
#include "engine/words.h"
#include "headless/headless_dump.h"
#include "render.h"            // myDrawInfo: the original's DAC and VGA
#include "v2_ail_interp.h"
#include "v2_callcount.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_render_funcs.h"   // v2_m2c_base, V2Video
#include "verify/judge.h"
#include "verify/meet.h"

namespace {
// What differs at one place: the lines are printed under the place's name, the first of them is the run's last word.
struct Differences {
    V2Place at;
    int n = 0;
    char first[120] = "";
    void line(const char* text) {
        if (n == 0) {
            fprintf(stderr, "V2-WORLD[f%d %s %04X]: the two worlds differ\n", g_engine.game_frame, v2_place_name(at), v2_place_offset(at));
            snprintf(first, sizeof first, "%s", text);
        }
        if (n++ < 40) fprintf(stderr, "  %s\n", text);
    }
};

// The runs of the data segment that are compared: all of it but the set of engine/ds_hash.cpp, a word at a time as
// every compare takes that set.
struct Run { uint32_t start, len; };
const std::vector<Run>& ds_runs() {
    static const std::vector<Run> runs = [] {
        std::vector<Run> r;
        for (uint32_t a = 0; a < 0x10000; a += 2) {
            if (v2_ds_hash_skip(a)) continue;
            if (!r.empty() && r.back().start + r.back().len == a) r.back().len += 2;
            else r.push_back({a, 2});
        }
        return r;
    }();
    return runs;
}
void compare_ds(Differences& d) {
    const uint8_t* orig = v2_vm_real_ds_ptr;
    const uint8_t* mine = v2_vm_shadow_ds;
    for (const Run& r : ds_runs()) {
        if (memcmp(orig + r.start, mine + r.start, r.len) == 0) continue;
        for (uint32_t a = r.start; a < r.start + r.len; a += 2) {
            const uint16_t o = ld16u(orig + a), m = ld16u(mine + a);
            if (o == m) continue;
            char text[80];
            snprintf(text, sizeof text, "ds:%04X original %04X, engine %04X", a, o, m);
            d.line(text);
        }
    }
}

// The blocks DOS gave the original (engine/memory.h, V2_DOS_*), each as long as the original has it.
const char* const BLOCKS[V2_DOS_BLOCKS] = {
    "tile graphics", "tile masks", "tile data", "tile map", "render map", "sprites", "sound", "chunk buffer", "animation data", "timbre cache",
};
void compare_blocks(Differences& d) {
    for (int b = 0; b < V2_DOS_BLOCKS; b++) {
        uint16_t seg = 0; uint32_t bytes = 0;
        const uint8_t* mine = v2_dos_block(g_game, b, &seg, &bytes);
        if (!mine) continue;                                  // not allocated: the sound off
        const uint8_t* orig = v2_m2c_base + (uint32_t)seg * 16u;
        if (memcmp(orig, mine, bytes) == 0) continue;
        for (uint32_t i = 0; i < bytes; i++) {
            if (orig[i] == mine[i]) continue;
            char text[96];
            snprintf(text, sizeof text, "%s %04X:%05X original %02X, engine %02X", BLOCKS[b], seg, i, orig[i], mine[i]);
            d.line(text);
        }
    }
}

// The DAC: what the original's OUTs to 3C8h/3C9h have left (render.h drawPalette, eight bits a colour) and the engine's
// (six bits, as the DAC has them).
void compare_dac(Differences& d) {
    if (!myDrawInfo) return;
    for (int i = 0; i < 256; i++) {
        const SDL_Color& o = myDrawInfo->drawPalette[i];
        const uint8_t* m = g_engine.video.dac + i * 3;
        if (o.r == (uint8_t)(m[0] << 2) && o.g == (uint8_t)(m[1] << 2) && o.b == (uint8_t)(m[2] << 2)) continue;
        char text[80];
        snprintf(text, sizeof text, "colour %02X original %02X%02X%02X, engine %02X%02X%02X", i, o.r >> 2, o.g >> 2, o.b >> 2, m[0], m[1], m[2]);
        d.line(text);
    }
}

// The VGA: its 256 KB — four planes of 64K: the pages, the status band and what lies between them — and the start the CRT
// controller shows from, as the last flip has set it. (Both buffers: the byte's address * 4 + the plane.)
void compare_vga(Differences& d) {
    if (!myDrawInfo) return;
    const uint8_t* orig = myDrawInfo->drawBuffer;
    const uint8_t* mine = g_engine.video.vga;
    static_assert(sizeof myDrawInfo->drawBuffer == sizeof g_engine.video.vga, "one VGA");
    char text[80];
    if (memcmp(orig, mine, sizeof g_engine.video.vga) != 0)
        for (uint32_t i = 0; i < sizeof g_engine.video.vga; i++) {
            if (orig[i] == mine[i]) continue;
            snprintf(text, sizeof text, "VGA %04X plane %u original %02X, engine %02X", i >> 2, i & 3, orig[i], mine[i]);
            d.line(text);
        }
    if (v2_orig_crtc_start() != g_engine.video.crtc) {
        snprintf(text, sizeof text, "the CRT controller's start original %04X, engine %04X", v2_orig_crtc_start(), g_engine.video.crtc);
        d.line(text);
    }
}

// How often each counted procedure was called since the first place (v2_callcount.h): a call that leaves nothing in the
// memory — a picture, a retrace waited for — is seen here alone.
void compare_calls(Differences& d) {
    static uint32_t base_orig[CC_COUNT], base_mine[CC_COUNT];
    static bool based = false;
    if (!based) {
        based = true;
        memcpy(base_orig, v2_cc_orig, sizeof base_orig);
        memcpy(base_mine, v2_cc_v2, sizeof base_mine);
        return;
    }
    v2_judge_add(V2_JS_CALLS);
    for (int id = 0; id < CC_COUNT; id++) {
        const uint32_t o = v2_cc_orig[id] - base_orig[id], m = v2_cc_v2[id] - base_mine[id];
        if (o == m) continue;
        char text[80];
        snprintf(text, sizeof text, "calls of sub_%s original %u, engine %u", v2_cc_name(id), o, m);
        d.line(text);
    }
}
}  // namespace

void v2_verify_world(V2Place at) {
    if (!v2_vm_real_ds_ptr || !v2_m2c_base) return;
    Differences d{at};
    v2_ail_interp_lock();                                     // the driver's work in its own block and its own words
    compare_ds(d);
    compare_blocks(d);
    v2_ail_interp_unlock();
    compare_dac(d);
    compare_vga(d);
    compare_calls(d);
    v2_judge_add(V2_JS_WORLD);
    if (d.n == 0) return;
    if (d.n > 40) fprintf(stderr, "  ... %d differences\n", d.n);
#ifdef HEADLESS
    char text[200];
    snprintf(text, sizeof text, "%s: %s (%d differences)", v2_place_name(at), d.first, d.n);
    headless_dump_divergence("world", g_engine.game_frame, text);
#endif
}

// Around the end of every allocation the original made — its last 32 bytes, the control block DOS put behind it, the
// first 32 bytes of the next allocation — the byte the engine finds at a far address must be the original's at that
// address: the order of the allocations, their sizes and the control blocks between them are what the walk models.
// Behind the last allocation lies free memory: only its own last bytes are compared.
void v2_verify_far_seams() {
    if (!v2_m2c_base) return;
    int diffs = 0;
    for (int b = 0; b < V2_DOS_BLOCKS; b++) {
        uint16_t seg = 0; uint32_t bytes = 0;
        if (!v2_dos_block(g_game, b, &seg, &bytes)) continue;
        const uint16_t paragraphs = (uint16_t)(bytes >> 4);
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
        headless_dump_divergence("far-seam", g_engine.game_frame, buf);
#endif
    }
}
