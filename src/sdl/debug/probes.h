// probes.h — what probes.cpp gives the other files: debug probes: the write ring, the hardware watchpoint, the flip
// ring, the object trace — and what its neighbours by subject give: probes_frame.cpp, probes_ladder.cpp,
// probes_level.cpp (the probes taken out of the engine's functions; the lists are at the end of this file).
#pragma once
#include <cstdint>
#include "engine/memory.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"

struct V2VM;   // the script VM's state (engine/vm_gen.h): the probes of the opcode handlers take it by reference
struct V2LvxEntry;   // an LVX slot's record (v2_lvx.h)

// The per-address write ring of the instrumented diagnostic addresses, and the command-queue log's entry of the
// original's side (the ADD word_2A66F sites).
void v2_log_write_ring(uint16_t addr, uint16_t old_val, uint16_t new_val, bool is_shadow, const char* src);
void v2_cmdq_log_orig(int cmd, uint16_t wr_before, int step);

// The ring of one object's draw decisions on both sides — the traced object's index (env
// V2_OBJTRACE_DI; 0xFFFF = off) and a record.
extern int v2_objtrace_di;
void v2_objtrace(const char* tag, int a, int b, int c, int d);
// The flip ring's dump at exit: page flips and sub_10130 entries.
void v2_flipring_dump(void);
// The hardware watchpoint of the writer hunts (Linux; no-ops elsewhere): arm it on a byte, drain its samples.
void v2_hw_wp_arm(uint8_t* ptr, const char* label);
void v2_hw_wp_drain();

// Ring: per-sub-frame trace of one object's draw decisions on BOTH
// sides. Writers: orig sub_1dd9c head (gate path), orig type-2 renderer entry,
// v2 draw_sprites layers. Dumped on the first hard events (event-based).
struct V2ObjTrace { uint32_t seq; char tag[12]; int16_t a, b, c, d; };
// Helper macros: instrument byte writes to ds:0x91A4 — the ALT key's byte of the state `st` (a GameState, or the
// view of an image), with the write's line in the ring
#define V2_WRITE_91A4_SHAD(st, val, src) do { \
    uint8_t _v = (val); \
    v2_log_write_ring(DS_KEY_ALT, (st).key_alt_b(), _v, true, src); \
    (st).key_alt_b(_v); \
} while(0)

// ---------------------------------------------------------------------------------------------------------------------
// Between the engine's files
// ---------------------------------------------------------------------------------------------------------------------
extern V2ObjTrace v2_objtrace_ring[256];
extern uint32_t v2_objtrace_n;
void v2_pixwatch_stage(const char* stage);
void v2_trace_object_env_init();
void v2_dump_write_ring(const char* reason);
bool v2_chunk_trace_on();   // V2_CHUNK_TRACE names a file: the readers' loads are noted
void v2_chunk_trace_note(char kind, uint16_t chunk_id, const uint8_t* dest, uint32_t size, void* ra, int32_t ds_off = -1);
void v2_pl_trace_ds(const char* where, const GameState& g, int slot);
void v2_content_miss_report(const char* kind, GameState& g, uint16_t cls, uint16_t chunk, uint16_t spawn_idx);
void v2_flipring_push(uint8_t tag, uint16_t frame, uint16_t a39c, uint16_t lv, void* caller);
void v2_content_sweep_tick(GameState& g);
bool v2_dbg_dump_frame_ppm(const char* fn);
void v2_hw_wp_arm_ds(uint16_t offset);

// ---------------------------------------------------------------------------------------------------------------------
// invariants.cpp — the mirror's own invariants (every build; the listeners of the frame's end: debug/watch.cpp)
// ---------------------------------------------------------------------------------------------------------------------
void v2_vm_verify_object_consistency(GameState& g);   // #5: bounds not inverted, sub-sprite ranges valid
void v2_vm_verify_page_state(GameState& g);           // #6: the page words hold a page base
void v2_vm_verify_object_refs(GameState& g);          // #9: partner and parent point at living objects

// ---------------------------------------------------------------------------------------------------------------------
// probes_frame.cpp — the listeners of the frame's begin (debug/watch.cpp, v2_watch_frame_begin), then the probes
// out of the frame loop's other functions (engine/loop.cpp)
// ---------------------------------------------------------------------------------------------------------------------
void v2_probe_hw_wp_channel(void);     // V2_WP_DS / V2_WP_SHADOW=<hex offset>: arm the hardware watchpoint once, drain its samples
void v2_probe_phase_log(void);         // V2_PHASE_LOG=1: the frame counter and the phase-defining DS words every 50 frames
void v2_probe_gs_roundtrip(void);      // V2_GS_ROUNDTRIP=1: DS -> typed struct -> DS' identity (+ V2_GS_DUMP_DS / _TEXT / _FRAME)
void v2_probe_gs_invariants(void);     // every frame: the page roles are a permutation, the command cursors are ordered
void v2_probe_flip_wait(GameState& g);   // V2_FLIPTRACE: every vsync wait with the counter it enters with
void v2_probe_transition_entry(GameState& g, uint16_t buttons);   // the first ten level transitions
void v2_probe_wait_begin(GameState& g);                           // V2_SNAP_WAIT: the frame the first wait for a button shows
void v2_probe_cmdq_post_vm(void);   // V2_CMDQ_LOG=1: the command queue pointers of both worlds at the post-VM phase
void v2_probe_loop_tick(const char* site);   // V2_DRAIN_LOG: a blocking loop's tick and its site
void v2_probe_101be_viking_switch(GameState& g);   // the viking switch loop's call of sub_101be: the enable mask and the timers (first 300 passes)

// ---------------------------------------------------------------------------------------------------------------------
// probes_level.cpp — V2_PW_TRACE, V2_NEXTLVL_TRACE
// ---------------------------------------------------------------------------------------------------------------------
void v2_probe_pw_frame(void);          // the frame's begin: every change of the password characters and of the selector
void v2_probe_pw_verify(uint16_t pw0, uint16_t pw1, uint16_t pw2, uint16_t pw3);   // op D3: the characters it verifies
bool v2_probe_nextlvl_armed(void);     // V2_NEXTLVL_TRACE=1
void v2_probe_nextlvl_write(uint16_t obj, uint16_t pc, uint16_t addr, uint16_t val, const GameState& g);   // a VM store
void v2_probe_pwd_table(GameState& g);   // V2_PWD_DUMP=1: the password table as chunk 2 gave it (out of engine/memory.cpp)

// ---------------------------------------------------------------------------------------------------------------------
// probes_ladder.cpp — V2_LADDER_TRACE, V2_LADDER_SNAP
// ---------------------------------------------------------------------------------------------------------------------
void v2_probe_ladder_req4(int site);                               // a palette-write request raised at site 1..4
void v2_probe_ladder_vsync(GameState& g, uint16_t pal_mode);         // the vsync mirror dispatches on the request
void v2_probe_ladder_publish(void);                                // the DAC is published to the presenter
void v2_probe_ladder_cycle_enable(GameState& g);                     // sub_101be: the enable mask changed
void v2_probe_ladder_cycle_rot(GameState& g, int16_t si, uint8_t cur_idx, uint8_t end_idx);   // sub_101be: slot si rotates
void v2_probe_ladder_snap(void);                                   // the frame's begin: V2_LADDER_SNAP's frames
void v2_probe_ladder_frame(void);                                  // the frame's begin: the LUT, the pixel count, the DAC window

// ---------------------------------------------------------------------------------------------------------------------
// probes_hud.cpp — out of engine/hud.cpp: the blink gate of sub_10813
// ---------------------------------------------------------------------------------------------------------------------
void v2_probe_blink_entry(GameState& g, uint8_t flag_9a, uint16_t active);   // V2_10813_LOG=1: the entry state of the blink gate
void v2_probe_blink_pre(GameState& g, uint8_t flag_9a, uint16_t active, uint16_t prev);   // the first ten passes of the gate on level 2Bh
void v2_probe_blink_on_screen(GameState& g, uint8_t flag_9a, uint16_t active, uint16_t prev);   // the first five passes with the active viking on screen
void v2_probe_blink_hide(GameState& g, uint16_t sub_di);   // the hide half of the blink writing into 117Dh..1181h (first five)
void v2_probe_blink_show(GameState& g, uint16_t sub_di);   // the show half (first five)

// ---------------------------------------------------------------------------------------------------------------------
// probes_vm.cpp — out of engine/vm_ops*.cpp: the opcode handlers' one-off traces
// ---------------------------------------------------------------------------------------------------------------------
void v2_probe_op_0f(V2VM& vm);   // op 0F: the first ten exits with the transition flag
void v2_probe_es_jump(V2VM& vm);   // the simple jump: a pc of C000h and above (first five)
void v2_probe_text_ptr(uint16_t out_mode, uint16_t result, uint16_t seg001_off, uint16_t text_ptr);   // V2_CH_TRACE: the text pointer the channel dispatch stores
void v2_probe_text_box(V2VM& vm, uint16_t text_ptr, uint16_t w, uint16_t h);   // V2_CMDQ_LOG=1: the text record of a box and its size
void v2_probe_prio_append(V2VM& vm, uint16_t idx376, uint16_t di_new);   // the priority queue: the first 200 appends
void v2_probe_prio_skip(V2VM& vm, uint16_t di_new);   // the priority queue: the first 200 spawns that append nothing
void v2_probe_op_57(V2VM& vm, uint16_t addr);   // op 57: stores into 3E4h..413h (first 500) and into 302h / 304h
// (out of engine/vm_collision.cpp)
void v2_probe_tile_search_match(V2VM& vm, uint16_t si, uint16_t y_start, uint8_t al, uint8_t fval, uint16_t filter_si,
                                uint16_t si_div16, uint16_t di_div16);   // the tile search's first match: the tile of both sides (test mode)
void v2_probe_y_snap_tile(V2VM& vm, int16_t ax, uint16_t di);   // sub_15972 on object 0 (first 30)
void v2_probe_y_snap_obj(V2VM& vm, int16_t ax_dir, uint16_t si_partner, uint16_t di);   // sub_15DA8 on object 0 (first 30)
uint16_t v2_probe_coll_step_begin(GameState& g, uint16_t obj_si);   // the collision VM: object 0's Y before an instruction
void v2_probe_coll_step_end(uint16_t y_pre, GameState& g, uint16_t obj_si, uint8_t opcode, uint16_t pc_before);   // ... and the line when it moved (first 30)
// (out of engine/vm_core.cpp and engine/vm_anim.cpp)
void v2_probe_obj_trace(V2VM& vm, uint8_t opcode, uint16_t pc_before, uint16_t acc_before);   // V2_TRACE_OBJECT=<hex>: an instruction of the traced object
void v2_probe_anim_frame_entry(V2VM& vm, uint16_t anim_bx, uint16_t di);   // object 0 enters an anim frame whose first byte is no command (once)

// ---------------------------------------------------------------------------------------------------------------------
// probes_text.cpp — out of engine/text.cpp: glyph and text pointer traces, the command loop's queue pointers
// ---------------------------------------------------------------------------------------------------------------------
void v2_probe_glyph_put(uint16_t addr, uint8_t ch, uint16_t si_col, uint16_t di_row, uint16_t row_off);   // sub_1241e: a glyph stored at 8200h..82FFh
void v2_probe_text_lookup(uint16_t ax, uint16_t si, uint16_t text_off);   // sub_12515: every text pointer lookup
void v2_probe_glyph_list_clear(GameState& g);   // sub_12816: every clear of the glyph list
void v2_probe_cmd_loop(GameState& g, uint16_t bx_read, uint16_t bx_write, uint16_t cmd_type);   // sub_1086f: the queue pointers of the mirror and of the original at every command

// ---------------------------------------------------------------------------------------------------------------------
// probes_input.cpp — out of engine/input.cpp: V2_INPUT_LOG
// ---------------------------------------------------------------------------------------------------------------------
void v2_probe_input_read(GameState& g, uint16_t ax, uint16_t prev, uint16_t new_kd);   // V2_INPUT_LOG=1: the words a read produced and what fed them

// ---------------------------------------------------------------------------------------------------------------------
// probes_camera.cpp — out of engine/camera.cpp: V2_LVX_TRACE, sub_173c7's build, the scroll movers' marks
// ---------------------------------------------------------------------------------------------------------------------
void v2_probe_lvx_scroll_limits(GameState& g, uint16_t fl, const V2LvxEntry* lx, uint16_t width, uint16_t height);   // V2_LVX_TRACE: the scroll limits of a level
void v2_probe_173c7_dims(GameState& g, uint16_t cols);   // sub_173c7: the map dimensions of every tile level
void v2_probe_173c7_gscopy(uint16_t di_dest);   // sub_173c7: where the GS copy lands
void v2_probe_scroll_mark_left(void);   // V2_VGAPARITY: a mark before the scroll mover (first 200)
void v2_probe_scroll_mark_right(void);   // V2_VGAPARITY: a mark before the scroll mover (first 200)
void v2_probe_scroll_mark_top(void);   // V2_VGAPARITY: a mark before the scroll mover (first 200)
void v2_probe_scroll_mark_bottom(void);   // V2_VGAPARITY: a mark before the scroll mover (first 200)

// ---------------------------------------------------------------------------------------------------------------------
// probes_load.cpp — out of engine/level.cpp: the picture chunks, the sprite banks, sub_12ce4
// ---------------------------------------------------------------------------------------------------------------------
void v2_probe_chunk_blit(GameState& g, uint16_t ax, uint16_t di, uint16_t plane_size, uint16_t chunk_seg);   // V2_FLIP_DUMP: every raw picture chunk the game shows
void v2_probe_sprite_seg(uint16_t spr_seg);   // sub_1167a: the sprite segment changed
void v2_probe_sprite_bank(uint16_t chunk_id, uint16_t bx, uint32_t dest_sz);   // V2_SPRITE_TRACE=<file>: a sprite bank's record for the sprite-usage trace
void v2_probe_sprite_init(uint16_t chunk_id, uint16_t bx, uint32_t dest_sz);   // sub_1167a: every sprite bank loaded
void v2_probe_health_init(GameState& g);   // sub_12ce4: the first eight calls
// (out of engine/resources.cpp: the trace of a decompression, armed around chunk 1AAh's)
extern bool v2_probe_lzss_on;
void v2_probe_lzss_start(uint16_t decompressed_size, const uint8_t* src);
void v2_probe_lzss_lit(uint16_t si, uint8_t val, uint16_t di, uint16_t bx);
void v2_probe_lzss_ref(uint16_t si, uint16_t ref, uint16_t offset, uint16_t length, uint16_t di, uint16_t bx, uint8_t ring_at_offset);
void v2_probe_lzss_chunk_begin(uint16_t chunk_id, uint16_t decompressed_size, uint32_t compressed_size, bool use_fs_temp);
void v2_probe_lzss_chunk_end(uint16_t chunk_id, uint16_t es, uint16_t di, const GameState& g);

// ---------------------------------------------------------------------------------------------------------------------
// probes_vik.cpp — V2_VIK_DBG: the viking slots, the spawns, the game mode init
// ---------------------------------------------------------------------------------------------------------------------
void v2_probe_vik_mode_init(GameState& g, uint16_t mode);   // V2_VIK_DBG=1: the game mode init of a level
void v2_probe_vik_spawn_denied(GameState& g, uint16_t type, uint16_t spawn_idx, uint16_t flags, const char* outcome);   // V2_VIK_DBG=1: sub_13809 denied (GATE-DENY, TABLE-FULL)
void v2_probe_vik_spawn_slot(GameState& g, uint16_t type, uint16_t spawn_idx, uint16_t flags, uint16_t slot);   // V2_VIK_DBG=1: sub_13809 found a slot
void v2_probe_vik_spawn_failed(uint16_t type, const char* outcome);   // V2_VIK_DBG=1: sub_13809 failed after the slot (TEMPLATE-FAIL, SUBALLOC-FAIL)
void v2_probe_vik_slots(GameState& g);   // V2_VIK_DBG=1 (every 16 frames) / 2 (every frame) / 3 (every slot): the viking slots

// ---------------------------------------------------------------------------------------------------------------------
// probes_video.cpp — out of engine/video.cpp and engine/vm_anim.cpp: the parity marks, the flip and frame traces, the sprite loads
// ---------------------------------------------------------------------------------------------------------------------
void v2_probe_tile_row_base(GameState& g, uint16_t bx_fs, uint16_t di_vga);   // V2_VGAPARITY: sub_16dc1's row base and FS words (one line per 25 rows, first 12)
void v2_probe_dirty_rect(int16_t cx_x, int16_t dx_y, int16_t si_off, int16_t bp_w, int16_t ax_h, int16_t dx_skip);   // sub_1CD7D: a rectangle whose FS offset is 5580h..5590h (first five)
void v2_probe_glyph_cell(GameState& g, uint16_t bx, uint16_t di);   // V2_DILOG: the glyph flush's cell offsets of buffer rows 2-3 (first 30)
void v2_probe_render_count(void);   // the render pass: the active sprites, the viewport and the scroll words (first five passes, then every 120th)
void v2_probe_frame_sum(void);   // V2_FRAMESUM=1: a checksum of the frame at every page flip
void v2_probe_pagelist_flip(GameState& g);   // V2_PAGELIST_TRACE=<hex slot>: the slot's words at a page flip
void v2_probe_134dc_skip(uint16_t si_s, uint8_t spr_idx);   // anim command 14h: the sprite is already loaded (first five)
void v2_probe_134dc_dest(V2VM& vm, uint16_t si_s, uint8_t spr_idx, uint16_t dst_seg, uint16_t dst_off, const uint8_t* dst_base);   // anim command 14h: a load landing at 1F00h..2100h of the GS tile data (first 30)
void v2_probe_flip(GameState& g, void* ra);   // V2_FLIPTRACE: every page flip with its context and its caller
