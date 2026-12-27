// The typed state carrier (src/sdl/v2_gamestate.h): every word of the original's DS is a member, an accessor stores
// into the member and into the bound 64 KB image, and the two can be set side by side (v2_gs_evac_diff: the words
// and bytes of the carrier that differ from the image).
#include <cstdint>
#include <cstring>
#include "unit.h"
#include "engine/words.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_obj_view.h"

namespace {
// A DS image of the tests' own with the carrier bound to it: the segment and the bytes behind it, which a word at
// FFFFh reaches.
uint8_t g_img[V2_DS_IMAGE_SIZE];
struct World {
    uint8_t* const img = g_img;
    World() {
        for (uint32_t a = 0; a < sizeof g_img; a++) g_img[a] = (uint8_t)(a * 7 + (a >> 8));
        v2_gs_evac_set_canonical(g_img);
    }
    ~World() { v2_gs_evac_set_canonical(nullptr); }
    int differ() const { return v2_gs_evac_diff(g_img, 0); }
};
}

UNIT_TEST(state_a_bound_image_fills_the_members) {
    World w;
    CHECK_EQ(w.differ(), 0);
    CHECK_EQ(v2gs(w.img).level(), ld16u(w.img + DS_LEVEL));
    CHECK_EQ(v2gs(w.img).pal_shade_r_b(), w.img[DS_PAL_SHADE_R]);
    CHECK_EQ(v2gs(w.img).hud_status(2), ld16u(w.img + DS_HUD_STATUS + 4));
    CHECK_EQ(v2gs(w.img).obj_world_x(19), ld16u(w.img + OBJ_WORLD_X + 38));
    CHECK_EQ(v2gs(w.img).pal_src_bat(767), w.img[DS_PAL_SRC + 767]);
}

UNIT_TEST(state_a_store_goes_into_the_member_and_the_image) {
    World w;
    v2gs(w.img).level(0x1234);
    CHECK_EQ(ld16u(w.img + DS_LEVEL), 0x1234);
    CHECK_EQ(v2gs(w.img).level(), 0x1234);
    v2gs(w.img).pal_shade_r_b(0x5A);
    CHECK_EQ(w.img[DS_PAL_SHADE_R], 0x5A);
    v2gs(w.img).hud_status(1, 0xBEEF);
    CHECK_EQ(ld16u(w.img + DS_HUD_STATUS + 2), 0xBEEF);
    v2gs(w.img).obj_world_x(7, 0x0102);
    CHECK_EQ(ld16u(w.img + OBJ_WORLD_X + 14), 0x0102);
    v2gs(w.img).pal_out_bset(5, 0x3F);
    CHECK_EQ(w.img[DS_PAL_OUT + 5], 0x3F);
    CHECK_EQ(w.differ(), 0);
}

UNIT_TEST(state_a_store_into_the_image_alone_is_found) {
    World w;
    w.img[DS_LEVEL] ^= 0x01;
    CHECK_EQ(w.differ(), 1);
    w.img[DS_LEVEL] ^= 0x01;
    CHECK_EQ(w.differ(), 0);
}

UNIT_TEST(state_a_word_at_a_computed_address_reaches_the_members_of_its_bytes) {
    World w;
    ObjMem{w.img, 0x1234}.w16(0x0100, 0xBEEF);                   // [1334h], whatever fields lie there
    CHECK_EQ(ld16u(w.img + 0x1334), 0xBEEF);
    v2gs(w.img).level_at((uint16_t)(0x0303 - DS_LEVEL), 0x8001); // the word at 0303h: the music's mute word's high byte, the effects' low
    CHECK_EQ(ld16u(w.img + 0x0303), 0x8001);
    CHECK_EQ(v2gs(w.img).music_mute() >> 8, 0x01);
    CHECK_EQ(v2gs(w.img).sfx_mute() & 0xFF, 0x80);
    CHECK_EQ(w.differ(), 0);
}

UNIT_TEST(state_a_word_at_FFFFh_keeps_its_high_byte_out_of_the_segment) {
    World w;
    const uint8_t first = w.img[0];
    const ObjMem last{w.img, 0xFF00};    // the object whose column FFh is the segment's last byte
    last.w16(0x00FF, 0xA55A);
    CHECK_EQ(w.img[0xFFFF], 0x5A);
    CHECK_EQ(w.img[0x10000], 0xA5);      // behind the segment: the image's byte there
    CHECK_EQ(g_gs_evac.behind[0], 0xA5); //   and the carrier's
    CHECK_EQ(w.img[0], first);           // the store does not wrap
    CHECK_EQ(w.differ(), 0);             // and its mirror does not either
    CHECK_EQ(last.u16(0x00FF), 0xA55A);  // read back: the high byte from behind the segment
    w.img[0x10000] ^= 0xFF;              // the image's byte alone changed: found, and the read is the carrier's
    CHECK_EQ(w.differ(), 1);
    CHECK_EQ(last.u16(0x00FF), 0xA55A);
    w.img[0x10000] ^= 0xFF;
    CHECK_EQ(w.differ(), 0);
}

UNIT_TEST(state_the_bytes_behind_the_segment_are_the_states_own) {
    World w;
    GameState g{w.img};
    for (uint32_t i = 0; i < V2_DS_BEHIND; i++) CHECK_EQ(g_gs_evac.behind[i], w.img[0x10000 + i]);   // a bound image fills them too
    CHECK(w.img[0x10001] != 0);                        // (the tests' image has no zeros there)
    g.word(0xFFFF, 0x7711);
    CHECK_EQ(g.word(0xFFFF), 0x7711);
    g.behind_clear();                                  // zeros: the carrier's bytes and the image's
    for (uint32_t i = 0; i < V2_DS_BEHIND; i++) { CHECK_EQ(g_gs_evac.behind[i], 0); CHECK_EQ(w.img[0x10000 + i], 0); }
    CHECK_EQ(g.word(0xFFFF), 0x0011);                  // the word there: its low byte is the segment's and stays
    CHECK_EQ(w.differ(), 0);
}

UNIT_TEST(state_a_copy_of_a_state_is_its_segment_and_the_bytes_behind_it) {
    World w;
    GameState g{w.img};
    static uint8_t other[V2_DS_IMAGE_SIZE];
    GameState o{other};                                // an image alone: no carrier
    g.word(0xFFFF, 0x4321);
    o.copy_of(g);
    CHECK(memcmp(other, w.img, V2_DS_IMAGE_SIZE) == 0);
    CHECK_EQ(o.word(0xFFFF), 0x4321);                  // read from the image: the byte behind its segment
    CHECK_EQ(o.level(), g.level());
    o.level(0x0031); o.word(0xFFFF, 0x8765);           // the copy's stores stay in the copy
    CHECK_EQ(g.word(0xFFFF), 0x4321);
    CHECK_EQ(w.differ(), 0);
    g.copy_of(o);                                      // and back, into the carried state: its members follow
    CHECK_EQ(g.level(), 0x0031);
    CHECK_EQ(g.word(0xFFFF), 0x8765);
    CHECK_EQ(g_gs_evac.behind[0], 0x87);
    CHECK_EQ(w.differ(), 0);
}

UNIT_TEST(state_an_index_past_its_field_is_the_word_at_that_address) {
    World w;
    // three words of health; the sixth is the word ten bytes on, another field's
    const uint16_t a = (uint16_t)(DS_HUD_STATUS + 10);
    CHECK_EQ(v2gs(w.img).hud_status(5), ld16u(w.img + a));
    v2gs(w.img).hud_status(5, 0xC0DE);
    CHECK_EQ(ld16u(w.img + a), 0xC0DE);
    CHECK_EQ(w.differ(), 0);
    // a column of twenty objects; the twenty-sixth word
    const uint16_t c = (uint16_t)(OBJ_WORLD_X + 50);
    CHECK_EQ(v2gs(w.img).obj_world_x(25), ld16u(w.img + c));
    v2gs(w.img).obj_world_x(25, 0x7E57);
    CHECK_EQ(ld16u(w.img + c), 0x7E57);
    CHECK_EQ(w.differ(), 0);
    // 768 bytes of palette; the 801st is the output palette's, 32 bytes in
    CHECK_EQ(v2gs(w.img).pal_src_bat(800), w.img[DS_PAL_SRC + 800]);
    v2gs(w.img).pal_src_bset(800, 0x2A);
    CHECK_EQ(w.img[DS_PAL_OUT + 32], 0x2A);
    CHECK_EQ(v2gs(w.img).pal_out_bat(32), 0x2A);
    CHECK_EQ(w.differ(), 0);
}

UNIT_TEST(state_an_index_that_leaves_the_segment_wraps_to_its_start) {
    World w;
    // the address is 16 bits wide: the output palette starts at 8202h, its byte 7E00h on is the DS's 0002h
    CHECK_EQ(v2gs(w.img).pal_out_bat(0x7E00), w.img[0x0002]);
    v2gs(w.img).pal_out_bset(0x7E00, 0x11);
    CHECK_EQ(w.img[0x0002], 0x11);
    // a word column: 173Dh + 2 * 7462h = 10001h, the word at 0001h
    CHECK_EQ(v2gs(w.img).obj_world_x(0x7462), ld16u(w.img + 0x0001));
    v2gs(w.img).obj_world_x(0x7462, 0x1357);
    CHECK_EQ(ld16u(w.img + 0x0001), 0x1357);
    CHECK_EQ(w.differ(), 0);
}

UNIT_TEST(state_a_byte_and_a_word_at_a_computed_address) {
    World w;
    GameState g{w.img};
    CHECK_EQ(g.byte(DS_BYTE_SAVE_0), w.img[DS_BYTE_SAVE_0]);
    g.byte(DS_BYTE_SAVE_0, 0x77);
    CHECK_EQ(w.img[DS_BYTE_SAVE_0], 0x77);
    CHECK_EQ(g.byte_save_0_b(), 0x77);                 // the field that owns the byte has it
    CHECK_EQ(g.word(DS_LEVEL), ld16u(w.img + DS_LEVEL));
    g.word(DS_LEVEL, 0x0BAD);
    CHECK_EQ(g.level(), 0x0BAD);
    uint8_t held[72];
    const uint8_t* cell = g.bytes(0x687D, 72, held);   // a run to read in place: the bytes of the member that owns them
    CHECK(cell != held);                               // (a glyph's cell lies in one field)
    CHECK_EQ(cell[0], w.img[0x687D]);
    CHECK_EQ(cell[71], w.img[0x687D + 71]);
    const uint8_t* across = g.bytes(OBJ_WORLD_X, 4, held);   // two objects' words of one column: the carrier keeps an object's columns together, the run is gathered
    CHECK(across == held);
    CHECK_EQ(held[0], w.img[OBJ_WORLD_X]);
    CHECK_EQ(held[3], w.img[OBJ_WORLD_X + 3]);
    const uint8_t* wrapped = g.bytes(0xFFFE, 4, held);                      // and one that leaves the segment, at 16-bit addresses
    CHECK(wrapped == held);
    CHECK_EQ(held[1], w.img[0xFFFF]);
    CHECK_EQ(held[2], w.img[0x0000]);
    g.word(0xFFFF, 0x1122);                            // the low byte in the segment, the high one behind it
    CHECK_EQ(w.img[0xFFFF], 0x22);
    CHECK_EQ(w.img[0x10000], 0x11);
    CHECK_EQ(g.word(0xFFFF), 0x1122);
    CHECK_EQ(w.differ(), 0);
}

UNIT_TEST(state_a_state_of_its_own_fields_is_read_and_stored_like_one_of_an_image) {
    static V2GsEvac fields;                            // a carrier of the test's own: no image, bound to nothing
    memset(&fields, 0, sizeof fields);
    GameState g{fields};
    CHECK(g.ds == nullptr);
    g.level(0x1234);                                   // by a name
    CHECK_EQ(g.level(), 0x1234);
    CHECK_EQ(g.word(DS_LEVEL), 0x1234);                // and at its address
    CHECK_EQ(g.byte(DS_LEVEL), 0x34);
    g.word(DS_LEVEL, 0x0BAD);                          // at an address: the field that owns the bytes has them
    CHECK_EQ(g.level(), 0x0BAD);
    g.pal_shade_r_b(0x5A);
    CHECK_EQ(g.byte(DS_PAL_SHADE_R), 0x5A);
    g.hud_status(1, 0xBEEF);
    CHECK_EQ(g.word((uint16_t)(DS_HUD_STATUS + 2)), 0xBEEF);
    g.hud_status(5, 0xC0DE);                           // an index past its field: the word at that address
    CHECK_EQ(g.word((uint16_t)(DS_HUD_STATUS + 10)), 0xC0DE);
    g.obj_world_x(0x7462, 0x1357);                     // one that leaves the segment: 173Dh + 2 * 7462h = 10001h, the word at 0001h
    CHECK_EQ(g.word(0x0001), 0x1357);
    g.obj_at(0x0006).world_x(0x0102);                  // an object's column
    CHECK_EQ(g.obj_world_x(3), 0x0102);
    g.word(0xFFFF, 0xA55A);                            // the low byte in the segment, the high one behind it
    CHECK_EQ(g.byte(0xFFFF), 0x5A);
    CHECK_EQ(fields.behind[0], 0xA5);
    CHECK_EQ(g.word(0xFFFF), 0xA55A);
    CHECK_EQ(g.byte(0x0000), 0x00);                    // the store does not wrap
    g.fill(DS_GLYPH_BUF, 0x1B8 * 2, 0x11);
    CHECK_EQ(g.byte(DS_GLYPH_BUF), 0x11);
    CHECK_EQ(g.byte((uint16_t)(DS_GLYPH_BUF + 0x1B8 * 2 - 1)), 0x11);
    static const uint8_t entry[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    g.store(DS_CHUNK_HDR, entry, 8);
    uint8_t held[8];
    CHECK(memcmp(g.bytes(DS_CHUNK_HDR, 8, held), entry, 8) == 0);
    g.behind_clear();
    CHECK_EQ(g.word(0xFFFF), 0x005A);
}

UNIT_TEST(state_a_copy_goes_between_a_state_of_fields_and_a_state_of_an_image) {
    World w;                                           // an image with the game's carrier bound to it
    GameState g{w.img};
    g.word(0xFFFF, 0x4321);
    static V2GsEvac fields;
    GameState o{fields};                               // its own fields, no image
    o.copy_of(g);                                      // fields from fields
    CHECK_EQ(o.level(), g.level());
    CHECK_EQ(o.word(0xFFFF), 0x4321);
    CHECK_EQ(o.pal_src_bat(767), w.img[DS_PAL_SRC + 767]);
    o.level(0x0031);                                   // the copy's stores stay in the copy
    CHECK(g.level() != 0x0031);
    CHECK_EQ(w.differ(), 0);
    static uint8_t other[V2_DS_IMAGE_SIZE];
    GameState i{other};                                // an image alone
    i.copy_of(o);                                      // an image from fields: every byte from the member that owns it
    CHECK_EQ(ld16u(other + DS_LEVEL), 0x0031);
    CHECK_EQ(other[0xFFFF], 0x21);
    CHECK_EQ(other[0x10000], 0x43);
    st16(other + DS_LEVEL, 0x0032);
    o.copy_of(i);                                      // fields from an image alone
    CHECK_EQ(o.level(), 0x0032);
    g.copy_of(o);                                      // and into the bound state: its fields and its image
    CHECK_EQ(g.level(), 0x0032);
    CHECK_EQ(ld16u(w.img + DS_LEVEL), 0x0032);
    CHECK_EQ(w.differ(), 0);
}

UNIT_TEST(state_a_game_state_is_the_view_of_its_image) {
    World w;
    GameState g{w.img};
    g.level_load(0x27);
    CHECK_EQ(v2gs(w.img).level_load(), 0x27);
    CHECK_EQ(ld16u(w.img + DS_LEVEL_LOAD), 0x27);
    v2gs(w.img).active_viking(2);
    CHECK_EQ(g.active_viking(), 2);
    CHECK(g.ds == w.img);
    CHECK_EQ(w.differ(), 0);
}

UNIT_TEST(state_a_run_of_bytes_filled_or_stored_reaches_the_members_under_it) {
    World w;
    GameState g{w.img};
    // the glyph cells, 1B8h words: the REP STOSW of zero that clears them
    const uint8_t before = w.img[DS_GLYPH_BUF - 1], after = w.img[DS_GLYPH_BUF + 0x1B8 * 2];
    g.fill(DS_GLYPH_BUF, 0x1B8 * 2, 0);
    uint32_t left = 0;
    for (uint32_t i = 0; i < 0x1B8 * 2; i++) left += w.img[DS_GLYPH_BUF + i] != 0;
    CHECK_EQ(left, 0u);
    CHECK_EQ(w.img[DS_GLYPH_BUF - 1], before);         // the run and nothing beside it
    CHECK_EQ(w.img[DS_GLYPH_BUF + 0x1B8 * 2], after);
    CHECK_EQ(w.differ(), 0);
    // eight bytes of a file read: the chunk table's entry at ds:2BB4h
    static const uint8_t entry[8] = { 0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE };
    g.store(DS_CHUNK_HDR, entry, 8);
    CHECK_EQ(memcmp(w.img + DS_CHUNK_HDR, entry, 8), 0);
    CHECK_EQ(g.word(DS_CHUNK_HDR), 0x3210);
    CHECK_EQ(w.differ(), 0);
    // a short read stores what came, the rest stays
    static const uint8_t part[3] = { 0x01, 0x02, 0x03 };
    g.store(DS_CHUNK_HDR, part, 3);
    CHECK_EQ(w.img[DS_CHUNK_HDR + 2], 0x03);
    CHECK_EQ(w.img[DS_CHUNK_HDR + 3], 0x76);
    CHECK_EQ(w.differ(), 0);
}

UNIT_TEST(state_an_object_s_columns_of_a_game_state) {
    World w;
    GameState g{w.img};
    const ObjMem of_state = g.obj_at(6), of_image{w.img, 6};   // the fourth object, as [si + ...] with si = 6
    of_state.world_x(0x0155);
    CHECK_EQ(g.obj_world_x(3), 0x0155);
    CHECK_EQ(of_state.world_x(), 0x0155);
    CHECK_EQ(of_state.u16(OBJ_WORLD_X), 0x0155);       // the column by its address
    CHECK_EQ(of_image.world_x(), 0x0155);              // the same view by the image's pointer
    of_state.spr_dirty_lob(2);                         // a column's byte: [si + 114Dh]
    CHECK_EQ(w.img[OBJ_DIRTY_MODE + 6], 2);
    CHECK_EQ(of_image.spr_dirty_lob(), 2);
    of_state.spr_dirty_hib(3);                         // and the byte behind it, [si + 114Eh]: the count of pending redraws
    CHECK_EQ(w.img[OBJ_DIRTY_CNT + 6], 3);
    CHECK_EQ(of_state.spr_dirty(), 0x0302);
    of_state.frac_x_lob(0x7F);                         // the low byte of a sub-pixel accumulator
    CHECK_EQ(w.img[OBJ_FRAC_X + 6], 0x7F);
    CHECK_EQ((uint8_t)of_state.frac_x(), 0x7F);
    const ObjMem at_the_end = g.obj_at(0xF000);        // a slot that carries the column past FFFFh: the address wraps
    at_the_end.spr_dirty_lob(0x5C);
    CHECK_EQ(w.img[(uint16_t)(0xF000 + OBJ_DIRTY_MODE)], 0x5C);
    CHECK_EQ(at_the_end.sub_slot(), ld16u(w.img + (uint16_t)(0xF000 + OBJ_SUB_SLOT)));
    CHECK_EQ(w.differ(), 0);
}

UNIT_TEST(state_an_object_s_columns_read_only) {
    World w;
    GameState g{w.img};
    g.obj_at(6).world_x(0x0155);
    g.obj_at(6).spr_dirty_lob(2);
    const GameState& shown = g;                        // a state that is only read: a render pass's
    const ObjView seen = shown.obj_at(6);
    CHECK_EQ(seen.u16(OBJ_WORLD_X), 0x0155);
    CHECK_EQ(seen.world_x(), 0x0155);                  // the named columns are the same list
    CHECK_EQ((int16_t)seen.world_x(), 0x0155);         // a signed read is the site's cast
    CHECK_EQ(seen.spr_dirty_lob(), 2);
    const ObjView at_the_end = shown.obj_at(0xF000);   // the address wraps as ObjMem's does
    const ObjMem stored_there = g.obj_at(0xF000);
    CHECK_EQ(at_the_end.sub_slot(), stored_there.sub_slot());
    CHECK_EQ(at_the_end.spr_dirty_lob(), w.img[(uint16_t)(0xF000 + OBJ_DIRTY_MODE)]);
    CHECK_EQ(w.differ(), 0);
}

// Every column a view names is the word at slot + column, the address 16 bits wide — whatever the slot: one of the
// object table, one of the sprite table past it, an odd one, one behind both tables, one that carries the column
// past FFFFh, FFFFh itself (an object's partner that is none). Read by the view that stores, by the one that only
// reads and by a view of an image alone; stored by name and found at the address, in the image and in the carrier.
// The list of the columns is the state's own (the FR(...) lines of v2_gamestate.h), expanded here as the views
// expand it.
#define COL_NONE1(name, off)
#define COL_NONEN(name, off, n)
#define COL_NAME_obj_rec(name, fld) fld
#define COL_NAME_spr_rec(name, fld) name
UNIT_TEST(state_every_named_column_is_the_word_at_slot_plus_column) {
    World w;
    GameState g{w.img};
    const GameState& shown = g;
    static uint8_t other[V2_DS_IMAGE_SIZE];            // an image alone: no carrier
    for (uint32_t a = 0; a < sizeof other; a++) other[a] = (uint8_t)(a * 13 + (a >> 7) + 5);
    static const uint16_t SLOTS[] = { 0x0000, 0x0006, 0x0026, 0x0007, 0x0027, 0x0028, 0x00FE, 0x00FF, 0x0100, 0x1234,
                                      0xF000, 0xFFFE, 0xFFFF };
    int columns = 0;
    for (uint16_t slot : SLOTS) {
        const ObjMem m = g.obj_at(slot);
        const ObjView v = shown.obj_at(slot);
        const ObjMem i{other, slot};
#define COL_READ(name, off, n, rec, fld) { \
        const uint16_t at = (uint16_t)(slot + (off)); \
        CHECK_EQ(m.COL_NAME_##rec(name, fld)(), ld16u(w.img + at)); \
        CHECK_EQ(v.COL_NAME_##rec(name, fld)(), ld16u(w.img + at)); \
        CHECK_EQ(i.COL_NAME_##rec(name, fld)(), ld16u(other + at)); \
        CHECK_EQ(m.COL_NAME_##rec(name, fld)(), m.u16(off)); \
        columns++; }
        V2_GS_FIELDS_EVAC(COL_NONE1, COL_NONEN, COL_READ)
#undef COL_READ
    }
    CHECK_EQ(columns, 65 * (int)(sizeof SLOTS / sizeof SLOTS[0]));   // 51 object columns and 14 sprite columns
    uint16_t value = 0xA001;
    for (uint16_t slot : SLOTS) {
        const ObjMem m = g.obj_at(slot);
        const ObjMem i{other, slot};
#define COL_STORE(name, off, n, rec, fld) { \
        const uint16_t at = (uint16_t)(slot + (off)); \
        value = (uint16_t)(value * 31 + 7); \
        m.COL_NAME_##rec(name, fld)(value); \
        CHECK_EQ(ld16u(w.img + at), value); \
        CHECK_EQ(g.word(at), value); \
        CHECK_EQ(shown.obj_at(slot).COL_NAME_##rec(name, fld)(), value); \
        i.COL_NAME_##rec(name, fld)((uint16_t)~value); \
        CHECK_EQ(ld16u(other + at), (uint16_t)~value); }
        V2_GS_FIELDS_EVAC(COL_NONE1, COL_NONEN, COL_STORE)
#undef COL_STORE
        CHECK_EQ(w.differ(), 0);                       // the carrier's members and the image hold the same bytes
    }
}
#undef COL_NAME_spr_rec
#undef COL_NAME_obj_rec
#undef COL_NONEN
#undef COL_NONE1
