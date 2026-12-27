// The engine (src/sdl/engine/engine.h): what a running game keeps beside its DS is one object, a state knows the
// engine it belongs to, and a second engine beside the game's has segments, words, a frame, pages, a shadow VGA and
// a sound world of its own — and no devices: what the game's engine was answered by the host is what it is given
// (src/sdl/engine/host.h).
#include <cstdint>
#include <cstring>
#include <memory>
#include "unit.h"
#include "engine/engine.h"
#include "engine/host.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "v2_ail.h"
#include "v2_coop.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_obj_view.h"
#include "v2_render_funcs.h"

namespace {
// A world of the test's own: a state that is its own fields, with an engine and that engine's segments — none of
// them the game's.
struct World {
    V2EngineParts parts;                                   // every part new, as an engine's start
    V2FarMemory* const mem = parts.mem;
    std::unique_ptr<V2GsEvac> fields{new V2GsEvac()};
    Engine eng{*parts.mem, *parts.frame, *parts.pages, *parts.video, *parts.sound};
    GameState g{*fields, eng};
    World() {
        // the segment words as the game build numbers them (v2_alloc_segments_12ab8), without the loads behind them
        g.seg_tilegfx(0x1000); g.seg_gs(0x18B8); g.seg_tiledata(0x1AB8); g.seg_tilemap(0x1E18);
        g.seg_fs(0x212B); g.seg_sprite(0x2D33);
        v2_far_blocks_from_words(g);                       // and the blocks where those words say (engine/memory.h)
    }
};
}

UNIT_TEST(engine_a_state_made_without_an_engine_names_the_games) {
    static uint8_t img[V2_DS_IMAGE_SIZE];
    GameState of_an_image{img};
    CHECK(&of_an_image.eng == &g_engine);
    static V2GsEvac fields;
    GameState of_its_fields{fields};
    CHECK(&of_its_fields.eng == &g_engine);
    CHECK(&g_game.eng == &g_engine);
}

UNIT_TEST(engine_a_new_engine_starts_with_the_values_the_games_has) {
    World w;
    CHECK(&w.g.eng == &w.eng);
    CHECK(&w.eng.mem == w.mem);
    CHECK_EQ(w.eng.current_level, 0xFFFF);             // no level loaded yet
    CHECK_EQ(w.eng.world_gen, 0u);
    CHECK(w.eng.archive == nullptr);
    CHECK(!w.eng.world_loaded);
    CHECK(!w.eng.startup_done);
    CHECK_EQ(w.eng.vm_di_track, 0);
    CHECK_EQ(w.mem->sprite_loaded_end, 0u);
    CHECK(!w.mem->fs_valid);
}

UNIT_TEST(engine_a_segment_of_a_state_is_its_engines_buffer) {
    World w;
    CHECK(v2_resolve_segment(0x212B, w.g) == w.mem->fs);
    CHECK(v2_resolve_segment(0x1E18, w.g) == w.mem->tilemap);
    CHECK(v2_resolve_segment(0x1000, w.g) == w.mem->tilegfx);
    CHECK(v2_resolve_segment(0x2D33, w.g) == w.mem->sprite);
    CHECK(v2_resolve_segment(0x2D34, w.g) == w.mem->sprite + 16);   // a paragraph inside the sprite block
    CHECK(v2_resolve_segment(0x212B, w.g) != g_engine.mem.fs);      // not the game's
}

UNIT_TEST(engine_far_memory_of_a_state_is_its_engines) {
    World w;
    const uint8_t games = g_engine.mem.fs[0x1234];     // the game's byte stays what it is
    w.mem->fs[0x1234] = (uint8_t)(games ^ 0x5A);
    CHECK_EQ(v2_far_get(0x212B, 0x1234, w.g), (uint8_t)(games ^ 0x5A));
    CHECK_EQ(g_engine.mem.fs[0x1234], games);
    // a store through a cursor lands in this engine's buffer, and a read behind it sees it
    V2FarCursor to(0x1E18, 0x0010, true, w.g);
    to.put(0x11); to.put(0x22);
    CHECK_EQ(w.mem->tilemap[0x10], 0x11);
    CHECK_EQ(w.mem->tilemap[0x11], 0x22);
    CHECK_EQ(v2_far_get16(0x1E18, 0x0010, w.g), 0x2211);
    // past the tile map block's end (313h paragraphs) stands the control block of the next allocation — the FS
    // block, C08h paragraphs — and behind it that block's own bytes: this engine's
    CHECK_EQ(v2_far_get(0x1E18, 0x3130, w.g), 0x4D);
    CHECK_EQ(v2_far_get16(0x1E18, 0x3133, w.g), 0x0C08);
    w.mem->fs[0] = 0x77;
    CHECK_EQ(v2_far_get(0x1E18, 0x3140, w.g), 0x77);
}

UNIT_TEST(engine_a_load_makes_its_own_engines_block_longer) {
    World w;
    const uint32_t games = g_engine.mem.tilemap_loaded_end;
    v2_far_loading(0x1E18, 0x3000, 0x400, w.g);        // a map that ends behind the block's 3130h bytes
    CHECK_EQ(w.mem->tilemap_loaded_end, 0x3400u);
    CHECK_EQ(g_engine.mem.tilemap_loaded_end, games);
    w.mem->tilemap[0x3200] = 0x99;                     // the block is that long now: its own byte, not the neighbour's
    CHECK_EQ(v2_far_get(0x1E18, 0x3200, w.g), 0x99);
}

UNIT_TEST(engine_the_game_builds_segments_are_numbered_per_engine) {
    World a, b;
    CHECK_EQ(v2_alloc_recorded_10d9f(a.g, 0x8B8), 0x1000);
    CHECK_EQ(v2_alloc_recorded_10d9f(a.g, 0x200), 0x18B8);
    CHECK_EQ(v2_alloc_recorded_10d9f(b.g, 0x8B8), 0x1000);   // another engine starts its own count
    CHECK_EQ(a.mem->synth_paragraphs, 0x8B8 + 0x200);
    CHECK_EQ(b.mem->synth_paragraphs, 0x8B8);
}

UNIT_TEST(engine_a_new_engines_frame_pages_and_video_start_empty) {
    World w;
    CHECK(&w.eng.frame == w.parts.frame);
    CHECK(&w.eng.pages == w.parts.pages);
    CHECK(&w.eng.video == w.parts.video);
    const V2Frame& f = *w.parts.frame;
    CHECK(!f.chunk_bg_valid); CHECK(!f.last_frame_tiles); CHECK(!f.vm_in_frame); CHECK(!f.compose_at_flip);
    CHECK_EQ(f.render_buf[sizeof f.render_buf - 1], 0);
    const V2Pages& p = *w.parts.pages;
    CHECK_EQ(p.epoch, 1u);                             // the first erase epoch: a cell's 0 is older than any command
    CHECK(!p.tile_init); CHECK(!p.late_valid); CHECK_EQ(p.late_n, 0);
    CHECK_EQ(p.frame_draws.n, 0); CHECK_EQ(p.frame_strip.n, 0);
    for (int i = 0; i < 3; i++) { CHECK_EQ(p.list[i].n, 0); CHECK_EQ(p.baked_n[i], 0); CHECK_EQ(p.baked_bytes[i], 0u); }
    CHECK(p.tile_override == nullptr);
    CHECK_EQ(p.cell_epoch[2][32767], 0u);
    const V2Video& v = *w.parts.video;
    CHECK_EQ(v.crtc, 0u); CHECK_EQ(v.pan, 0); CHECK(!v.bg_writer);
    CHECK_EQ(v.vga[65536 * 4 - 1], 0); CHECK_EQ(v.cov[65536 * 4 - 1], 0); CHECK_EQ(v.dac[767], 0);
}

UNIT_TEST(engine_a_pass_paints_the_engine_of_the_state_its_thread_renders) {
    World w;
    const uint32_t at = 0x1234u * 4u;                   // the shadow VGA's bytes of address 1234h, plane 0 first
    const uint8_t games_vga = g_engine.video.vga[at + 2], games_bg = g_engine.video.bg[at + 2];
    const uint8_t games_px = g_engine.video.vga[0x2000u * 4u + 1];
    const int games_late_n = g_engine.pages.late_n;
    const bool games_tile_init = g_engine.pages.tile_init;
    const uint8_t val = (uint8_t)(games_vga ^ 0xA5);
    v2_tls_state = &w.g;                                // this thread's passes render w's state
    v2_vga_fill_span(0x1234, 3, val);                   // three addresses of the VGA, their four planes
    v2_vga_glyph_px(0x2000, 1, (uint8_t)(games_px ^ 0x5C));   // one address, one plane
    v2_late_list_begin(); v2_late_list_add(0x26); v2_late_list_add(0x4C);
    v2_page_tile_set(0x34, 0x0102, 0xBEEF);             // the tile word of a cell of the page of role 34h
    v2_tls_state = nullptr;
    const V2Video& v = *w.parts.video;
    for (uint32_t i = 0; i < 12; i++) { CHECK_EQ(v.vga[at + i], val); CHECK_EQ(v.cov[at + i], 1); CHECK_EQ(v.bg[at + i], val); }
    CHECK_EQ(v.cov[at + 12], 0);                        // the fill ends there
    CHECK_EQ(v.vga[0x2000u * 4u + 1], (uint8_t)(games_px ^ 0x5C));
    CHECK_EQ(v.cov[0x2000u * 4u + 1], 1);
    CHECK_EQ(v.cov[0x2000u * 4u + 0], 0);               // the plane beside it is not written
    CHECK_EQ(g_engine.video.vga[at + 2], games_vga);    // the game's shadow VGA is what it was
    CHECK_EQ(g_engine.video.bg[at + 2], games_bg);
    CHECK_EQ(g_engine.video.vga[0x2000u * 4u + 1], games_px);
    const V2Pages& p = *w.parts.pages;
    CHECK(p.late_valid); CHECK_EQ(p.late_n, 2); CHECK_EQ(p.late_slots[0], 0x26); CHECK_EQ(p.late_slots[1], 0x4C);
    CHECK_EQ(g_engine.pages.late_n, games_late_n);
    CHECK(p.tile_init);
    CHECK_EQ(p.tile[1][0x0102 >> 1], 0xBEEF);           // role 34h is the second page
    CHECK_EQ(p.tile[0][0x0102 >> 1], 0xFFFF);           // the other pages' cell: never painted — the map's word
    CHECK_EQ(p.tile[2][0x0102 >> 1], 0xFFFF);
    CHECK(g_engine.pages.tile_init == games_tile_init);
}

UNIT_TEST(engine_the_games_engine_is_the_front_one_and_another_is_not) {
    World w;
    CHECK(g_engine.front);
    CHECK(!w.eng.front);
    CHECK(g_engine.sound.audible);                     // the game's sound world reaches the chip
    CHECK(!w.eng.sound.audible);
    CHECK(&w.eng.sound == w.parts.sound);
    CHECK(w.eng.tape == nullptr);
}

UNIT_TEST(engine_a_tape_gives_the_answers_back_in_the_order_they_were_put) {
    V2HostTape tape;
    CHECK(tape.spent());
    tape.put(V2HostTape::KeysLatch, 0, 0x0123);
    tape.put(V2HostTape::Key, 0x91B0, 1);
    tape.put(V2HostTape::Presses, 0, 0x8000);
    CHECK(!tape.spent());
    CHECK_EQ(tape.take(V2HostTape::KeysLatch, 0, 7), 0x0123);
    CHECK_EQ(tape.take(V2HostTape::Key, 0x91B0, 7), 1);
    CHECK(!tape.spent());
    CHECK_EQ(tape.take(V2HostTape::Presses, 0, 7), 0x8000);
    CHECK(tape.spent());
    tape.rewind();
    CHECK(tape.spent());
    CHECK_EQ(tape.q.size(), (size_t)0);
}

UNIT_TEST(engine_another_engine_is_answered_what_the_games_was) {
    World w;
    V2HostTape tape;
    g_engine.tape = &tape;                             // the game's engine: its answers are written down
    w.eng.tape = &tape;                                // the other engine: it takes them
    // the game's questions: a latched key's byte, a key as it stands, the keys held — whatever the adapters say
    const uint8_t f10 = v2_host_key(g_game, 0x91B0);
    const uint8_t y = v2_host_key_now(g_game, 0x9181);
    const uint16_t held = v2_host_keys_held(g_game);
    CHECK_EQ(tape.q.size(), (size_t)3);
    CHECK_EQ(tape.q[0].kind, (uint8_t)V2HostTape::Key);  CHECK_EQ(tape.q[0].arg, 0x91B0); CHECK_EQ(tape.q[0].value, f10);
    CHECK_EQ(tape.q[1].kind, (uint8_t)V2HostTape::KeyNow); CHECK_EQ(tape.q[1].arg, 0x9181); CHECK_EQ(tape.q[1].value, y);
    CHECK_EQ(tape.q[2].kind, (uint8_t)V2HostTape::KeysHeld); CHECK_EQ(tape.q[2].value, held);
    // an answer the adapters never give: the other engine must take the tape's, not ask them
    tape.q[0].value = 0x5A; tape.q[1].value = 0xA5; tape.q[2].value = 0x1234;
    CHECK_EQ(v2_host_key(w.g, 0x91B0), 0x5A);
    CHECK_EQ(v2_host_key_now(w.g, 0x9181), 0xA5);
    CHECK_EQ(v2_host_keys_held(w.g), 0x1234);
    CHECK(tape.spent());
    CHECK_EQ(tape.q.size(), (size_t)3);                // it wrote nothing down
    // what is the front engine's alone leaves the tape and the adapters as they are
    v2_host_key_consumed(w.g, 0x91B0);
    v2_host_keys_clear(w.g);
    v2_host_loop_keys(w.g, "unit");
    v2_host_retrace_wait(w.g);
    CHECK(tape.spent());
    g_engine.tape = nullptr;
    // without a tape the game's engine writes nothing down
    (void)v2_host_key(g_game, 0x91B0);
    CHECK_EQ(tape.q.size(), (size_t)3);
}

UNIT_TEST(engine_a_world_that_is_not_audible_ticks_by_its_engines_frames) {
    World w;
    V2SoundWorld& s = *w.parts.sound;
    w.eng.render_frame = 5;
    v2_ail_pump(w.g);                                  // no driver yet: no rate, nothing accrued
    CHECK_EQ(s.tick_frame, -1);
    s.tick_hz = 120.0;                                 // two ticks per refresh (the driver's descriptor, at its boot)
    v2_ail_pump(w.g);                                  // the first pump with a rate: the count starts at this frame
    CHECK_EQ(s.tick_frame, 5);
    CHECK(s.tick_acc == 0.0);
    v2_ail_pump(w.g);                                  // the same frame again (a wait loop pumps every turn): nothing more
    CHECK(s.tick_acc == 0.0);
    w.eng.render_frame = 6;
    v2_ail_pump(w.g);                                  // one frame on: two ticks are due and are taken (the driver is not up: none is run)
    CHECK_EQ(s.tick_frame, 6);
    CHECK(s.tick_acc == 0.0);
    s.tick_hz = 90.0;                                  // a rate that leaves a fraction: 1.5 ticks a frame
    w.eng.render_frame = 7;
    v2_ail_pump(w.g);
    CHECK(s.tick_acc == 0.5);
    w.eng.render_frame = 8;
    v2_ail_pump(w.g);
    CHECK(s.tick_acc == 0.0);
    CHECK_EQ(s.opl_count, 0u);                         // its chip heard nothing: no driver ran
}

UNIT_TEST(engine_a_dead_vikings_player_gets_a_free_one) {
    // the frame behind its first flip (0074 call sub_12E16): the DOS game hands on the next living viking; with more
    // players a viking somebody holds is not free, and whose viking died gets one that is
    const auto world = [](World& w, uint16_t dead, uint16_t seconds) {
        w.eng.frame_active = true;
        w.g.level(3); w.g.obj_count(6);
        for (uint16_t vk = 0; vk < 6; vk += 2) {
            const bool lives = !(dead >> vk & 1);
            w.g.obj_at(vk).type(lives ? vk >> 1 : 0xFFFF);
            w.g.obj_at(vk).health(lives ? 3 : 0);
        }
        w.g.active_viking(0);
        w.eng.coop.sync_level = 3;
        w.eng.coop.p[0].active = 0;
        w.eng.coop.p[1].active = seconds;
    };
    { World w; world(w, 1 << 0, 0xFFFF);                            // one player: Erik is dead, Baleog comes
      v2_phase_post_flip1(w.g, 0);
      CHECK_EQ(w.g.active_viking(), 2); }
    v2_coop_set_players(2);
    { World w; world(w, 0, 2);                                      // everybody lives: nothing changes hands
      v2_phase_post_flip1(w.g, 0);
      CHECK_EQ(w.g.active_viking(), 0);
      CHECK_EQ(w.eng.coop.p[0].active, 0); CHECK_EQ(w.eng.coop.p[1].active, 2); }
    { World w; world(w, 1 << 0, 2);                                 // Erik is dead, Baleog is the second player's: Olaf
      v2_phase_post_flip1(w.g, 0);
      CHECK_EQ(w.g.active_viking(), 4);
      CHECK_EQ(w.eng.coop.p[0].active, 4); CHECK_EQ(w.eng.coop.p[1].active, 2); }
    { World w; world(w, 1 << 0 | 1 << 4, 2);                        // nobody is free: the first player looks on
      v2_phase_post_flip1(w.g, 0);
      CHECK_EQ(w.g.active_viking(), 2);
      CHECK_EQ(w.eng.coop.p[0].active, 0xFFFF); CHECK_EQ(w.eng.coop.p[1].active, 2); }
    { World w; world(w, 1 << 2, 2);                                 // the second player's Baleog is dead: Olaf
      v2_phase_post_flip1(w.g, 0);
      CHECK_EQ(w.g.active_viking(), 0);
      CHECK_EQ(w.eng.coop.p[0].active, 0); CHECK_EQ(w.eng.coop.p[1].active, 4); }
    v2_coop_set_players(1);
}
