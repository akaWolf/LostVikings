// picture.cpp — what a flip shows, and the bytes a sprite is painted from (verify/picture.h).
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "verify/picture.h"
#include "engine/engine.h"
#include "headless/headless_dump.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_render_funcs.h"
#include "verify/judge.h"

void v2_verify_picture(const GameState& g, const uint8_t* page, const uint8_t* composed) {
    constexpr int W = 320, H = 176;
    if (g.byte(DS_LEVEL_FLAGS) & LEVELF_NO_MAP) return;
    v2_judge_fault("picture", const_cast<uint8_t*>(composed));   // V2_JUDGE_FAULT (tests/judge_alive.sh)
    v2_judge_add(V2_JS_PICTURE);
    if (memcmp(page, composed, W * H) == 0) return;
    // The differing pixels by the pair of colours (page:composition): the commonest pairs name the kind of difference —
    // a tile against black, a sprite against a tile.
    struct { uint8_t page, composed; int n; } pairs[6] = {};
    int kinds = 0, others = 0, n = 0, x0 = W, x1 = -1, y0 = H, y1 = -1;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            const uint8_t p = page[y * W + x], c = composed[y * W + x];
            if (p == c) continue;
            n++;
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
            int k = 0;
            while (k < kinds && !(pairs[k].page == p && pairs[k].composed == c)) k++;
            if (k == 6) { others++; continue; }
            if (k == kinds) { pairs[k] = {p, c, 0}; kinds++; }
            pairs[k].n++;
        }
    static int reports = 0;
    if (reports++ < 200) {
        fprintf(stderr, "V2-PICTURE[f%d]: %d pixels of the composition differ from the page, in %d..%d x %d..%d, level %04X; page:composed", g.eng.game_frame, n,
                x0, x1, y0, y1, g.level());
        for (int k = 0; k < kinds; k++) fprintf(stderr, " %02X:%02X=%d", pairs[k].page, pairs[k].composed, pairs[k].n);
        if (others) fprintf(stderr, " and %d more", others);
        fprintf(stderr, "\n");
    }
#ifdef HEADLESS
    char text[120];
    snprintf(text, sizeof text, "%d pixels in %d..%d x %d..%d", n, x0, x1, y0, y1);
    headless_dump_divergence("picture", g.eng.game_frame, text);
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
