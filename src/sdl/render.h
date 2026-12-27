// render.h — what render.cpp gives the other modules: the original side's display (its VGA memory and DAC, as the
// m2c port draws them) and the keyboard layer both worlds read.
#pragma once
#include <atomic>
#include <cstdint>
#include <SDL2/SDL.h>

// ---------------------------------------------------------------------------------------------------------------------
// The original side's display
// ---------------------------------------------------------------------------------------------------------------------
// Its VGA memory (Mode X, four planes interleaved: linear = byte address * 4 + plane), the DAC as SDL colours and the
// CRTC start it shows from. Every build has the pointer; the dumps and the forensics test it before they read the
// buffer by this layout.
struct myDrawInfoS
{
  uint8_t drawBuffer[65536*4];
  SDL_Color drawPalette[256];
  uint32_t myOffset;
  uint8_t myPixelOffset;
};
extern struct myDrawInfoS* myDrawInfo;
// fn-test (unit 32+): the isolated oracle calls drawPixel; the selftest process never starts the game / render
// threads, so it allocates the buffer the game thread would.
void v2_fntest_alloc_drawinfo(void);

// The original's visible page as rows of 320 pixels: the phase-synchronised snapshot v2_a2_snapshot_page took right
// after the third sub-frame's sub_16775 when there is one, else a live CRTC unfold (rows from myOffset, pitch 0x56
// bytes). 0 = no draw info yet, or a count that is no multiple of 320.
int v2_fetch_orig_page(uint8_t* out, uint32_t count);
// Class-C palette probe: the orig-DAC shadow (drawPalette, kept in sync by the setPalette mirrors at every
// OUT 3C8/3C9 site) as flat RGB.
void v2_fetch_orig_dac(uint8_t* rgb768);

// The A2 page snapshot: called by the original at the third sub-frame's sub_16775 with the CRTC start and
// pan it just computed — the unfolded page v2_fetch_orig_page hands out, and the traced object's band probe.
void v2_a2_snapshot_page(const uint8_t* dsb, uint32_t crtc_offset, uint32_t pixel_pan);

extern std::atomic<bool> g_dump_pgm_request;   // set by F12: both render threads dump their frame

// The test build's window of the original and its render thread (the game build has the presenter of presenter.h).
void render_init(void* state);

// ---------------------------------------------------------------------------------------------------------------------
// The keyboard layer (replaces the original's int 9 ISR)
// ---------------------------------------------------------------------------------------------------------------------
// The action bits held now. The window's event loop sets and clears them key by key (on its own thread in the game
// build), the game thread reads them at its input reads and clears them at a level's load: an atomic word, every
// `|=`, `&=` and `=` of it one step.
extern std::atomic<uint16_t> input_keys;
// The process is asked to stop: every loop leaves at its next boundary. Any thread sets it — the window's event
// loop, the game thread at its quit to DOS or at a fatal, the --max-frames watch — and every thread's loops read
// it: an atomic flag.
extern std::atomic<bool> need_quit;

// SDL spec-key state (replaces the orig int 9 ISR's writes to byte_31669 etc.); the roles of the keys and the
// two-stage atomic → snapshot model are described at the definitions in render.cpp.
extern std::atomic<uint8_t> sdl_spec_state[256];         // the key's byte per DOS scan slot: 1 from a make code to the break code or the game's own clear
extern std::atomic<uint8_t> sdl_spec_press_latch[256];   // a KEYDOWN since the last snapshot: catches a tap between two snapshots
extern std::atomic<uint16_t> sdl_input_press_edges;      // the tap accumulator of the action bits, drained by each sub_12352
// what the draining sub_12352 call took from the accumulator — the original's side stashes it here for the mirror's
// read of the same call (blocking loops run many reads within one game frame)
extern uint16_t g_last_sub12352_new_keydowns;

// The game logic ORs sdl_spec_get(off) in at the byte_316xx CMP/TEST sites, to mirror what the orig int 9 ISR would
// have set: the frame-frozen snapshot, so the original and the mirror see the same value.
uint8_t sdl_spec_get(uint16_t off);
// The live held state (the ISR's byte = 1 between the press and the release scancodes): for the callers that need a
// press made during a blocking loop, which the snapshot consumes.
uint8_t sdl_spec_state_get(uint16_t off);
// Latch the snapshot (state OR press latch, the latch cleared) on the game thread; the due replay events are
// applied first.
void sdl_spec_snapshot_take();
uint16_t sdl_spec_snapshot_latch();   // the same latch; the pending character (100h | DOS scan, or 0) is the caller's to deliver
// A key of the byte table went down (the press, and every typematic repeat: a make code) or up — the INT 9
// handler's store into the key's byte. The window's event handling of either build and the replay's drain.
void sdl_spec_key_event(uint16_t spec_off, bool down);
// The game stored 0 into the key's byte after acting on it — sub_108c8's ALT+S and ALT+M, the frame's F4: the byte
// stays 0 while the key is held on, until its next make code.
void sdl_spec_consumed(uint16_t spec_off);
bool sdl_spec_game_clears(uint16_t spec_off);   // the key is one of those three: a typematic repeat of it does something in the game

// The Enter-key trace of the test build: called from the original's sub_12352 right after word_28898 / word_2889a
// are set.
void enter_trace_sub12352();

// The INT9 letter channel ([28C], the password screen's characters): the one writer both window event loops and
// the replay drain use. The scancode → DOS scan lookup alone: 0 = the key has no [28C] effect.
void sdl_int9_note_keydown(int sdl_scancode);
uint8_t sdl_int9_dos_scan(int sdl_scancode);
