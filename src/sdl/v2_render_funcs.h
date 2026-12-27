// v2_render_funcs.h — what v2_render_funcs.cpp gives the other modules: the frame buffers, the render passes that
// paint them from the engine's state, the display list and the page lists, the shadow VGA and its DAC.
#pragma once
#include <cstdint>
#include <cstring>
#include <atomic>
#include <mutex>
#include <type_traits>
#include <vector>
#include <SDL2/SDL.h>
#include "v2_gamestate.h"   // GameState

// When defined, v2 renderer reads DS data (viewport, objects, flags, scroll)
// from v2 VM's shadow DS instead of real DS. This makes rendering independent
// from the original VM — v2 VM's writes to shadow are what gets rendered.
// Tile map and tile/sprite graphics segments remain shared (read-only level data).
#ifndef V2_RENDER_FROM_SHADOW
#define V2_RENDER_FROM_SHADOW
#endif

// =====================================================================================================================
// The emulated memory and the frame gate
// =====================================================================================================================
// Pointer to emulated memory base (m2c::m), set once at startup
extern uint8_t* v2_m2c_base;

// Size of the static EXE image (m2c::m[0..0x29F00]) captured in exe_static.bin.
// In V2_ONLY, addresses below this hold valid snapshot data (seg001 text,
// CS tables); addresses above are dynamic segments and stay zero.
constexpr uint32_t V2_EXE_STATIC_SIZE = 0x29F00;
void v2_set_m2c_base(void* base);

// Mutex to synchronize render callback DS writes with replay verify DS snapshots.
// Render callback (sub_1797b) DECs word_3287C in DS from render thread.
// Replay verify snapshots DS before/after each opcode in game thread.
// Without lock: race condition causes spurious verify diffs.
extern std::mutex v2_ds_modify_mutex;

// =====================================================================================================================
// The frame buffers
// =====================================================================================================================
// V2 rendering buffer — single persistent buffer, like drawBuffer in the original.
// Game thread writes, v2_swap_render_buf copies to v2_display_buf for render thread.
// Linear format: [y * 320 + x] = palette index, 320x200
// UX stage 9, step 4 (wide screen): the frame buffers hold up to V2_FB_MAX_W
// columns; the live width is v2_fbw (per thread: the game thread's frame,
// the presenter's interpolated frame) and v2_display_w is the width the last
// published frame was rendered at. 320 on every canonical level and on every
// chunk screen (title, menus, intro); a wide level renders the engine's view_w columns.
#define V2_FB_MAX_W 512
// (The buffer itself is the engine's — V2Frame::render_buf, below.)

// Display buffer — game copies completed frame here under lock,
// render thread reads it under the same lock. No race.
extern uint8_t  v2_display_buf[V2_FB_MAX_W*240];
extern thread_local int v2_fbw;   // the width (= stride) of the frame this thread is rendering
extern int v2_display_w;          // width of the published v2_display_buf frame (under v2_display_mutex)
// UX stage 0: published with v2_display_buf under v2_display_mutex — 1 when the
// running slot is an LVX full-screen scene: the presenter shows display rows
// 176..199 (map) instead of the HUD band.
extern int      v2_display_fullscreen;
extern std::mutex v2_display_mutex;

// UX stage 8 step 2 (co-op): per viking portrait, the player holding that
// viking (0-based, -1 = nobody / one-player game) and the portrait's HUD
// position — published at the swap under v2_display_mutex.
struct V2DisplayBadge { int x, y, owner; };
extern V2DisplayBadge v2_display_badge[3];
// The snapshot captured with v2_display_buf at v2_swap_render_buf time: the palette (the shadow DAC as SDL colours)
// and the HUD band.
extern SDL_Color v2_display_palette[256];              // written and read under v2_display_mutex
extern std::atomic<bool> v2_display_palette_valid;
extern uint8_t v2_display_hud_buf[320*64];
void v2_swap_render_buf(GameState& g);   // publish the finished frame (the front engine's: another engine's flip is not shown): the engine's render_buf → v2_display_buf with its palette and HUD, under v2_display_mutex

// =====================================================================================================================
// The presenter's overrides
// =====================================================================================================================
// UX stage 9: presenter-side interpolation (compose.cpp). The render passes
// read the state and the FS image and paint the buffer named by these
// thread-locals; on the game thread they stay null (= the game's state /
// its engine's frame.render_buf), the presenter thread points them at the state over its
// interpolated snapshot and at its own composition buffer, so both threads
// can run the same passes at once.
extern thread_local const GameState* v2_tls_state;
// The map rows of the flip a presenter's pass composes (the snapshot's — compose.cpp sets it around its passes);
// 0 on the game thread, where v2_view_rows() reads the running level.
extern thread_local int v2_tls_view_rows;
extern thread_local uint8_t*        v2_tls_out;
extern thread_local const uint8_t*  v2_tls_fs;
// The tile graphics and the tile masks of the flip a presenter's pass composes (the snapshot's copies, compose.cpp;
// nullptr on the game thread and while no tile frame is composed: the level's own segments). The game thread
// rewrites both — a level's load decompresses into them, the tile animation steps in the graphics — while the
// presenter still paints the flips before.
extern thread_local const uint8_t*  v2_tls_tgfx;
extern thread_local const uint8_t*  v2_tls_gsm;
constexpr uint32_t V2_SNAP_FS_SIZE   = 0x10000;   // the render map: a cell's offset is sixteen bits
constexpr uint32_t V2_SNAP_TGFX_SIZE = 0x10000;   // a tile word's graphics offset is its top ten bits: any place of the 64 KB
constexpr uint32_t V2_SNAP_GSM_SIZE  = 0x2000;    // its mask stands at the offset >> 3
// The level's tile graphics and mask table as the passes take them, from the given state (nullptr: no level's segments).
void v2_tile_bases(const GameState& g, const uint8_t** tgfx, const uint8_t** gs);
extern thread_local const uint32_t* v2_tls_par_acc;   // {acc_x, acc_y} of the parallax autoscroll
// The parallax layer of the flip a presenter's pass composes (the snapshot's copy; nullptr on the game thread: the
// layer of the level it runs, the engine's parallax). The game thread loads the next level's layer while the presenter
// still paints the flips of this one.
struct V2ParallaxLayer;
extern thread_local const V2ParallaxLayer* v2_tls_par;
extern thread_local bool            v2_tls_presenter; // passes run outside the VM frame gate
// Sub-pixel presentation (2026-09-15, V2PresentLayers of compose.h): the layer being composed carries a
// coverage plane the pixel put marks (same stride as the out buffer; nullptr = none), and the
// world passes paint one tile beyond the frame (the layer's margin: it is shown shifted left/up
// by the camera's fraction). v2_clip_h is the per-frame sprite / text clip height of this
// thread's passes — v2_draw_tiles sets it (176, 187 on a 200-row scene, 224; +1 with the margin).
extern thread_local uint8_t*        v2_tls_cov;
extern thread_local int             v2_tls_kx_margin;   // px right of / below the frame (a multiple of 8)
extern thread_local int             v2_clip_h;
// The presentation camera (CAMERA < ORIGINAL | SMOOTH >, compose.cpp): the world layers are
// composed around the flip's LOGICAL camera — the page and the background VGA are exact only in
// its window — with v2_tls_kx_lead px of margin left of / above the frame as well (the buffer's
// (0, 0) is the frame's (-lead, -lead); the passes map a buffer cell to the logical cell minus
// lead / 8, so the page window test and the readout stay the logical camera's), and shown shifted
// by the presentation camera's distance. v2_tls_rows_max = the rows such a buffer has. The
// parallax follows the presentation camera itself: v2_tls_par_separate makes the tile pass leave
// index 0 uncovered (coverage on) and the flagged-tile pass skip the priority pass, and
// v2_draw_parallax_layer composes one parallax pass alone for the camera v2_tls_par_view.
extern thread_local int             v2_tls_kx_lead;
extern thread_local int             v2_tls_rows_max;
extern thread_local bool            v2_tls_par_separate;
extern thread_local const int*      v2_tls_par_view;

// =====================================================================================================================
// The render passes
// =====================================================================================================================
// V2 rendering functions — called from seg000 and v2 VM.
// With V2_RENDER_FROM_SHADOW: seg000 calls are skipped (v2 VM handles rendering).
void v2_draw_tiles(uint16_t ds_val);
void v2_draw_sprites(uint16_t ds_val);
void v2_draw_flagged_tiles(uint16_t ds_val);
void v2_draw_ui(uint16_t ds_val);
void v2_draw_parallax_layer(uint16_t ds_val, int prio);   // prio 0 = under the tiles, 1 = the priority-1 cells over the sprites
void v2_draw_hud_background(uint16_t ds_val, uint16_t chunk_seg, uint16_t plane_size);
void v2_draw_viewport_chunk(uint16_t chunk_seg, uint16_t plane_size);
// Second (late) sprite layer at the orig sub_1dd9c point: repaints ONLY the
// objects orig's sub_1dd9c would draw — force flag ds:0x9568, pending redraw
// counter byte [obj+0x114D], or the sub_1cdef gate (any of the object's tile
// cells carries render-map bit0, i.e. will be repainted by this sub-frame's
// sub_1c8f1). Everything else keeps its early-layer (sub_1de05-point) pixels
// — that is exactly what the orig page shows (the lift kept the
// pre-165aa position on scroll frames while flames took the post-update one).
void v2_draw_sprites_late(uint16_t ds_val);
// Refresh static intro/menu chunk_bg backup from the current frame.render_buf (call after
// op_13/0x11 menu activation to capture cleared+moved state as new static background).
void v2_chunk_bg_update_from_render();
void v2_draw_hud_item(uint16_t ds_val, uint16_t slot_di, uint16_t item_ax);
void v2_draw_hud_portrait(uint16_t ds_val, uint16_t viking_di, uint16_t portrait_si);
void v2_draw_hud_selector(uint16_t ds_val, uint16_t slot_di);
void v2_draw_hud_healthbar(uint16_t ds_val, uint16_t health_ax, uint16_t viking_bx, uint16_t pos_di);

// =====================================================================================================================
// The display list
// =====================================================================================================================
// The display list of a sub-frame (2026-09-11): one record per object the sprite layers
// drew, in draw order — the early layer (every active object at the sub_1de05 point) and
// the late layer (exactly the objects the sub_1dd9c mirror dispatched, in its order; the
// mirror reports them through v2_late_list_begin/add and v2_draw_sprites_late consumes
// that list instead of re-deriving the pass's decisions from the state after the pass).
// The presenter composes its frames from this list — the same commands, the same order,
// only the positions shifted for the interpolation — never from a re-derivation of what
// the passes decided (the late set is a function of the pass, not of the DS after it).
struct V2DrawCmd {
    uint16_t slot;      // object slot (di)
    uint16_t flags;     // [slot+0x44D] at draw time (type bits 0-2, hflip bit 9)
    int16_t  x, y;      // world position drawn ([slot+0x64D]/[0x74D])
    uint16_t seg, off;  // sprite data segment / 1-based offset
    uint16_t strips;    // [slot+0xC4D] (type 2: strips per plane)
    uint8_t  late;      // 0 = early layer, 1 = late layer
    uint8_t  type;      // flags & SPRF_TYPE
    uint8_t  mand;      // the handler's column-clip mask ANDed into every strip mask (0xFF = no clip;
                        // the 1379/138B (type 2) and 0E92/0E9A (type 4) table byte of the draw's side)
    uint8_t  clip_top;  // strips (type 2: rows, type 4: 2-row units) the handler skipped at the top
    uint8_t  clip_bot;  // ... and at the bottom — the sprite's window clip at draw time
    uint8_t  zero19;    // 0. The record is stored as it lies in memory (the state image's PGLS block, the lockstep's
                        // image, the rewind ring): it has no byte without a value — where the layout would leave a
                        // gap stands a field that is zero (this one and zero30)
    uint32_t epoch;     // page lists: the draw's place in the page's erase order (v2_page_list_draw)
    uint32_t data_off;  // page lists: the record's strip data in the list's arena — its own or shared with the records that
    uint16_t data_len;  // painted the same bytes; data_len 0 = none (a kind without bytes; else the record paints nothing)
    uint16_t zero30;    // 0 (see zero19)
    uint64_t keep[4];   // page lists: the cells this record may show at all — all of them for a draw,
                        // the copied span's live cells for a span copy (v2_page_cells_copy); same
                        // layout as dead
    uint64_t dead[4];   // page lists: the sprite's cells the page has since restored from the background,
                        // relative to the sprite's top-left cell (8 columns x 32 rows: word row >> 3,
                        // bit (row & 7) * 8 + column) — baked by v2_compose_page for the composed list
                        // (a cell outside keep is dead too)
};
// 96 bytes and every one of them a field's: two images of one world are the same bytes (the gaps the layout had at
// +19 and +30 held whatever the stack did, and the images of one world differed there)
static_assert(sizeof(V2DrawCmd) == 96 && std::has_unique_object_representations_v<V2DrawCmd>,
              "V2DrawCmd is stored as it lies in memory: 96 bytes, none of them padding");
// type codes beyond the sprite types 1/2/4: a glyph cell of the text plane (sub_1E0C7 painted
// it at a map cell: x/y = the cell's world position, off = the glyph index, slot = 0xFFFF)
#define V2_CMD_GLYPH 0x80
// ... and a flagged (priority) tile sub_1C8F1 repainted over the sprites of a dirty cell
// (x/y = the cell's world position, off = the tile word, slot = 0xFFFE): the original
// repaints such a tile only where a pass dirtied the cell, so the frame carries exactly
// those repaints, in their order among the sprites and glyphs
#define V2_CMD_FGTILE 0x81
// The pixels of a command are the sprite bytes AS THEY WERE at draw time: the page keeps
// what was painted, the sprite banks may be reloaded underneath (a level or scene change
// re-fills the segments while the old pages are still shown — the vikings would change
// pose, or turn to garbage). Every record names its strip data in the list's arena (type 1:
// 72 bytes, type 4: 288, type 2: 36 x strips, a glyph 72) — each image stands there once, the
// records that painted the same bytes share it; the raster reads that and never the bank.
// Lists are copied with v2_drawlist_copy (records + the used arena only).
// A list holds what was recorded, however much that is: its storage grows with it (put / put_bytes). No record
// and no image is left out for want of room — what a page keeps is what the original's page keeps, and that has
// no count. (A list was 1024 records and 768 KB of images: a page full of live records — the console scene of
// slot 53 has one — lost its oldest records and the span copies it had no room for, with a line in the log.)
struct V2DrawList {
    int n = 0;                      // the records: cmd[0 .. n)
    uint32_t arena_used = 0;        // their strip bytes: arena[0 .. arena_used)
    std::vector<V2DrawCmd> cmd;     // (room for at least n)
    std::vector<uint8_t> arena;     // (room for at least arena_used)
    void put(const V2DrawCmd& c) {
        if ((size_t)n == cmd.size()) cmd.resize(cmd.empty() ? 256 : cmd.size() * 2);
        cmd[(size_t)n++] = c;
    }
    uint32_t put_bytes(const uint8_t* p, uint32_t len) {   // -> where they stand in the arena
        const size_t need = (size_t)arena_used + len;
        if (need > arena.size()) { size_t cap = arena.empty() ? 65536 : arena.size() * 2; if (cap < need) cap = need; arena.resize(cap); }
        memcpy(arena.data() + arena_used, p, len);
        const uint32_t at = arena_used;
        arena_used += len;
        return at;
    }
};
// A page's list is baked at every flip (v2_compose_page): the records with no live cell go, the arena is laid
// out anew. Between two flips it is baked once more when it has grown past these sizes AND doubled since its
// last bake — the dead records of a busy pass do not pile up, and a page of live records is not baked over and
// over.
#define V2_DRAWLIST_TIDY_RECORDS 1024
#define V2_DRAWLIST_TIDY_BYTES (768u * 1024u)
void v2_drawlist_copy(V2DrawList& dst, const V2DrawList& src);
void v2_late_list_begin(void);              // sub_1dd9c mirror: a pass starts (the late set is being decided)
void v2_late_list_add(uint16_t slot);       // sub_1dd9c mirror: this object's type handler ran
// Draw the list's commands in order, command i at world position (pos_x[i], pos_y[i])
// (the caller's interpolated positions; the command's own x/y when nothing moves).
// which: 0 = the sprite commands only, 1 = the glyph commands only, -1 = every command
void v2_draw_list(const V2DrawList& L, const int16_t* pos_x, const int16_t* pos_y, int which = -1);
// v2_render_funcs.cpp: command i of a list rasterised alone at (0, 0) of a w x h bitmap (its
// extent, v2_cmd_extent_of) with a coverage plane — v2_draw_list's raster minus the frame clip
void v2_raster_cmd_bitmap(const V2DrawList& L, int i, uint8_t* px, uint8_t* cov, int w, int h);
void v2_raster_cmd_bitmap(const V2DrawCmd& c, const uint8_t* arena, uint8_t* px, uint8_t* cov, int w, int h);
void v2_cmd_extent_of(const V2DrawCmd& c, int* w, int* h);
// v2_render_funcs.cpp: the shake fold of the DS's camera — x_eff - viewport per axis, the whole
// pixels the sprite raster subtracts beyond the viewport (v2_draw_list: world - x_eff)
void v2_camera_shake(const GameState& g, int* dx, int* dy);

// =====================================================================================================================
// The page lists and the background VGA
// =====================================================================================================================
// The PAGE lists (2026-09-11): what each of the orig's three VGA pages (roles 0 / 0x34 /
// 0x68, ds:92F7/92F9/92FB) currently holds in sprites — every draw command painted on it,
// in draw order, each minus the CELLS the page has restored from the background since.
// The orig erases by cell, never by object: sub_1DE05 pass 1 marks the OLD rect of an object
// with [114E] != 0 (fs OR 3), the sprite handlers mark their cells at draw time, sub_1E16D
// marks the glyph cells, and pass 2 of the next sub_1DE05 copies the background page over
// EVERY bit-0 cell of the window on page [92F7] (sub_1C8F1 clears bit 0 at the end of each
// pass). So a frame change whose OLD latch lags leaves the previous frame's pixels under the
// new one, an object drawn without an erase count stays where it was, a box erases the
// sprites under it and the scan repaints them — all of it per cell. Maintained by the pass
// mirrors alone:
//   sub_1DE05 pass 2 (v2_bg_latch_1de05): each restored span on page [92F7] →
//     v2_page_list_erase_cells(page, fs offset of the first cell, count): the cells' erase
//     epoch advances; a command drawn before it loses those cells (its dead mask);
//   sub_1DD9C (v2_late_sprites_1dd9c): every object it dispatches is drawn on page [92F9]
//     → v2_page_list_draw(page, cmd): appended with the next epoch, the slot's earlier
//     commands stay (their surviving pixels are the orig's residue) until their cells die;
//   sub_1DF6A part 2 (page rotation): the new background page [92FB] gets the clean
//     background copied into every cell with render-map bit 1 — every sprite handler ORs 3
//     into its cells at draw time and only pass 2 clears bit 1, so the page loses all its
//     sprites → v2_page_list_clear(page);
//   sub_16880 (level transition, clears the VGA) → v2_page_lists_clear_all().
// The frame of a flip is the composition of the shown page: tiles from the map at the
// camera, the page's commands in their order with the dead cells skipped, the flagged
// tiles, the UI (v2_compose_page, called by the sub_16775 mirror right before it publishes;
// it bakes the dead masks and drops the commands with no live cell left) — the same list
// the presenter gets.
// tag: the writer's name for the debug trace (V2_PL_ERASE_TRACE=<from>-<to>: every erase of the
// game-frame range as "V2-PLE f<frame> <tag> page=.. fs=.. n=.. epoch=..")
void v2_page_list_erase_cells(uint16_t page, uint16_t fs_off, int ncells, const char* tag = "");
// tiles painted over every page at once (the scroll-in row sub_16DC1 + its copies sub_171DC,
// the scroll-in column sub_16DD9 + sub_1712B, the full fill of sub_11439): the cells at
// fs_off, fs_off + step, ... die on all three pages
void v2_page_lists_erase_cells_all(uint16_t fs_off, int ncells, uint16_t step, const char* tag = "");
// The page's TILES are page state too: each page holds, per cell, the tile word last painted
// there (pages.tile: 0xFFFF = never painted since the level's fill → the map's word at
// composition, 0xFFFE = black, the VGA wiped by sub_16880 and not painted since). Painters:
//   sub_16DC1 / sub_16DD9 (a row / column of tiles onto the draw page, copied onto the other
//     two by sub_171DC / sub_1712B) → v2_page_tile_set_all(fs_off, word) per cell;
//   sub_1406d (an animated-tile quadrant onto [92F9] and [92FB]) → v2_page_tile_set(page, ..);
//   the span copies — sub_1DE05 pass 2 (background page → [92F7]) and sub_1DF6A part 2 (the
//     page rotation, [92F9] → [92FB] at the render-map's bit-1 cells) → v2_page_cells_copy:
//     the destination cells die, the SOURCE page's content moves in — its tile words and its
//     commands' pixels in those cells (copies restricted to the span; a sprite the background
//     page had baked in travels on, as on the VGA);
//   sub_16880 → v2_page_lists_black(): every cell black, every list empty.
// Glyphs are page content as well: sub_1E0C7 paints each text cell at a MAP cell of [92F9]
// (the tile window's column + [257F], row + [2581]) — v2_page_list_glyph records a
// V2_CMD_GLYPH command there; the composition draws them after the flagged tiles, as the
// pass does (1E0C7 runs after 1C8F1), and v2_draw_ui then paints only the CJK overlay.
// A pass's span copies are one batch (nothing else touches the pages between the spans of
// sub_1DE05 pass 2 or of sub_1DF6A part 2): begin names the pages, every span kills its
// destination cells and moves the tile words, end appends ONE copy per source record with
// pixels in any of the spans (keep = those cells) — instead of a copy per span per record.
// fs_off = the render-map offset of the span's first cell, (map_col, map_row) its map cell, fs = the render map
void v2_page_cells_copy_begin(uint16_t dst, uint16_t src, const char* tag = "");
struct V2Seg;   // engine/memory.h: the render map's segment
void v2_page_cells_copy_span(uint16_t fs_off, int ncells, int map_col, int map_row, const V2Seg& fs);
void v2_page_cells_copy_end(void);
void v2_page_tile_set(uint16_t page, uint16_t fs_off, uint16_t word);
void v2_page_tile_set_all(uint16_t fs_off, uint16_t word);
void v2_page_lists_black(void);
// the state image (app/state_image.cpp v2_state_blocks, 2026-10-08): the three pages' tile words as one
// block, and the record drop a restore performs (the pages' sprite images are not in the image)
uint8_t* v2_page_tile_words(uint32_t* size);
uint8_t* v2_page_cell_epochs(uint32_t* size);   // the cells' erase epochs of the three pages ("PGCE")
void v2_page_lists_drop_records(void);
// ... and the records as a variable-length block ("PGLS": per page n, arena_used, the records,
// the used arena): the pages' sprites restored exactly; deserialize = false when the block is
// not of this build's shape (nothing written then)
void v2_page_lists_serialize(std::vector<uint8_t>& out);
bool v2_page_lists_check(const uint8_t* img, uint32_t len);         // the block's shape, nothing written
bool v2_page_lists_deserialize(const uint8_t* img, uint32_t len);
// The BACKGROUND VGA (2026-09-12): the tile layer of a frame is what the VGA memory holds,
// read out the way the CRTC does. The pages are not rows of map cells: each page's rows sit
// at a 42-byte phase inside the 0x56 pitch, a tile row is painted at LUT_PAGE_ROW[row] plus
// a column term and the window is the linear span of bytes from the CRTC start (sub_16775:
// LUT_SUBROW + LUT_PAGE_ROW + (x >> 2) + 8), 80 bytes per line across pitch boundaries and
// through the ring — so the first flip of a level shows the fill's rows where the fill put
// them and, below them, whatever the memory held: the 0x00 of the clear, or a previous
// scene's picture and a previous level's tiles where sub_16880 (the port's half wipe) did not
// reach — exactly like the original. A second pixel plane of the shadow VGA, video.bg,
// receives only the BACKGROUND writers: the tile painter (the sub_1689E mirror), the picture
// chunks of sub_10cd8 (video.bg_writer set around them, checked in v2_vga_w), the span copies
// and the fills — never the sprite engines, the glyphs or the flagged-tile repaint, which stay
// commands on top. The composition reads the window out of it — byte crtc + y * 0x56 +
// ((pan + x) >> 2), plane (pan + x) & 3 — over columns 0..319: the window starts at the
// camera's left edge, which is frame column 0 in every width (the map-based pass
// stays for the wings of a wide frame; index 0 stays transparent over the parallax layer).
// The presenter carries a copy in its snapshot and derives its interpolated camera's CRTC
// start with the same formula (v2_crtc_for_camera).
// (The plane is the engine's V2Video::bg, below, with the mark that a background writer paints.)
extern thread_local const uint8_t* v2_tls_vga_bg;         // the presenter's copy
// the CRTC start + pel pan sub_16775 computes for the state's camera (shadow-side formula)
void v2_crtc_for_camera(const GameState& g, uint32_t* crtc, uint8_t* pan);
void v2_page_list_glyph(uint16_t page, int16_t x, int16_t y, uint16_t glyph_index);
void v2_page_list_fgtile(uint16_t page, int16_t x, int16_t y, uint16_t tile_word);   // sub_1C8F1's repaint of a dirty flagged cell
// the flagged tiles come from the page's V2_CMD_FGTILE commands: v2_draw_flagged_tiles paints only
// the parallax layer's priority pass (a console rule) and skips the map's bit-3 tiles
extern thread_local bool v2_tls_fg_from_page;
void v2_page_list_draw(uint16_t page, const V2DrawCmd& cmd);
// the composition's tile words: the composed page's per-cell array (index = render-map word)
// on the game thread (the engine's V2Pages::tile_override, below), the snapshot's copy on the presenter
// (thread-local); nullptr = the map
extern thread_local const uint16_t* v2_tls_tile_ovr;
// the text cells come from the page's glyph commands: v2_draw_ui paints only the CJK overlay
extern thread_local bool v2_tls_ui_cells_from_page;
// the CJK text items (app/locale.h) of a presenter pass: the list as its snapshot's flip had it,
// beside that flip's cells — V2_TEXT_ITEMS of them. A presenter pass (v2_tls_presenter) paints
// these and never looks at the game's list; nullptr there = no items.
struct V2TextItem;
extern thread_local const V2TextItem* v2_tls_text_items;
void v2_page_list_clear(uint16_t page);
void v2_page_lists_clear_all(void);
void v2_compose_page(uint16_t ds_val, uint16_t page);
// debug: V2_PAGELIST_TRACE=<hex slot> — every page-list event of that slot (erase / draw /
// clear) and its record at each flip's composition, plus the DS fields the pass mirrors
// saw ([114D]/[114E], CUR/OLD, sprite offset, the page words) — lines "V2-PL f<frame> ..."
bool v2_pl_trace_on(int slot);

// =====================================================================================================================
// The strip sprites
// =====================================================================================================================
// The STRIP sprites (2026-10-08). The presentation camera (CAMERA SMOOTH) shows up to CAM_LEASH px
// past the engine's own window on either side; the page holds nothing the original would show
// there — the engine draws no sprite outside its window (the handlers' edge gates) and cuts the
// ones crossing its edge (the record's mand / clip_top / clip_bot), and what its pages keep past
// the window is residue the original never shows. So the frame is composed as: inside the
// engine's window the page's records (clip 1 — the engine's page, exact), outside it the sprites
// the engine WOULD draw with its camera there (clip 2): at every flip the game thread records
// every active sprite near the window — the early pass's enumeration (bit 15 set, bits 13-14
// clear, types 1 / 2 / 4, a bank), its position and a copy of its strip bytes, no clip — into
// pages.frame_strip (pure reads of the DS; none of the handlers' DS effects), the snapshot carries
// it, and the presenter rasterises those commands whole and draws them where the window is not.
// A sprite partly inside the window is thus the record inside and the same bytes outside — one
// picture. The flat path (SUBPIXEL off; the camera is the engine's there) ignores the strip.
// The strip is a list like a page's (V2DrawList): a record and its bytes for every such sprite — at most one per
// object slot. (The game thread's is the engine's V2Pages::frame_strip, below, filled at the flip.)
void v2_strip_record(const GameState& g);      // fill it from the state: the active sprites within 64 px of the window

// =====================================================================================================================
// The shadow VGA and its DAC
// =====================================================================================================================
// The exact VGA model: every original VGA writer replayed into a flat buffer by the original's own address streams
// (the real hardware is address-anchored: pixels stay at their byte address, the CRTC window and the band renderers
// move around them). Layout identical to the original side's drawBuffer: linear = vga_byte_addr * 4 + plane.
// A second plane marks the bytes a migrated v2 writer produced — the parity checker compares only those.
// (The planes are the engine's V2Video, below.)
// The writers the mirrors of other files call: one glyph pixel, the three sprite engines (type 1: 8 wide, 72
// bytes; type 4: 16 wide, units of 2 rows; type 2: 32 wide, rows), the span copy (the orig REP MOVSB class; the
// coverage travels with the data) and the span fill (the REP STOSB class).
void v2_vga_glyph_px(uint32_t addr, uint32_t plane, uint8_t val);
void v2_vga_sprite8(const uint8_t* src72, uint16_t di, int pan, int hflip, uint8_t mask_and);
void v2_vga_sprite16_type4(const uint8_t* g0, uint16_t di0, int pan, int hflip, uint8_t mask_and, int units, uint16_t skip_tail);
void v2_vga_sprite32_type2(const uint8_t* g0, uint16_t di0, int pan, int hflip, uint8_t mask_and, int rows, uint16_t skip_tail);
void v2_vga_copy_span(uint16_t dst, uint16_t src, uint16_t nbytes);
void v2_vga_fill_span(uint16_t dst, uint32_t nbytes, uint8_t val);
// The visible 320x176 window of the shadow VGA, unfolded like the real CRTC does (the pair of v2_fetch_orig_page):
// rows from the CRTC start of the last flip, pitch 0x56, linear = (crtc + y * 0x56) * 4 + pan.
int v2_vga_fetch_page(uint8_t* out, uint32_t count);

// the CRTC readout of a shadow-VGA plane (v2_vga_bg_readout's addressing: byte crtc + y * 0x56 +
// ((pan + x) >> 2), plane (pan + x) & 3, the 64K wrap) into columns 0..319 of a buffer of stride fbw
void v2_vga_readout(uint8_t* buf, int fbw, int rows, const uint8_t* plane, uint32_t crtc, uint8_t pan, bool par_on);
// The parity check against the real drawBuffer, covered bytes only (env V2_VGAPARITY, called from the verify):
// returns the number of differing bytes and logs the first few; v2_vga_parity_hud = those in the HUD region
// (addr < 0x1600).
int v2_vga_parity_check(const uint8_t* real_drawbuffer, int log_limit);
extern int v2_vga_parity_hud;

// The DAC published to the presenter: at the frame's swap and at every palette dispatch tick of
// v2_render_callback — the DOS DAC changes mid-frame, and the presenter shows each phase. Takes
// v2_display_mutex: the presenter copies the palette under it (the swap publishes with the lock it holds).
void v2_publish_dac_palette(void);

// =====================================================================================================================
// The engine's parts of this module (engine/engine.h): the frame the game thread composes, the pages' lists, the
// shadow VGA with its DAC. Plain objects an engine names — g.eng.frame, g.eng.pages, g.eng.video.
// =====================================================================================================================
struct V2Frame {
    // V2 rendering buffer — single persistent buffer, like drawBuffer in the original.
    // Game thread writes, v2_swap_render_buf copies to v2_display_buf for render thread.
    uint8_t render_buf[V2_FB_MAX_W*240];   // UX stage 9: 240 rows (224 shown on an LVX_TALL224 level)
    // HUD buffer — rendered independently from game data, 320x64
    // Screen rows 176-239 (VGA split screen: always from VGA address 0)
    uint8_t hud_buf[320*64];
    // Static intro/menu chunk pixels backup. Orig keeps static chunk pixels in VGA
    // across frames, dirty-rect (sub_1de05) erases sprite trails by redrawing tiles
    // (which in intro have empty content, effectively reverting to chunk pixels via
    // CRTC page persistence). v2 single-buffer architecture lacks page-flip — so we
    // save chunk pixels at load time and restore each frame in v2_draw_tiles for
    // intro flag levels (= semantic equivalent of "tile redraw + chunk persistence").
    // On op_13/0x11 (menu activation) backup is updated to match cleared+moved state.
    uint8_t chunk_bg_backup[320*176];
    // The backup of the static intro / menu chunk pixels (restored each frame in v2_draw_tiles on the intro-flag
    // levels) is valid; the level loader clears it — the old level's pixels must not be restored against the new
    // palette.
    bool chunk_bg_valid = false;
    bool last_frame_tiles = false;   // the last v2_draw_tiles took the tile path (not a chunk screen)
    // When true, v2 VM is executing its frame — rendering calls proceed.
    // When false (seg000 hooks), rendering calls are skipped.
    bool vm_in_frame = false;
    bool compose_at_flip = false;    // true while v2_compose_page runs: the layer gates admit it outside a frame (blocking loops)
    // The segments a pass of the game thread paints from — the render map, the tile graphics, the masks — as the
    // original addresses them: from the segment on, its allocation and behind that what lies there (engine/memory.h
    // v2_far_read; a segment that lies whole in one buffer is read in place). Filled by the pass that asks.
    uint8_t fs_window[V2_SNAP_FS_SIZE], tgfx_window[V2_SNAP_TGFX_SIZE], gsm_window[V2_SNAP_GSM_SIZE];
};

// The arena of a page's list holds each image ONCE. Records that painted the same bytes — an object repainted
// where it stands, a span copied from page to page, a frame of a looping animation come round again — share
// them: their data_off / data_len name one range. (Every record used to carry a copy of its own. The last scene
// of the intro and the console interludes, with their hundreds of span copies, filled the arena; a record it had
// no room for kept no bytes and was painted from the live bank — by the presenter, from whatever the bank held
// by then.) An index beside each list finds an image by its bytes. It is laid out anew with the arena (the
// compaction) and is no part of the list: a list is copied, saved and restored without it.
struct V2BlobIndex {
    struct Entry { uint32_t hash, off, len; };   // len 0 = free
    std::vector<Entry> e;                        // a power of two of slots, at most three quarters taken: it grows with the images
    size_t n = 0;
    void clear() { e.assign(e.empty() ? 4096 : e.size(), Entry{0, 0, 0}); n = 0; }
    static uint32_t hash_of(const uint8_t* p, uint32_t len) {
        uint32_t h = 2166136261u;
        for (uint32_t i = 0; i < len; i++) { h ^= p[i]; h *= 16777619u; }
        return h;
    }
    // the offset of the range of `arena` that holds these bytes, or -1
    long find(const uint8_t* arena, const uint8_t* p, uint32_t len, uint32_t h) const {
        if (e.empty()) return -1;
        const size_t mask = e.size() - 1;
        for (size_t i = h & mask; ; i = (i + 1) & mask) {
            const Entry& x = e[i];
            if (!x.len) return -1;
            if (x.hash == h && x.len == len && memcmp(arena + x.off, p, len) == 0) return (long)x.off;
        }
    }
    void place(const Entry& x) {
        const size_t mask = e.size() - 1;
        for (size_t i = x.hash & mask; ; i = (i + 1) & mask)
            if (!e[i].len) { e[i] = x; return; }
    }
    void add(uint32_t h, uint32_t off, uint32_t len) {
        if (e.empty()) clear();
        if ((n + 1) * 4 > e.size() * 3) {        // three quarters taken: twice the slots, every image placed anew
            std::vector<Entry> old;
            old.swap(e);
            e.assign(old.size() * 2, Entry{0, 0, 0});
            for (const Entry& x : old) if (x.len) place(x);
        }
        place(Entry{h, off, len});
        n++;
    }
};
// the batch of one pass's span copies: pages, the kill epoch, the spans
struct V2CopySpan { uint32_t w0; int n, col, row; };
struct V2CopyBatch {
    uint16_t dst = 0, src = 0; int di = 0, si = 0; uint32_t epoch = 0; const char* tag = ""; bool on = false;
    std::vector<V2CopySpan> span;   // (every span of the pass: the list grows with them)
};
struct V2Pages {
    // The page lists: the sprites each of the three VGA pages holds, as the pass mirrors put them there and took
    // them away. Page role values 0 / 0x34 / 0x68.
    V2DrawList list[3];
    V2BlobIndex blobs[3];
    int baked_n[3] = {0, 0, 0};              // the records and the image bytes each page's list held after its last bake
    uint32_t baked_bytes[3] = {0, 0, 0};
    // The cells' erase epochs per page, indexed by the render-map word of the cell (fs offset
    // LUT_ROW[row] + col * 2, halved — the same offsets the pass mirrors scan). A command is
    // dead in a cell whose epoch is newer than the command's own.
    uint32_t cell_epoch[3][32768];
    uint32_t epoch = 1;
    // The pages' tile words: per cell the word last painted there; 0xFFFF = the
    // map's word (never painted since the fill), 0xFFFE = black (wiped, unpainted).
    uint16_t tile[3][32768];
    bool tile_init = false;
    V2CopyBatch copy;
    V2DrawList frame_draws;                  // the game thread's list of the sub-frame being composed
    // The late set of the current pass, reported by the sub_1dd9c mirror (v2_late_sprites_1dd9c)
    // in its dispatch order: v2_draw_sprites_late draws exactly these slots. Valid from the
    // mirror's begin until the late layer consumed it; without a report (test mode's phase
    // order) the late layer falls back to its gate re-derivation.
    uint16_t late_slots[128];
    int      late_n = 0;
    bool     late_valid = false;
    V2DrawList frame_strip;                  // the strip sprites of the flip (v2_compose_page)
    const uint16_t* tile_override = nullptr; // the composed page's tile words (game thread); nullptr = the map
    V2Pages() { memset(cell_epoch, 0, sizeof cell_epoch); memset(tile, 0, sizeof tile); memset(late_slots, 0, sizeof late_slots); }
};

struct V2Video {
    uint8_t vga[65536 * 4];          // the shadow VGA: linear = vga_byte_addr * 4 + plane
    uint8_t cov[65536 * 4];          // 1 = written by a migrated v2 writer
    uint8_t bg[65536 * 4];           // the background VGA: the tile layer's plane (above)
    bool    bg_writer;               // true while a background writer paints
    // The CRTC start of the last flip and its pel pan — published by the sub_16775 mirror (the shadow-side formula).
    uint32_t crtc;
    uint8_t  pan;
    // v2 shadow DAC: exact VGA DAC state maintained by the v2 mirrors
    // of the orig OUT 3C8/3C9 sites (6-bit values; published <<2 by v2_swap_render_buf).
    uint8_t dac[768];
};
