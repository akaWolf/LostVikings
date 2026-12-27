// state_image.cpp — the state image: a full snapshot of the world (save, load, the lockstep's image, rewind).
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "app/locale.h"
#include "app/log.h"
#include "app/state_image.h"
#include "app/parallax.h"
#include "engine/engine.h"
#include "engine/input.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "net/coop_engine.h"
#include "render.h"
#include "v2_ail.h"
#include "v2_ail_interp.h"
#include "v2_ail_native.h"
#include "v2_coop.h"   // UX stage 8: per-player input words / active vikings (inert with one player)
#include "v2_gamestate.h"
#include "v2_native_opl.h"
#include "v2_render_funcs.h"
#include "engine/words.h"

// ============================================================================
// (direction V step 2) Teleport save/load — the full v2-world state snapshot.
// Format: "V2S1" + u32 block count, then {char tag[4]; u32 len; bytes}.
// DS travels THROUGH the phase-D serializer in both directions
// (deserialize -> serialize), so every save AND load doubles as a live
// roundtrip check of the typed model; the other blocks are raw shadow
// arrays. v1 limits: AIL/audio state is NOT captured (sound continues from
// whatever the driver was doing); input latches reset on load.
// Save is read-only (safe on any world); load is V2_ONLY-only by call site
// (loading just the shadow under verify would split the twin worlds).
// ============================================================================
struct V2StateBlock { const char* tag; void* ptr; uint32_t len; bool optional; };   // optional: an older image may lack it
enum { V2_STATE_BLOCKS_MAX = 28 };   // room for the list v2_state_blocks fills (26 blocks)
namespace {
// The engine's own words beside the DS — the port's state that is neither in the original's data segment nor a
// function of it — as the image's "ENGS" block, 16 bytes with an explicit layout (little-endian, no struct dump):
//   +0  u16 version = 1
//   +2  u16 the exit DI of the last script run (the engine's vm_di_track: the 8086's register, carried from
//           one object's pass to the next and from frame to frame)
//   +4  u8  the console palette-tick accumulator (engine/palette.cpp: the Genesis scenes' palette timers, LVX_PALTICK3)
//   +5  u8  1 = the world's template is not one of the six canon ones as the generated executors know them, the
//           interpreter runs it (the engine's gen_tmpl_dirty: decided when a template is loaded)
//   +6  u16 0
//   +8  u32 the parallax layer's autoscroll accumulators, x then y (app/parallax.h)
// A world restored without them ran on with whatever the process held: the executor of the level it stood on
// before, the palette's tick and the clouds' phase of that level. extra_gather() fills the block from the engine
// before an image is taken, extra_apply() gives it back after one is restored.
uint8_t g_extra[16];
void extra_gather() {
    memset(g_extra, 0, sizeof g_extra);
    st16(g_extra + 0, 1);
    st16(g_extra + 2, g_engine.vm_di_track);
    g_extra[4] = g_engine.pal_tick_acc;
    g_extra[5] = g_engine.gen_tmpl_dirty ? 1 : 0;
    st32(g_extra + 8, g_engine.parallax.acc_x);
    st32(g_extra + 12, g_engine.parallax.acc_y);
}
void extra_apply() {
    if (ld16u(g_extra + 0) != 1) return;                 // another layout: the engine's words stay as they are
    g_engine.vm_di_track = ld16u(g_extra + 2);
    g_engine.pal_tick_acc = g_extra[4];
    g_engine.gen_tmpl_dirty = g_extra[5] != 0;
    g_engine.parallax.acc_x = ld32u(g_extra + 8);
    g_engine.parallax.acc_y = ld32u(g_extra + 12);
}
// Where the original's allocations lie, the control blocks a far store has reached and what FS holds (engine/memory.h:
// block_seg, block_bytes, mcb_stored, mcb, reg_fs), as the image's "DOSB" block with an explicit layout, little-endian:
// for each of the ten u16 segment, u32 bytes, u8 stored, 16 bytes; then u16 FS. The DS has words with the same
// segments; a script can store into them, and FS is what the last level's start made of one.
constexpr int BLOCK_REC = 2 + 4 + 1 + 16;
uint8_t g_blocks[V2_DOS_BLOCKS * BLOCK_REC + 2];
void blocks_gather() {
    const V2FarMemory& mem = g_engine.mem;
    for (int b = 0; b < V2_DOS_BLOCKS; b++) {
        uint8_t* const p = g_blocks + b * BLOCK_REC;
        st16(p, mem.block_seg[b]); st32(p + 2, mem.block_bytes[b]); p[6] = mem.mcb_stored[b] ? 1 : 0; memcpy(p + 7, mem.mcb[b], 16);
    }
    st16(g_blocks + V2_DOS_BLOCKS * BLOCK_REC, mem.reg_fs);
}
void blocks_apply() {
    V2FarMemory& mem = g_engine.mem;
    for (int b = 0; b < V2_DOS_BLOCKS; b++) {
        const uint8_t* const p = g_blocks + b * BLOCK_REC;
        mem.block_seg[b] = ld16u(p); mem.block_bytes[b] = ld32u(p + 2); mem.mcb_stored[b] = p[6] != 0; memcpy(mem.mcb[b], p + 7, 16);
    }
    mem.reg_fs = ld16u(g_blocks + V2_DOS_BLOCKS * BLOCK_REC);
}
// The sound driver's lock (v2_ail_interp.cpp, recursive): in the game build its
// timer ticks run on the audio thread (v2_native_opl.cpp, 2026-10-07) and write
// the DS state blocks, the driver memory, the cache and the register file —
// an image is copied, in either direction, with the lock held.
bool v2_state_blocks(V2StateBlock* b, int* n, uint8_t* ds_img) {
    int k = 0;
    b[k++] = { "DS  ", ds_img,                   0x10000, false };
    b[k++] = { "TMAP", g_engine.mem.tilemap,     V2_TILEMAP_SHADOW_SIZE, false };
    b[k++] = { "TGFX", g_engine.mem.tilegfx,     V2_TILEGFX_SHADOW_SIZE, false };
    b[k++] = { "ANIM", g_engine.mem.animdata,    V2_ANIMDATA_SHADOW_SIZE, false };
    b[k++] = { "GS  ", g_engine.mem.gs,          V2_GS_SHADOW_SIZE, false };
    b[k++] = { "GTLD", g_engine.mem.gs_tiledata, V2_GS_TILEDATA_SIZE, false };
    b[k++] = { "SND ", g_engine.mem.sound,       V2_SOUND_SHADOW_SIZE, false };
    b[k++] = { "CHNK", g_engine.mem.chunk,       V2_CHUNK_SHADOW_SIZE, false };
    b[k++] = { "FS  ", g_engine.mem.fs,          V2_FS_SHADOW_SIZE, false };
    b[k++] = { "SPRT", g_engine.mem.sprite,         V2_SPRITE_SHADOW_SIZE, false };
    // where the level's sprite banks end in that segment (engine/memory.h v2_far_get). Optional: an image written
    // before the offset travelled with it loads with the whole 64K counted as loaded (v2_state_deserialize) — the
    // segment then reads as it did when that image was written
    b[k++] = { "SPRE", &g_engine.mem.sprite_loaded_end,    (uint32_t)sizeof(g_engine.mem.sprite_loaded_end), true };
    // the same word of the tile graphics segment and of the tile map segment, which a console level's loads leave
    // longer than the original's blocks (engine/memory.h). Optional: an image written before they travelled with
    // it loads with both at 0 — the two segments end where the original's blocks do, as they did for the build
    // that wrote it
    b[k++] = { "TGFE", &g_engine.mem.tilegfx_loaded_end,   (uint32_t)sizeof(g_engine.mem.tilegfx_loaded_end), true };
    b[k++] = { "TMPE", &g_engine.mem.tilemap_loaded_end,   (uint32_t)sizeof(g_engine.mem.tilemap_loaded_end), true };
    // and the render map's (sub_173C7). Optional: an image written before it travelled with it loads with the whole
    // 64K counted as the map's — the segment then reads as it did for the build that wrote it
    b[k++] = { "FSME", &g_engine.mem.fs_loaded_end,        (uint32_t)sizeof(g_engine.mem.fs_loaded_end), true };
    // the blocks and FS (g_blocks above). Optional: an image written before they travelled with it has them where its
    // DS words say (v2_far_blocks_from_words)
    b[k++] = { "DOSB", g_blocks, (uint32_t)sizeof g_blocks, true };
    // (An image written before 2026-12-27 has a block VCOV behind it — which bytes of the VGA the engine's writers had
    // written, in the days when they were written one by one: v2_state_deserialize passes over it.)
    b[k++] = { "VGA ", g_engine.video.vga,       65536u * 4, false };
    b[k++] = { "DAC ", g_engine.video.dac, 768, false };
    // The page as the presenter composes it (2026-10-08): the background VGA plane — the tile
    // layer the window is read out of (v2_render_funcs.h the engine's video.bg) — the three pages' tile words and
    // their cells' erase epochs (v2_render_funcs.h page lists; the records themselves follow as the
    // variable-length PGLS block of the image). Without them a restored world showed the pages
    // of the world before the restore until the camera had repainted them (a debug LOAD, a
    // rewind step, a joining client's image). Optional: an older image loads as before.
    { uint32_t tsz = 0, esz = 0; uint8_t* tw = v2_page_tile_words(&tsz); uint8_t* ce = v2_page_cell_epochs(&esz);
      b[k++] = { "VGAB", g_engine.video.bg, 65536u * 4, true };
      b[k++] = { "PGTW", tw,        tsz,        true };
      b[k++] = { "PGCE", ce,        esz,        true }; }   // the cells' erase epochs (the records of the PGLS block are judged against them)
    // UX stage 8 tails: the sound driver's world — its resident memory, which is
    // the head of the sound arena (SND above), and the
    // timbre cache. A state without it (older files) loads with the sound
    // running on; the lockstep needs them, or the driver's DS words (sequence
    // slots, timbre offsets, the requested patch) diverge on a joining client.
    // (An image written while the driver ran on a copy of its own has that copy as a block AILN: v2_state_deserialize.)
    { uint32_t csz = 0, osz = 0; uint8_t* cache = v2_ail_cache_data(&csz); uint8_t* oplr = v2_nopl_regs_data(&osz);
      b[k++] = { "AILC", cache,            csz,     true };
      b[k++] = { "OPLR", oplr,             osz,     true }; }   // the chip's registers: replayed into the chip after a restore
    // The text items of a wide-glyph language (app/locale.h): the game thread's state beside the DS — the texts
    // over the cells such a language fills with spaces, and what the password letters are placed by
    // (v2_text_item_row_after). The image held the cells and not the texts: a restored world whose menu or box
    // was open showed it empty, with whatever the list held at the restore (a debug LOAD, a rewind step, a
    // joining client's image). Optional: an older image loads as before — the list is left as it stands.
    static_assert(sizeof(V2TextItem) == 406 && V2_TEXT_ITEMS == 8,
                  "the TXTI block is the list as it lies in memory: another item or count is another block length");
    b[k++] = { "TXTI", g_engine.text_items, (uint32_t)sizeof(g_engine.text_items), true };
    // The HUD band as the HUD mirrors have painted it (v2_render_funcs.h the engine's frame.hud_buf: the split-screen rows of every
    // flip). It is painted where something changes — a portrait, a health bar, an item, the selector — and not
    // again: a world restored into a process that had not painted it showed the band black, one restored over
    // another world kept that world's band until its parts changed. Optional: an older image leaves the band as
    // it stands.
    b[k++] = { "HUDB", g_engine.frame.hud_buf, 320u * 64u, true };
    // The engine's own words beside the DS (g_extra above). Optional: an older image leaves them as they stand.
    b[k++] = { "ENGS", g_extra, (uint32_t)sizeof g_extra, true };
    *n = k;
    return true;
}
// A world has been restored: what the port keeps per level and reads from the DS at a level's load is read again
// — the parallax layer of the restored level (its tiles and cells are the level's chunks; app/parallax.h) — and
// then the engine's own words of the image. Every way of restoring comes here: the file's load, the lockstep's
// image, the rewind's step. (Each caller used to reload the layer itself, and the load at the process's start
// did not: the level's parallax window stood empty.)
void restored_world(bool extra_seen) {
    v2_parallax_load(g_game);
    if (extra_seen) extra_apply();
}
// The image in memory (UX stage 8 tails): the blocks above plus the "COOP"
// block (the co-op state, the view, the frame counter). The lockstep sends it
// to a joining client and carries the host's LOAD to every peer; the files
// of v2_state_save/load are the same bytes.
void wr32(std::vector<uint8_t>& o, uint32_t v) { for (int i = 0; i < 4; i++) o.push_back((uint8_t)(v >> (8 * i))); }
}  // namespace
void v2_state_serialize(std::vector<uint8_t>& out) {
    static V2GameState st_gs;
    static uint8_t ds_img[0x10000], held[0x10000];
    v2_ail_interp_lock();                  // the driver's blocks (DS, SND, AILC, OPLR) stand still while they are copied
    v2_gs_deserialize(&st_gs, g_game.segment(held));
    v2_gs_serialize(&st_gs, ds_img);
    extra_gather();                        // the engine's own words into their block
    blocks_gather();                       // and where the segments lie
    V2StateBlock b[V2_STATE_BLOCKS_MAX]; int n = 0;
    v2_state_blocks(b, &n, ds_img);
    std::vector<uint8_t> coop, pgls;
    v2_coop_state_write(coop);
    v2_page_lists_serialize(pgls);         // the pages' records (v2_render_funcs.h; 2026-10-08): variable-length, beside the fixed blocks
    out.clear();
    out.insert(out.end(), (const uint8_t*)"V2S1", (const uint8_t*)"V2S1" + 4);
    wr32(out, (uint32_t)n + 2);
    for (int i = 0; i < n; i++) {
        out.insert(out.end(), (const uint8_t*)b[i].tag, (const uint8_t*)b[i].tag + 4);
        wr32(out, b[i].len);
        out.insert(out.end(), (const uint8_t*)b[i].ptr, (const uint8_t*)b[i].ptr + b[i].len);
    }
    v2_ail_interp_unlock();
    out.insert(out.end(), (const uint8_t*)"COOP", (const uint8_t*)"COOP" + 4);
    wr32(out, (uint32_t)coop.size());
    out.insert(out.end(), coop.begin(), coop.end());
    out.insert(out.end(), (const uint8_t*)"PGLS", (const uint8_t*)"PGLS" + 4);
    wr32(out, (uint32_t)pgls.size());
    out.insert(out.end(), pgls.begin(), pgls.end());
}
namespace {
// Tag-directed: the blocks in any order, a tag this build does not know is
// skipped, the COOP block is optional (an older file = a one-player world), the
// PGLS block too (an older file: the pages' records are dropped — the restored
// pages hold their tiles, the sprites return as the engine redraws them).
int v2_state_deserialize(const uint8_t* img, size_t size, bool restore_frame, const char* what) {
    static V2GameState st_gs;
    static uint8_t ds_img[0x10000];
    V2StateBlock b[V2_STATE_BLOCKS_MAX]; int n = 0;
    v2_state_blocks(b, &n, ds_img);
    if (size < 8 || memcmp(img, "V2S1", 4) != 0) { v2_log(Log::State, "V2-STATE: %s: bad header\n", what); return 1; }
    const uint32_t nn = ld32u(img + 4);
    size_t off = 8;
    bool seen[V2_STATE_BLOCKS_MAX] = {}; bool coop_seen = false, pgls_seen = false;
    const uint8_t* old_driver = nullptr;                 // the block AILN of an image written while the driver ran on a copy of its own
    // the first pass only checks the image (nothing is written on a bad one), the
    // second copies the blocks — under the driver lock: its audio-thread ticks do
    // not run between the halves of a torn driver state
    for (int pass = 0; pass < 2; pass++) {
        off = 8;
        if (pass == 1) v2_ail_interp_lock();
        for (uint32_t i = 0; i < nn; i++) {
            if (off + 8 > size) { v2_log(Log::State, "V2-STATE: %s: truncated at block %u\n", what, i); if (pass) v2_ail_interp_unlock(); return 1; }
            const char* tag = (const char*)img + off;
            const uint32_t len = ld32u(img + off + 4);
            off += 8;
            if (off + len > size) { v2_log(Log::State, "V2-STATE: %s: block %.4s runs past the end\n", what, tag); if (pass) v2_ail_interp_unlock(); return 1; }
            int j = 0;
            while (j < n && memcmp(tag, b[j].tag, 4) != 0) j++;
            if (j < n) {
                if (len != b[j].len) { v2_log(Log::State, "V2-STATE: %s: block %.4s is %u bytes, %u expected\n", what, tag, len, b[j].len); if (pass) v2_ail_interp_unlock(); return 1; }
                if (pass == 1) memcpy(b[j].ptr, img + off, len);
                seen[j] = true;
            } else if (memcmp(tag, "COOP", 4) == 0) {
                if (pass == 1 && !v2_coop_state_read(img + off, len, restore_frame)) { v2_log(Log::State, "V2-STATE: %s: bad COOP block\n", what); v2_ail_interp_unlock(); return 1; }
                coop_seen = true;
            } else if (memcmp(tag, "PGLS", 4) == 0) {
                // the pages' records (v2_render_funcs.h): checked in pass 0 (nothing is written on a bad block), copied in pass 1
                if (pass == 0 && !v2_page_lists_check(img + off, len)) { v2_log(Log::State, "V2-STATE: %s: bad PGLS block\n", what); return 1; }
                if (pass == 1) v2_page_lists_deserialize(img + off, len);
                pgls_seen = true;
            } else if (memcmp(tag, "AILN", 4) == 0) {
                if (len != 0x10000) { v2_log(Log::State, "V2-STATE: %s: block %.4s is %u bytes, %u expected\n", what, tag, len, 0x10000u); if (pass) v2_ail_interp_unlock(); return 1; }
                old_driver = img + off;
            }
            off += len;
        }
        if (pass == 0)
            for (int j = 0; j < n; j++)
                if (!seen[j] && !b[j].optional) { v2_log(Log::State, "V2-STATE: %s: block %.4s missing\n", what, b[j].tag); return 1; }
    }
    // such an image's arena holds the driver as it was loaded, the block the driver as it had run on: its variables
    // belong where the driver has them now — the image's length of it, the arena's other chunks lie behind
    if (old_driver && v2_ailnat_size()) memcpy(v2_ailnat_data(), old_driver, v2_ailnat_size());
    bool extra_seen = false, blocks_seen = false;
    for (int j = 0; j < n; j++) {
        if (!seen[j] && memcmp(b[j].tag, "SPRE", 4) == 0) g_engine.mem.sprite_loaded_end = 0x10000;   // an older image: no word of where its sprite banks end (see v2_state_blocks)
        if (!seen[j] && memcmp(b[j].tag, "TGFE", 4) == 0) g_engine.mem.tilegfx_loaded_end = 0;        // an older image: its tile graphics and its tile map end with the original's blocks
        if (!seen[j] && memcmp(b[j].tag, "TMPE", 4) == 0) g_engine.mem.tilemap_loaded_end = 0;
        if (!seen[j] && memcmp(b[j].tag, "FSME", 4) == 0) g_engine.mem.fs_loaded_end = V2_FS_SHADOW_SIZE;
        if (seen[j] && memcmp(b[j].tag, "DOSB", 4) == 0) blocks_seen = true;
        if (seen[j] && memcmp(b[j].tag, "ENGS", 4) == 0) extra_seen = true;
    }
    if (!coop_seen) g_engine.coop.sync_level = 0xFFFF;   // a one-player image: the assignments are re-derived at the next read
    // DS image -> shadow through the typed model (the save direction already
    // proved identity; this direction re-proves DEserialization).
    v2_gs_deserialize(&st_gs, ds_img);
    { static uint8_t bytes[0x10000];
      v2_gs_serialize(&st_gs, bytes);
      g_game.store(0, bytes, 0x10000); }   // UX stage 3: a mid-game load (debug LOAD slot) sets the fields with the bytes (it wrote the image and re-synced the evacuated members)
    g_game.behind_clear();                 // the image does not hold the bytes behind the segment: a loaded state has zeros there
    if (blocks_seen) blocks_apply(); else v2_far_blocks_from_words(g_game);   // where the segments lie
    v2_ail_world_restored(g_game);         // ... and the sound driver finds its memory there
    if (!pgls_seen) v2_page_lists_drop_records();   // an older image: the pages' sprite images are the old world's (v2_render_funcs.h)
    // Post-load fixups: world bookkeeping that lives outside the DS.
    g_engine.world_loaded = true;
    g_engine.current_level = g_game.level();
    g_last_sub12352_new_keydowns = 0;
    v2_nopl_regs_replay();                 // the audible chip takes the image's register file
    v2_ail_interp_unlock();
    restored_world(extra_seen);            // the level's parallax layer, the engine's own words
    g_engine.world_gen++;                        // a whole new world for the presenter (the engine's world_gen)
    v2_log(Log::State, "V2-STATE: %s: %u blocks%s (level=%u, frame %d)\n", what, nn, coop_seen ? " incl. COOP" : "",
            (unsigned)g_engine.current_level, g_engine.game_frame);
    return 0;
}
}  // namespace
int v2_state_save(const char* path) {
    std::vector<uint8_t> img;
    v2_state_serialize(img);
    FILE* f = fopen(path, "wb");
    if (!f) { v2_log(Log::State, "V2-STATE: save: cannot open %s\n", path); return 1; }
    fwrite(img.data(), 1, img.size(), f);
    fclose(f);
    v2_log(Log::State, "V2-STATE: saved %lu bytes to %s\n", (unsigned long)img.size(), path);
    return 0;
}
bool v2_file_read_all(const char* path, std::vector<uint8_t>& out) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return false; }
    out.resize((size_t)sz);
    bool ok = sz == 0 || fread(out.data(), 1, (size_t)sz, f) == (size_t)sz;
    fclose(f);
    return ok;
}
int v2_state_load(const char* path) {
    std::vector<uint8_t> img;
    if (!v2_file_read_all(path, img)) { v2_log(Log::State, "V2-STATE: load: cannot open %s\n", path); return 1; }
    return v2_state_deserialize(img.data(), img.size(), false, path);
}
// The lockstep's image (v2_coop.h): a joiner's start, or the host's LOAD on
// every peer — the frame counter comes with it (all clients count alike). The
// sound is not part of the image (the music runs on until the next level).
int v2_state_apply_image(const uint8_t* img, size_t size) {
    return v2_state_deserialize(img, size, true, "lockstep image");
}

namespace {
// rewind ring: raw copies of the state blocks (debug only, lazily allocated); the pages'
// records (v2_render_funcs.h, variable-length) beside every slot
uint8_t* v2_rw_mem = nullptr;
uint32_t v2_rw_stride = 0;
int v2_rw_cap = 96, v2_rw_head = 0, v2_rw_count = 0;
V2GameState v2_rw_st;
std::vector<uint8_t>* v2_rw_pgls = nullptr;   // [v2_rw_cap]
bool v2_rw_alloc() {
    if (v2_rw_mem) return true;
    V2StateBlock b[V2_STATE_BLOCKS_MAX]; int n = 0; v2_state_blocks(b, &n, nullptr);   // the blocks' lengths alone: the DS block's place is not asked for
    uint32_t total = 0; for (int i = 0; i < n; i++) total += b[i].len;
    v2_rw_stride = total;
    v2_rw_mem = (uint8_t*)malloc((size_t)total * v2_rw_cap);
    if (!v2_rw_mem) { v2_log(Log::State, "V2-UI: rewind ring: no memory (%u x %d)\n", total, v2_rw_cap); return false; }
    v2_rw_pgls = new std::vector<uint8_t>[v2_rw_cap];
    v2_log(Log::State, "V2-UI: rewind ring %d x %u B (+ the pages' records)\n", v2_rw_cap, total);
    return true;
}
}  // namespace
// The DS block goes through the typed model exactly like v2_state_save /
// v2_state_load (shadow -> V2GameState -> image and back): a raw memcpy into
// the shadow would leave the stage-4 evacuated members behind the bytes
// (FATAL "evac desync", seen on the first ring restore). The other shadows
// are plain byte images.
void v2_rw_capture() {
    if (!v2_rw_alloc()) return;
    uint8_t* slot = v2_rw_mem + (size_t)v2_rw_head * v2_rw_stride;
    V2StateBlock b[V2_STATE_BLOCKS_MAX]; int n = 0; v2_state_blocks(b, &n, slot);   // b[0] = the DS block at the slot start
    v2_ail_interp_lock();                         // the driver's blocks stand still while they are copied (its ticks run on the audio thread)
    { static uint8_t held[0x10000];
      v2_gs_deserialize(&v2_rw_st, g_game.segment(held)); }
    v2_gs_serialize(&v2_rw_st, slot);
    extra_gather();                               // the engine's own words into their block
    uint8_t* dst = slot + b[0].len;
    for (int i = 1; i < n; i++) { memcpy(dst, b[i].ptr, b[i].len); dst += b[i].len; }
    v2_ail_interp_unlock();
    v2_rw_pgls[v2_rw_head].clear(); v2_page_lists_serialize(v2_rw_pgls[v2_rw_head]);
    v2_rw_head = (v2_rw_head + 1) % v2_rw_cap;
    if (v2_rw_count < v2_rw_cap) v2_rw_count++;
}
bool v2_rw_restore(GameState& g) {
    if (!v2_rw_mem || v2_rw_count == 0) return false;
    v2_rw_head = (v2_rw_head - 1 + v2_rw_cap) % v2_rw_cap; v2_rw_count--;
    uint8_t* slot = v2_rw_mem + (size_t)v2_rw_head * v2_rw_stride;
    V2StateBlock b[V2_STATE_BLOCKS_MAX]; int n = 0; v2_state_blocks(b, &n, slot);
    const uint8_t* src = slot + b[0].len;
    v2_ail_interp_lock();                         // no tick between the halves of the restored driver state
    for (int i = 1; i < n; i++) { memcpy(b[i].ptr, src, b[i].len); src += b[i].len; }
    v2_gs_deserialize(&v2_rw_st, slot);
    { static uint8_t bytes[0x10000];
      v2_gs_serialize(&v2_rw_st, bytes);
      g.store(0, bytes, 0x10000); }               // the fields <- the restored bytes, and the image where the state has one (stage-4 evac)
    g.behind_clear();                             // the ring's image does not hold the bytes behind the segment: zeros, as after a load
    if (!v2_page_lists_deserialize(v2_rw_pgls[v2_rw_head].data(), (uint32_t)v2_rw_pgls[v2_rw_head].size())) v2_page_lists_drop_records();   // the pages' records of that frame (v2_render_funcs.h)
    v2_nopl_regs_replay();                        // the chip follows the restored register file too
    v2_ail_interp_unlock();
    g.eng.world_loaded = true;
    g.eng.current_level = g.level();
    g_last_sub12352_new_keydowns = 0;
    restored_world(true);                         // the level's parallax layer, the engine's own words (the ring's slots all carry them)
    g.eng.world_gen++;                               // the presenter's history does not run backwards (the engine's world_gen)
    return true;
}
