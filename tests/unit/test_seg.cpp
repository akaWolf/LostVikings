// The handle of a segment (src/sdl/engine/memory.h V2Seg): the original's `es:[bx]` for the reads and stores of one
// function. It must be the far walk — v2_far_get, v2_far_get16, v2_far_put, v2_far_put16 — at every offset: inside
// the segment's own bytes, at the last of them, in the control block behind the allocation, in the next allocation,
// behind the last one, and at FFFFh, where a word's high byte lies past the 64K.
#include <cstdint>
#include <cstring>
#include <memory>
#include "unit.h"
#include "engine/camera.h"
#include "engine/engine.h"
#include "engine/memory.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"

namespace {
// A world of the test's own (not the game's): its fields, its engine, its segments, every buffer filled with a
// pattern of its own so that a byte says which buffer it came from.
struct World {
    V2EngineParts parts;
    V2FarMemory* const mem = parts.mem;
    std::unique_ptr<V2GsEvac> fields{new V2GsEvac()};
    Engine eng{*parts.mem, *parts.frame, *parts.pages, *parts.video, *parts.sound};
    GameState g{*fields, eng};
    static void fill(uint8_t* p, uint32_t n, uint8_t salt) { for (uint32_t i = 0; i < n; i++) p[i] = (uint8_t)(i * 7 + (i >> 8) * 3 + salt); }
    World() {
        // the segments DOS gives the program (v2_alloc_recorded_10d9f), the sound arena left out (both mute words
        // set), the chunk buffer and the animation data behind the sprites
        g.seg_tilegfx(0x343B); g.seg_gs(0x3CF4); g.seg_tiledata(0x3EF5); g.seg_tilemap(0x4256);
        g.seg_fs(0x456A); g.seg_sprite(0x5173); g.seg_chunk(0x5874); g.seg_anim(0x832F);
        v2_far_blocks_from_words(g);
        fill(mem->tilegfx, sizeof mem->tilegfx, 0x11); fill(mem->gs, sizeof mem->gs, 0x22);
        fill(mem->gs_tiledata, sizeof mem->gs_tiledata, 0x33); fill(mem->tilemap, sizeof mem->tilemap, 0x44);
        fill(mem->fs, sizeof mem->fs, 0x55); fill(mem->sprite, sizeof mem->sprite, 0x66);
        fill(mem->chunk, sizeof mem->chunk, 0x77); fill(mem->animdata, sizeof mem->animdata, 0x88);
    }
};
// every offset of a segment: the handle's byte and word against the walk's
int reads_differ(const World& w, uint16_t seg) {
    const V2Seg s(w.g, seg);
    int bad = 0;
    for (uint32_t off = 0; off < 0x10000u; off++) {
        if (s.byte((uint16_t)off) != v2_far_get(seg, (uint16_t)off, w.g)) bad++;
        if (s.word((uint16_t)off) != v2_far_get16(seg, (uint16_t)off, w.g)) bad++;
    }
    return bad;
}
}

UNIT_TEST(seg_a_handle_reads_what_the_walk_reads_at_every_offset) {
    World w;
    CHECK_EQ(reads_differ(w, 0x343B), 0);    // the tile graphics: 8B80h bytes, then the masks' control block ...
    CHECK_EQ(reads_differ(w, 0x3CF4), 0);    // the masks: 2000h bytes
    CHECK_EQ(reads_differ(w, 0x3EF5), 0);    // the tile data
    CHECK_EQ(reads_differ(w, 0x4256), 0);    // the tile map: 3130h bytes, then the FS block's control block and the FS block
    CHECK_EQ(reads_differ(w, 0x456A), 0);    // the FS block
    CHECK_EQ(reads_differ(w, 0x5173), 0);    // the sprites
    CHECK_EQ(reads_differ(w, 0x5180), 0);    // a paragraph inside the sprite block
    CHECK_EQ(reads_differ(w, 0x5874), 0);    // the chunk buffer: longer than 64K
    CHECK_EQ(reads_differ(w, 0x7441), 0);    // a normalized pointer deep inside the chunk buffer
    CHECK_EQ(reads_differ(w, 0x832F), 0);    // the animation data: the last allocation here — behind it nothing is modelled
    CHECK_EQ(reads_differ(w, 0x4568), 0);    // the tile map block's last paragraph: sixteen bytes, then the control block
}

UNIT_TEST(seg_a_handle_keeps_its_segments_own_bytes_at_hand) {
    World w;
    const V2Seg map(w.g, 0x4256);
    CHECK(map.base == w.mem->tilemap);
    CHECK_EQ(map.own, 0x3130u);                        // the block as the original allocates it
    const V2Seg chunk(w.g, 0x5874);
    CHECK(chunk.base == w.mem->chunk);
    CHECK_EQ(chunk.own, 0x10000u);                     // 2ABAh paragraphs: the 64K of the segment lie inside
    const V2Seg inside(w.g, 0x5180);
    CHECK(inside.base == w.mem->sprite + 0xD0);
    CHECK_EQ(inside.own, 0x7000u - 0xD0u);
    const V2Seg last(w.g, 0x4568);                     // the tile map block's last paragraph
    CHECK(last.base == w.mem->tilemap + 0x3120);
    CHECK_EQ(last.own, 0x10u);                         // the control block behind it is the walk's
}

UNIT_TEST(seg_a_block_made_longer_by_a_load_is_longer_for_a_handle_made_after_it) {
    World w;
    v2_far_loading(0x4256, 0x3000, 0x6B0, w.g);        // a tile map of 36B0h bytes: the console pack's largest
    const V2Seg map(w.g, 0x4256);
    CHECK_EQ(map.own, 0x36B0u);
    CHECK_EQ(reads_differ(w, 0x4256), 0);
    CHECK_EQ(map.byte(0x3200), w.mem->tilemap[0x3200]);   // the block's own byte where the original's neighbour would stand
}

UNIT_TEST(seg_a_store_through_a_handle_is_the_walks_store) {
    World w;
    const V2Seg map(w.g, 0x4256);
    map.byte(0x0010, 0xA1);                            // inside the block
    CHECK_EQ(w.mem->tilemap[0x10], 0xA1);
    map.word(0x0020, 0xB2C3);
    CHECK_EQ(v2_far_get16(0x4256, 0x0020, w.g), 0xB2C3);
    map.word(0x312F, 0xD4E5);                          // the block's last byte and the control block's first
    CHECK_EQ(w.mem->tilemap[0x312F], 0xE5);
    CHECK_EQ(v2_far_get(0x4256, 0x3130, w.g), 0xD4);   // a stored control block keeps the byte
    CHECK(w.mem->mcb_stored[V2_DOS_FS]);
    map.byte(0x3145, 0x5F);                            // behind the control block: the FS block's sixth byte
    CHECK_EQ(w.mem->fs[5], 0x5F);
    map.word(0x3150, 0x1234);
    CHECK_EQ(ld16u(w.mem->fs + 0x10), 0x1234);
    CHECK_EQ(reads_differ(w, 0x4256), 0);
    CHECK_EQ(reads_differ(w, 0x456A), 0);
}

UNIT_TEST(seg_a_word_at_the_last_offset_has_its_high_byte_past_the_64k) {
    World w;
    const V2Seg chunk(w.g, 0x5874);                    // the chunk buffer runs on behind its first 64K
    chunk.word(0xFFFF, 0xA55A);
    CHECK_EQ(w.mem->chunk[0xFFFF], 0x5A);
    CHECK_EQ(w.mem->chunk[0x10000], 0xA5);             // not offset 0
    CHECK_EQ(chunk.word(0xFFFF), 0xA55A);
    CHECK_EQ(chunk.byte(0), w.mem->chunk[0]);
}

UNIT_TEST(seg_two_engines_segments_do_not_meet) {
    World a, b;
    const V2Seg fa(a.g, 0x456A), fb(b.g, 0x456A);
    fa.byte(0x0100, 0x01); fb.byte(0x0100, 0x02);
    CHECK_EQ(fa.byte(0x0100), 0x01);
    CHECK_EQ(fb.byte(0x0100), 0x02);
    CHECK(fa.base != fb.base);
}

UNIT_TEST(seg_a_store_into_a_segment_word_does_not_move_the_block) {
    World w;
    w.g.seg_tilemap(0x9999);                           // what a script can do to ds:2E63h
    const V2Seg map(w.g, 0x4256);
    CHECK(map.base == w.mem->tilemap);                 // the block is where DOS has put it
    CHECK_EQ(reads_differ(w, 0x4256), 0);
    const V2Seg fs(w.g, w.mem->reg_fs);                // and FS holds what the level's start has loaded into it
    w.g.seg_fs(0x9999);
    CHECK(V2Seg(w.g, w.mem->reg_fs).base == fs.base);
    CHECK(fs.base == w.mem->fs);
}

UNIT_TEST(seg_the_allocators_word_is_where_a_block_lies) {
    World w;
    v2_far_allocated(*w.mem, V2_DOS_TILEMAP, 0x9000, 0x313);
    CHECK(V2Seg(w.g, 0x9000).base == w.mem->tilemap);
    CHECK_EQ(V2Seg(w.g, 0x9000).own, 0x3130u);
    v2_far_allocated(*w.mem, V2_DOS_TILEMAP, 0, 0x313);      // no segment: not made
    CHECK_EQ(w.mem->block_bytes[V2_DOS_TILEMAP], 0u);
}

UNIT_TEST(seg_the_paragraph_before_a_block_is_its_control_block) {
    World w;
    const V2Seg before(w.g, 0x4569);                   // the paragraph behind the tile map's last
    CHECK_EQ(before.own, 0u);                          // a control block: nothing at hand, every access walks
    CHECK_EQ(before.byte(0), 0x4D);
    CHECK_EQ(before.word(3), 0x0C08);                  // the size of the block behind it
    CHECK_EQ(before.byte(16), w.mem->fs[0]);
    CHECK_EQ(reads_differ(w, 0x4569), 0);
    before.word(3, 0x1234);                            // a store into it stays
    CHECK_EQ(V2Seg(w.g, 0x4256).word(0x3133), 0x1234);
    CHECK_EQ(w.mem->block_bytes[V2_DOS_FS], 0xC080u);  // and moves no block
}

UNIT_TEST(seg_a_handle_without_a_segment_can_be_given_one) {
    World w;
    V2Seg es;                                          // as the script machine has its own, before an object's run
    CHECK_EQ(es.own, 0u);
    es = V2Seg(w.g, 0x832F);
    CHECK_EQ(es[0x1234], w.mem->animdata[0x1234]);
    CHECK_EQ(es.word(0x1234), ld16u(w.mem->animdata + 0x1234));
}

namespace {
// a level's map of cols x rows cells in the world's tile map segment: its cells' words, its size, where its data ends
void level_map(World& w, uint16_t cols, uint16_t rows) {
    for (uint32_t i = 0; i < (uint32_t)cols * rows && i * 2 < sizeof w.mem->tilemap; i++) st16(w.mem->tilemap + i * 2, (uint16_t)((i * 37) & 0x3FF));
    w.g.map_bp(cols); w.g.map_height(rows);
    w.g.decomp_di_end((uint16_t)(cols * rows * 2));
    w.g.level_flags_b(0);
    v2_far_loading(0x4256, 0, (uint32_t)cols * rows * 2, w.g);
}
}
UNIT_TEST(seg_the_render_map_of_a_level_longer_than_the_original_s_block_is_whole) {
    World w;
    level_map(w, 0x80, 0x38);                          // 1C00h cells: E000h bytes of render words, the block is C080h
    std::unique_ptr<uint8_t[]> sprites(new uint8_t[0x7000]);
    memcpy(sprites.get(), w.mem->sprite, 0x7000);
    v2_scroll_init_173c7(w.g);
    const V2Seg fs(w.g, w.mem->reg_fs);
    CHECK_EQ(w.mem->reg_fs, 0x456A);
    CHECK_EQ(w.mem->fs_loaded_end, 0xE000u);
    CHECK_EQ(fs.own, 0xE000u);
    CHECK(memcmp(sprites.get(), w.mem->sprite, 0x7000) == 0);   // nothing went into the block behind it
    // the last cell's four words: the entry of its tile in the tile data
    const uint32_t cell = 0x80u * 0x38 - 1;
    const uint8_t* const entry = w.mem->gs_tiledata + ((cell * 37) & 0x3FF) * 8;
    CHECK_EQ(fs.word(0xE000 - 0x200 - 4), ld16u(entry));
    CHECK_EQ(fs.word(0xE000 - 0x200 - 2), ld16u(entry + 2));
    CHECK_EQ(fs.word(0xE000 - 4), ld16u(entry + 4));
    CHECK_EQ(fs.word(0xE000 - 2), ld16u(entry + 6));
}

UNIT_TEST(seg_a_chunk_screen_leaves_the_render_map_s_block_as_dos_made_it) {
    World w;
    level_map(w, 0x80, 0x38);
    v2_scroll_init_173c7(w.g);
    w.g.level_flags_b(0x42);                           // a screen of chunk pictures behind a long level
    v2_scroll_init_173c7(w.g);
    const V2Seg fs(w.g, w.mem->reg_fs);
    CHECK_EQ(fs.own, 0xC080u);
    int left = 0;
    for (uint32_t a = 0; a < 0xC080u; a++) if (w.mem->fs[a]) left++;
    CHECK_EQ(left, 0);                                 // 3020h double words of 0
    CHECK_EQ(fs.byte(0xC080), 0x4D);                   // and behind them the sprites' control block
}

// The original's addresses that are no allocation's are the program's: its data segment, which is the state, and the image of
// everything else (engine/memory.h).
UNIT_TEST(seg_a_far_address_in_the_data_segment_is_the_states_byte) {
    World w;
    const uint16_t D = V2_SEG_DATA;
    w.g.map_bp(0x1234);                                // the map's width in cells
    const V2Seg ds(w.g, D);
    CHECK_EQ(ds.word(DS_MAP_BP), 0x1234);
    ds.word(DS_MAP_BP, 0x5678);                     // a store by the far address is the state's store
    CHECK_EQ(w.g.map_bp(), 0x5678);
    CHECK_EQ(v2_far_get16(D + (DS_MAP_BP >> 4), DS_MAP_BP & 15, w.g), 0x5678);   // a normalized pointer
    v2_far_put(D - 0x10, 0x100 + DS_MAP_BP, 0x9A, w.g);    // from a paragraph in front of it
    CHECK_EQ(w.g.map_bp(), 0x569A);
    w.g.seg_tilemap(0x4256);
    CHECK_EQ(reads_differ(w, D), 0);
    CHECK_EQ(reads_differ(w, D - 1), 0);               // the code's last paragraph, then the data segment
}

UNIT_TEST(seg_a_word_at_the_end_of_the_data_segment_has_its_high_byte_behind_it) {
    World w;
    v2_far_put16(V2_SEG_DATA, 0xFFFF, 0xA55A, w.g);
    CHECK_EQ(w.g.byte(0xFFFF), 0x5A);
    CHECK_EQ(w.fields->behind[0], 0xA5);
    CHECK_EQ(w.g.byte(0), 0);                          // not offset 0
    CHECK_EQ(v2_far_get16(V2_SEG_DATA, 0xFFFF, w.g), 0xA55A);
    CHECK_EQ(w.g.word(0xFFFF), 0xA55A);                // the state's own word there is the same two bytes
}

UNIT_TEST(seg_a_state_over_an_image_has_the_store_in_its_image) {
    World w;
    static uint8_t img[V2_DS_IMAGE_SIZE];
    memset(img, 0, sizeof img);
    GameState over{img, w.eng};
    V2FarCursor to(V2_SEG_DATA, 0xFFFE, true, over);   // a cursor that stores: over the segment's end to its start
    to.put(0x11); to.put(0x22); to.put(0x33);
    CHECK_EQ(img[0xFFFE], 0x11);
    CHECK_EQ(img[0xFFFF], 0x22);
    CHECK_EQ(img[0], 0x33);
    CHECK_EQ(img[0x10000], 0);
    v2_far_put16(V2_SEG_DATA, 0xFFFF, 0xBBAA, over);
    CHECK_EQ(img[0xFFFF], 0xAA);
    CHECK_EQ(img[0x10000], 0xBB);
    V2FarCursor back(V2_SEG_DATA, 0xFFFE, false, over);
    CHECK_EQ(back.get(), 0x11);
    CHECK_EQ(back.get(), 0xAA);
    CHECK_EQ(back.get(), 0x33);
}

UNIT_TEST(seg_a_far_address_outside_the_blocks_and_the_data_is_the_programs_image) {
    World w;
    uint8_t* const at = v2_exe_image + (uint32_t)V2_SEG_TEXTS * 16u + 0x123;
    const uint8_t was = *at;
    *at = 0x6B;
    CHECK_EQ(v2_far_get(V2_SEG_TEXTS, 0x123, w.g), 0x6B);
    CHECK_EQ(V2Seg(w.g, V2_SEG_TEXTS).byte(0x123), 0x6B);
    CHECK_EQ(*v2_exe_at(V2_SEG_TEXTS, 0x123), 0x6B);
    *at = was;
    // the texts' segment reaches over the code of 0D4Fh and 0E25h into the data segment
    w.g.byte(0x0010, 0x7C);
    const uint16_t off = (uint16_t)((V2_SEG_DATA - V2_SEG_BLITS) * 16u + 0x10);
    CHECK_EQ(v2_far_get(V2_SEG_BLITS, off, w.g), 0x7C);
}

UNIT_TEST(seg_the_blocks_of_an_older_image_are_where_its_words_say) {
    World w;                                           // the numbers the game gave until 2026-12-27: from 1000h on, no paragraph between two
    w.g.seg_tilegfx(0x1000); w.g.seg_gs(0x18B8); w.g.seg_tiledata(0x1AB8); w.g.seg_tilemap(0x1E18);
    w.g.seg_fs(0x212B); w.g.seg_sprite(0x2D33); w.g.seg_chunk(0x3433); w.g.seg_anim(0x5EED);
    v2_far_blocks_from_words(w.g);
    CHECK(V2Seg(w.g, 0x1E18).base == w.mem->tilemap);
    CHECK(V2Seg(w.g, 0x212B).base == w.mem->fs);
    CHECK_EQ(w.mem->reg_fs, 0x212B);
    CHECK_EQ(reads_differ(w, 0x18B8), 0);              // the masks lie over the numbers of the data segment: a block comes first
    CHECK_EQ(v2_far_get(V2_SEG_DATA, 0, w.g), w.mem->gs[(V2_SEG_DATA - 0x18B8) * 16]);
}
