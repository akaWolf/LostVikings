// The fields of the two tile words (src/sdl/engine/tile_words.h) over every 16-bit value, against the original's
// instructions for them written out: sub_141B3 (and ax, 3FFh), sub_141A7 (and ax, FC00h / xchg ah, al / shr ax, 2),
// sub_13FC2 (the tile's number times 8), sub_1689E and sub_1C8F1 (si & 30h, si & FFC0h, that shifted right by 3; the tests
// of bits 0, 1 and 3).
#include <cstdint>
#include "unit.h"
#include "engine/tile_words.h"
#include "engine/x86.h"

static_assert(sizeof(MapCell) == 2 && sizeof(RenderWord) == 2, "a view is the word");
static_assert((MapCell::TILE ^ MapCell::CLASS) == 0xFFFF, "a map cell is its tile and its class, nothing else");
static_assert(MapCell{0x0400}.cls() == 1 && MapCell{0x0400}.tile() == 0, "the cell right of the map (sub_141BA)");
static_assert(MapCell{0xC3FF}.cls() == MapCell::SLOPE, "the first slope");

UNIT_TEST(tile_words_map_cell_is_what_the_original_takes) {
    int wrong = 0;
    for (uint32_t v = 0; v < 0x10000; v++) {
        const MapCell c{(uint16_t)v};
        const uint16_t cls = (uint16_t)(xchg_bytes((uint16_t)(v & 0xFC00)) >> 2);   // 41AA..41AF
        const uint16_t tile = (uint16_t)(v & 0x03FF);                               // 41B6
        if (c.cls() != cls || c.tile() != tile || c.tile_data() != (uint16_t)(tile * 8)) wrong++;
        if (((c.cls() << 10) | c.tile()) != (int)v) wrong++;                         // the two fields are the whole word
    }
    CHECK_EQ(wrong, 0);
}

UNIT_TEST(tile_words_render_word_is_what_the_original_takes) {
    int wrong = 0;
    for (uint32_t v = 0; v < 0x10000; v++) {
        const RenderWord r{(uint16_t)v};
        if (r.image() != (v & 0xFFC0) || r.mask() != (v & 0xFFC0) >> 3) wrong++;
        if (r.hflip() != ((v & 0x30) == 0x10 || (v & 0x30) == 0x30)) wrong++;        // loc_169DE, loc_16C60
        if (r.vflip() != ((v & 0x30) == 0x20 || (v & 0x30) == 0x30)) wrong++;        // loc_16B3F, loc_16C60
        if (r.front() != ((v & 8) != 0) || r.marked() != ((v & 1) != 0) || r.bg_marked() != ((v & 2) != 0)) wrong++;
    }
    CHECK_EQ(wrong, 0);
}
