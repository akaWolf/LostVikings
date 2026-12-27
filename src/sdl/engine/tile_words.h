// engine/tile_words.h — the two words the tile code takes apart, their fields by name.
//
// MapCell: a cell of the level's map (the segment at ds:2E63h), 16 x 16 pixels.
//
//   bits 0-9     tile()        the tile's number; its four render words are the 8 bytes at tile_data() of the tile
//                              data (the segment at ds:2E5Dh, and its copy behind the map) — sub_141B3, sub_173C7,
//                              sub_13FC2
//   bits 10-15   cls()         what the cell is to a body (sub_141A7). The scans compare it with lists of the DS;
//                              from SLOPE on it is a slope, its low four bits the profile (sub_16390)
//
// RenderWord: a cell of the render map (the segment at ds:2E69h, the original's fs), 8 x 8 pixels: a word of the tile
// data, with two marks the drawing passes keep in it.
//
//   bits 6-15    image()       the offset of the picture's 64 bytes in the tile graphics (ds:2E5Fh); mask() is the
//                              offset of its 8 bytes in the mask table (ds:2E61h)
//   bit 5        vflip()       sub_1689E loc_16B3F, sub_1C8F1 loc_1CB87
//   bit 4        hflip()       sub_1689E loc_169DE, sub_1C8F1 loc_1CA91
//   bit 3        front()       the tile stands before the sprites: a marked cell is painted again over them, through
//                              its mask (sub_1C8F1)
//   bit 1        BG_MARK       the background page has yet to take the cell: set with the other mark for a sprite's
//                              rectangle (sub_1CD7D), cleared where the cell is restored from that page (sub_1DE05);
//                              after the pages' rotation the cells that carry it are copied into the page that became
//                              the background (sub_1DF6A)
//   bit 0        MARK          the cell is drawn anew in this frame: sub_1DE05 restores it on the draw page, a sprite
//                              over it is drawn again (sub_1CDEF), sub_1C8F1 paints its front tile and clears the
//                              mark. The changed tiles of the map (sub_13FC2) and the glyphs (sub_1E0C7) set it alone
//
// They are views of a word that lies in the images as the original keeps it: nothing here reads or stores one.

#ifndef V2_ENGINE_TILE_WORDS_H
#define V2_ENGINE_TILE_WORDS_H

#include <cstdint>

// Inlined in every build, the -O0 ones too (the painters ask per cell), and stepped over by a debugger.
#define V2_TILE_FIELD [[gnu::always_inline, gnu::artificial]] inline constexpr

struct MapCell {
    uint16_t w;
    static constexpr uint16_t TILE = 0x03FF, CLASS = 0xFC00;   // the fields in place
    static constexpr uint16_t SLOPE = 0x30;                    // the first of the slopes' classes
    V2_TILE_FIELD uint16_t tile() const { return w & TILE; }
    V2_TILE_FIELD uint16_t tile_data() const { return (uint16_t)(tile() << 3); }
    V2_TILE_FIELD uint16_t cls() const { return (uint16_t)(w >> 10); }
};

struct RenderWord {
    uint16_t w;
    static constexpr uint16_t MARK = 0x0001, BG_MARK = 0x0002, FRONT = 0x0008, HFLIP = 0x0010, VFLIP = 0x0020, IMAGE = 0xFFC0;
    V2_TILE_FIELD uint16_t image() const { return w & IMAGE; }
    V2_TILE_FIELD uint16_t mask() const { return (uint16_t)(image() >> 3); }
    V2_TILE_FIELD bool hflip() const { return (w & HFLIP) != 0; }
    V2_TILE_FIELD bool vflip() const { return (w & VFLIP) != 0; }
    V2_TILE_FIELD bool front() const { return (w & FRONT) != 0; }
    V2_TILE_FIELD bool marked() const { return (w & MARK) != 0; }
    V2_TILE_FIELD bool bg_marked() const { return (w & BG_MARK) != 0; }
};

#undef V2_TILE_FIELD

#endif
