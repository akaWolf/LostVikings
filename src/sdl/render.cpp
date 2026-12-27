#include <SDL2/SDL.h>
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include <thread>
#include <vector>
#include <cassert>
#include <cstdio>
#include "v2_input_recorder.h"
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <unistd.h>  // _exit
#include "render.h"
#include "presenter.h"
#include "v2_ail.h"
#include "v2_orig.h"
#include "app/log.h"
#include "debug/probes.h"
#include "debug/dumps.h"
#include "debug/vars.h"
#include "engine/engine.h"
#include "engine/input.h"
#include "engine/loop.h"
#include "v2_render_funcs.h"
#include "engine/words.h"

const int SCREEN_SCALE = 4;
const int SCREEN_WIDTH = 320;
const int SCREEN_HEIGHT = 240;
const int RENDER_WIDTH = 344;
const int RENDER_HEIGHT = 240;
uint32_t tempDrawBuffer[RENDER_WIDTH*RENDER_HEIGHT];
struct myDrawInfoS* myDrawInfo = nullptr;   // the layout: render.h
// fn-test (unit 32+): the isolated oracle calls drawPixel (raw-chunk display);
// the selftest process never starts the game/render threads, so give it the
// same buffer the game thread would calloc. Contents are legacy
// (myDrawInfo is outside the v2 contract) — only the NULL deref matters.
void v2_fntest_alloc_drawinfo(void) {
    if (!myDrawInfo) myDrawInfo = (myDrawInfoS *)calloc(1, sizeof(myDrawInfoS));
}
// Class-C pixel probe: snapshot the orig VISIBLE page (drawBuffer at the
// current flip offset — same mapping headless_dump uses for its PPMs).
// Returns 0 if the buffer isn't available or the page window would overrun.
//
// CRTC unfold: drawBuffer models VGA Mode X memory expanded ×4
// (byte_addr*4 + plane), and the real CRT scans each screen row from
// myOffset + y*0x56 — CRTC offset reg 0x13 = 0x2B words = 86 bytes/row
// (init table ds:0x89DC, sub_16807). One screen row therefore spans 344
// drawBuffer bytes, of which 320 are visible; myPixelOffset is the
// attribute-controller pixel pan (0..3 px, value/2 — seg000 sub_1797b).
// The old linear-320 read sheared every frame by 24 px/row: all "class 2/3"
// A2 diffs (stars, password screen, scroll) were artifacts of that shear.
// A2 page snapshot: the sensor runs on the v2 game-loop thread
// AFTER the orig thread signals V2_PHASE_RENDER3, but orig keeps going and
// executes the NEXT frame's sub-frame-1 sub_16775 (myOffset advances to the
// next page of the 3-page rotation) before v2 finishes comparing. On frames
// where adjacent pages differ (flame animation phases, transitions, scroll)
// the sensor then unfolded the WRONG page — every residual R1/R2 diff class
// matched the previous rotation page exactly (V2-ALT-PAGE proof). Snapshot
// the whole unfolded page in the ORIG thread right after the 3rd-sub-frame
// sub_16775 (eip 0xD8), where myOffset is exactly this frame's page.
static uint8_t v2_a2_page_snap[320 * 176];
static int     v2_a2_page_snap_valid = 0;
// crtc_offset/pixel_pan come from the sub_16775 body locals (the freshly
// computed sub-frame-3 CRTC start + x pan). myDrawInfo->myOffset must NOT be
// used here: it is the retrace-latch published by sub_1797b (render callback)
// and stably carries the SUB-2 value — the measured +1-row panorama skew.
uint8_t* v2_a2_softwp_ptr = nullptr;   // soft watch byte (writer hunt)
uint8_t* v2_a2_softwp_fs_ptr = nullptr; // soft watch on the REAL FS cell word
uint16_t v2_a2_softwp_fs_moff = 0;      // its map offset (shadow drift compare)
void v2_a2_snapshot_page(const uint8_t* dsb, uint32_t crtc_offset, uint32_t pixel_pan) {
    if (!myDrawInfo) return;
    // Traced-object band probe: checksum the object's 32-row band
    // on ALL THREE REAL pages via their y_high subtables — tells whether the
    // orig background-role page carries the sprite pixels (the letter classes).
    {
        int tdi = v2_objtrace_di;
        if (dsb && tdi != 0xFFFF) {
            {
                int16_t oy = ld16s(dsb + (uint16_t)(tdi + OBJ_SPRITE_Y));
                int sums[3] = {0, 0, 0};
                static const uint16_t pgs[3] = {0, 0x34, 0x68};
                for (int p = 0; p < 3; p++) {
                    for (int y = oy; y < oy + 32; y++) {
                        uint16_t yh = ld16u(dsb + (uint16_t)(LUT_PAGE_ROW + pgs[p] + (uint16_t)((y >> 3) * 2)));
                        uint32_t rowaddr = (uint32_t)yh + (uint32_t)(y & 7) * 0x56u + 8u;
                        uint32_t base = rowaddr * 4u;
                        if (base + 320 > sizeof(myDrawInfo->drawBuffer)) continue;
                        for (int x = 0; x < 320; x += 4) sums[p] += myDrawInfo->drawBuffer[base + x];
                    }
                }
                v2_objtrace("o:pg", (int16_t)sums[0], (int16_t)sums[1], (int16_t)sums[2], oy);
                // Writer hunt: soft watch on one letter pixel byte of the pg34
                // page — v2_record_orig_phase_snap polls it at every phase
                // point and reports the phase whose window changed the byte
                // (env V2_A2_WP=1; perf HW breakpoints are not permitted here).
                static int wp_armed = -1;
                if (wp_armed == -1) wp_armed = dbg::is_set("V2_A2_WP") ? 0 : 2;
                // Direct map-word watch (env V2_A2_WP_MOFF): rearm every
                // snapshot so scene/segment changes keep the pointer fresh.
                if (wp_armed != 2) {
                    if (const char* e2 = dbg::var("V2_A2_WP_MOFF")) {
                        // v2_a2_softwp_fs_ptr: file-scope definition above
                        uint16_t fsseg2 = v2gs(dsb).seg_fs();
                        uint16_t moff2 = (uint16_t)strtol(e2, 0, 0);
                        if (fsseg2 && v2_m2c_base) {
                            v2_a2_softwp_fs_ptr = v2_m2c_base + (uint32_t)fsseg2 * 16 + moff2;
                            v2_a2_softwp_fs_moff = moff2;
                        }
                    }
                }
                uint16_t ofl = ld16u(dsb + (uint16_t)(tdi + OBJ_SPRITE_FLAGS));
                if (wp_armed == 0 && (ofl & SPRF_ACTIVE) && oy > 0) {
                    int16_t ox = ld16s(dsb + (uint16_t)(tdi + OBJ_SPRITE_X));
                    int y = oy + 8, x = ox + 8;
                    uint16_t yh = ld16u(dsb + (uint16_t)(LUT_PAGE_ROW + 0x34 + (uint16_t)((y >> 3) * 2)));
                    uint32_t base = ((uint32_t)yh + (uint32_t)(y & 7) * 0x56u + 8u) * 4u + (uint32_t)x;
                    if (base < sizeof(myDrawInfo->drawBuffer)) {
                        // v2_a2_softwp_ptr: file-scope definition above
                        v2_a2_softwp_ptr = myDrawInfo->drawBuffer + base;
                        v2_log(Log::Probe, "A2WP-ARM(soft): base=0x%X x=%d y=%d\n", base, x, y);
                        wp_armed = 1;
                    }
                    // Also arm a soft watch on the REAL FS render-map word of
                    // the letter cell — real-vs-shadow bit dynamics comparison.
                    {
                        // v2_a2_softwp_fs_ptr: file-scope definition above
                        uint16_t fsseg = v2gs(dsb).seg_fs();
                        uint16_t row = (uint16_t)(y >> 3);
                        uint16_t rb = ld16u(dsb + (uint16_t)(row * 2 - 0x7098));
                        uint16_t moff = (uint16_t)((rb + (uint16_t)(x >> 3)) * 2u);
                        // Direct override: env V2_A2_WP_MOFF=0xNNNN watches
                        // that exact map word instead of the derived cell.
                        if (const char* e = dbg::var("V2_A2_WP_MOFF"))
                            moff = (uint16_t)strtol(e, 0, 0);
                        if (fsseg && v2_m2c_base) {
                            v2_a2_softwp_fs_ptr = v2_m2c_base + (uint32_t)fsseg * 16 + moff;
                            v2_a2_softwp_fs_moff = moff;
                            v2_log(Log::Probe, "A2WP-ARM(fs): moff=%04X\n", moff);
                        }
                    }
                }
            }
        }
    }
    for (uint32_t y = 0; y < 176; y++) {
        uint32_t base = (crtc_offset + y * 0x56u) * 4u + pixel_pan;
        if (base + 320 > sizeof(myDrawInfo->drawBuffer)) { v2_a2_page_snap_valid = 0; return; }
        memcpy(v2_a2_page_snap + y * 320, myDrawInfo->drawBuffer + base, 320);
    }
    v2_a2_page_snap_valid = 1;
}
int v2_fetch_orig_page(uint8_t* out, uint32_t count) {
    if (!myDrawInfo) return 0;
    uint32_t rows = count / 320;
    if (rows * 320 != count) return 0;
    // Prefer the phase-synchronized snapshot; fall back to a live unfold
    // (crash dumps / callers outside the frame loop).
    if (v2_a2_page_snap_valid && count <= sizeof(v2_a2_page_snap)) {
        memcpy(out, v2_a2_page_snap, count);
        return 1;
    }
    for (uint32_t y = 0; y < rows; y++) {
        uint32_t base = (myDrawInfo->myOffset + y * 0x56u) * 4u + myDrawInfo->myPixelOffset;
        if (base + 320 > sizeof(myDrawInfo->drawBuffer)) return 0;
        memcpy(out + y * 320, myDrawInfo->drawBuffer + base, 320);
    }
    return 1;
}
// Class-C palette probe: snapshot the orig-DAC shadow (drawPalette, kept in
// sync by the setPalette mirrors at every OUT 3C8/3C9 site) as flat RGB.
void v2_fetch_orig_dac(uint8_t* rgb768) {
    if (!myDrawInfo) { memset(rgb768, 0, 768); return; }
    for (int i = 0; i < 256; i++) {
        rgb768[i*3 + 0] = myDrawInfo->drawPalette[i].r;
        rgb768[i*3 + 1] = myDrawInfo->drawPalette[i].g;
        rgb768[i*3 + 2] = myDrawInfo->drawPalette[i].b;
    }
}
SDL_Window* myWindow = NULL;
SDL_Renderer* myRenderer = NULL;
SDL_Texture* myTexture = NULL;
SDL_PixelFormat *myFormat = NULL;

std::atomic<uint16_t> input_keys{0};   // render.h
std::atomic<bool> need_quit{false};   // render.h

// Phase 1: mirror orig DOS INT 9 ISR semantics — render thread updates
// word_30bbe (ds:0x86DE) DIRECTLY on KEYDOWN/KEYUP via atomic OR/AND.
// orig sub_12352 line `OR ax, word_30bbe` reads it natively — same memory
// path as DOS ISR-updated word_30bbe.
//
// Shadow DS also updated atomically. Both stay in lockstep.
// 0x86DE is excluded from v2 verify (input layer, not VM-managed state;
// orig snapshot vs live shadow can diverge by render thread timing — this
// is hardware-async input, conceptually analogous to BIOS keyboard buffer).
#ifndef V2_ONLY
static inline void m2c_input_or(uint16_t bit) {
    if (!bit) return;
    __atomic_or_fetch(&word_30bbe, bit, __ATOMIC_RELAXED);
    v2_shadow_input_or(bit);
}
static inline void m2c_input_and_not(uint16_t bit) {
    if (!bit) return;
    __atomic_and_fetch(&word_30bbe, (uint16_t)~bit, __ATOMIC_RELAXED);
    v2_shadow_input_and_not(bit);
}
#else
static inline void m2c_input_or(uint16_t bit) { v2_shadow_input_or(bit); }
static inline void m2c_input_and_not(uint16_t bit) { v2_shadow_input_and_not(bit); }
#endif
std::atomic<bool> g_dump_pgm_request{false};  // set by F12 → both render threads dump

// Save 320x176 viewport as PGM file. Includes palette as PAM if available.
static void save_pgm(const char* path, const uint8_t* buf_320x176_or_344_stride,
                     int stride, const SDL_Color* palette /*nullable*/) {
    FILE* f = fopen(path, "wb");
    if (!f) { v2_log(Log::Render, "PGM-DUMP: cannot open %s\n", path); return; }
    if (palette) {
        // PPM (binary RGB) so colors are visible
        fprintf(f, "P6\n320 176\n255\n");
        for (int y = 0; y < 176; y++) {
            for (int x = 0; x < 320; x++) {
                uint8_t c = buf_320x176_or_344_stride[y * stride + x];
                fputc(palette[c].r, f);
                fputc(palette[c].g, f);
                fputc(palette[c].b, f);
            }
        }
    } else {
        // PGM grayscale = raw color indices
        fprintf(f, "P5\n320 176\n255\n");
        for (int y = 0; y < 176; y++)
            fwrite(buf_320x176_or_344_stride + y * stride, 1, 320, f);
    }
    fclose(f);
    v2_log(Log::Render, "PGM-DUMP: saved %s (%s)\n", path, palette ? "PPM with palette" : "PGM raw");
}

// Cherry-pick 3f2114a: gate updateDraw() on word_3287c (VSYNC counter).
// Game thread DECs word_3287c in render_callback (via sub_1797b). When > 0,
// game has finished a frame and is waiting in sub_10130 for next render tick.
// Reading drawBuffer ONLY then prevents race vs game thread writing
// (graphics artefacts on door/dialog).
//
// V2_ONLY: word_3287c is in seg000/m2c which isn't linked. orig window is
// hidden anyway (V2 renders to its own window via presenter.cpp), so the
// gate is moot — always update.

// SDL spec-key state (replaces orig int 9 ISR's writes to byte_31669 etc).
// Game logic ORs sdl_spec_get(off) at byte_316xx CMP/TEST sites.
//
// Two key roles need different semantics to mirror orig DOS keyboard ISR:
//
// MODIFIERS (ALT, CTRL): sticky — KEYDOWN sets atomic=1, KEYUP sets =0.
// Snapshot just copies. Stays 1 the whole time the key is held, so a trigger
// pressed later in the same hold combines correctly (e.g. ALT held, then S
// pressed → both register simultaneously in same frame).
//
// TRIGGERS (S, M, X, F10, DEL): edge — KEYDOWN sets atomic=1; snapshot
// consumes via exchange(0). Each press produces exactly one game-side
// toggle, even if user holds the key (no auto-repeat-driven retoggle).
//
// Two-stage atomic→snap to avoid orig/v2 desync within a frame: render
// thread updates atomic; v2_phase_frame_begin snapshots once per frame.
//
// The byte of a key is the original's byte_316XX as its INT 9 handler and the game together leave it
// (seg000 6440h): a make code — the press and every typematic repeat — stores 1 (6466), the break code
// stores 0 (6492), and the game stores 0 itself where it has acted on the key: three places, and only
// these — sub_108c8's ALT+S (08E6 mov byte_3166B, 0) and ALT+M (093C mov byte_3167E, 0) and the frame's
// F4 (00F1 mov byte_3168A, 0). A byte the game has cleared stays 0 while the key is held on: the sound is
// switched once for a press, and again at each typematic repeat, as on the PC. sdl_spec_state is that byte:
// a KEYDOWN (a repeat too) stores 1, a KEYUP 0, and the game's clear reaches it through sdl_spec_consumed —
// the game's read sites copy the snapshot's value into the DS byte before they test it, so without the
// clear the held key was back at 1 for every frame's read, and the sound switched at every frame the keys
// were held. (The key itself, down or up, is sdl_spec_held: a press that came after the snapshot the game
// acted on is a make after the game's clear — the byte is 1 again at the next snapshot.)
std::atomic<uint8_t> sdl_spec_state[256] = {};
static std::atomic<uint8_t> sdl_spec_held[256] = {};
static uint8_t sdl_spec_snap[256] = {};
// The three stores of a key event, the game's clear and the snapshot each stand whole under this lock: the
// window's thread makes the first, the game's thread the other two.
static std::mutex sdl_spec_mutex;

// Latch: catches brief KEYDOWN+KEYUP between frame_begins. KEYDOWN sets latch=1.
// snap_take captures (state OR latch) then clears latch. snap stays = 1 for at
// least one full frame, allowing orig+v2 (race-free at single snap) to detect
// brief tap that state alone would miss.
std::atomic<uint8_t> sdl_spec_press_latch[256] = {};

// Edge accumulator: catches brief KEYDOWN+KEYUP within one render iter (race
// where input_keys cleared before game polls). KEYDOWN OR's bit, snap_take
// exchanges to snap. snap_get returns snap (used by v2_input_intro_mask for
// V2_ONLY paths and as backup for transient presses).
std::atomic<uint16_t> sdl_input_press_edges{0};
// INT9 letter channel per-frame snap. KEYDOWN stores the DOS scan
// here (bit8 = valid, last press wins = DOS typematic ISR overwrites
// word_2876C); the game thread drains it at frame begin so BOTH DS copies
// (real + shadow) receive the char at the same logical point - the immediate
// render-thread write raced the split VM order (v2 runs BEFORE orig: a char
// landing between them leaked into ds:0x34 on the password screen, a crash
// report). With this snap the {0x28C} verify skip is REMOVED (stricter).
std::atomic<uint16_t> sdl_int9_char_pending{0};

// Single writer helper for the INT9 letter channel — used by BOTH
// window event loops (default render.cpp / V2_ONLY presenter.cpp) and by
// the replay drain, so no mode can lose the [28C] character again.
// The scancode→DOS-scan lookup is exported separately so the recorder
// can ask "does a typematic repeat of this key have any game effect at all"
// (the repeat's ONLY live effect is this channel — everything else is
// !repeat-gated in both event loops).
uint8_t sdl_int9_dos_scan(int sdl_scancode) {
    static const struct { SDL_Scancode s; uint8_t dos; } k2dos[] = {
      {SDL_SCANCODE_ESCAPE,0x01},{SDL_SCANCODE_1,0x02},{SDL_SCANCODE_2,0x03},
      {SDL_SCANCODE_3,0x04},{SDL_SCANCODE_4,0x05},{SDL_SCANCODE_5,0x06},
      {SDL_SCANCODE_6,0x07},{SDL_SCANCODE_7,0x08},{SDL_SCANCODE_8,0x09},
      {SDL_SCANCODE_9,0x0A},{SDL_SCANCODE_0,0x0B},{SDL_SCANCODE_MINUS,0x0C},
      {SDL_SCANCODE_EQUALS,0x0D},{SDL_SCANCODE_BACKSPACE,0x0E},
      {SDL_SCANCODE_TAB,0x0F},{SDL_SCANCODE_Q,0x10},{SDL_SCANCODE_W,0x11},
      {SDL_SCANCODE_E,0x12},{SDL_SCANCODE_R,0x13},{SDL_SCANCODE_T,0x14},
      {SDL_SCANCODE_Y,0x15},{SDL_SCANCODE_U,0x16},{SDL_SCANCODE_I,0x17},
      {SDL_SCANCODE_O,0x18},{SDL_SCANCODE_P,0x19},{SDL_SCANCODE_LEFTBRACKET,0x1A},
      {SDL_SCANCODE_RIGHTBRACKET,0x1B},{SDL_SCANCODE_RETURN,0x1C},
      {SDL_SCANCODE_A,0x1E},{SDL_SCANCODE_S,0x1F},{SDL_SCANCODE_D,0x20},
      {SDL_SCANCODE_F,0x21},{SDL_SCANCODE_G,0x22},{SDL_SCANCODE_H,0x23},
      {SDL_SCANCODE_J,0x24},{SDL_SCANCODE_K,0x25},{SDL_SCANCODE_L,0x26},
      {SDL_SCANCODE_SEMICOLON,0x27},{SDL_SCANCODE_APOSTROPHE,0x28},
      {SDL_SCANCODE_GRAVE,0x29},{SDL_SCANCODE_BACKSLASH,0x2B},
      {SDL_SCANCODE_Z,0x2C},{SDL_SCANCODE_X,0x2D},{SDL_SCANCODE_C,0x2E},
      {SDL_SCANCODE_V,0x2F},{SDL_SCANCODE_B,0x30},{SDL_SCANCODE_N,0x31},
      {SDL_SCANCODE_M,0x32},{SDL_SCANCODE_COMMA,0x33},
      {SDL_SCANCODE_PERIOD,0x34},{SDL_SCANCODE_SLASH,0x35},
      {SDL_SCANCODE_SPACE,0x39},
    };
    for (const auto& m : k2dos)
      if (m.s == (SDL_Scancode)sdl_scancode)
        return m.dos;
    return 0;
}

void sdl_int9_note_keydown(int sdl_scancode) {
    uint8_t dos = sdl_int9_dos_scan(sdl_scancode);
    if (dos)
        sdl_int9_char_pending.store((uint16_t)(0x100 | dos), std::memory_order_relaxed); // drained at frame begin
}

// The cross-frame press_snap latch ("LAYER 2") is GONE. It replayed a
// press into the NEXT frame's first sub_12352 — but the original gates every
// wait-loop exit with a second sub_12352 call (eip 0x0191 / 0x04F1) precisely
// so a consumed press CANNOT leak into gameplay (prev=ax → edge=0). The latch
// resurrected it one frame later (edge via the prev-force, level via the
// intro_mask OR) → dialog-skip SPACE made the viking jump; DOSBox does not.
// Tap compensation (KEYDOWN+KEYUP entirely between two sub_12352 calls) is
// now handled where the tap is DELIVERED: the draining sub_12352 call ORs
// new_kd into its own ax (one-call visibility — the exact "INT9 would have
// caught it" semantic), and forces word_2889a so the edge fires there once.

// Per-sub_12352-call edges drain → captures KEYDOWN events that arrived since
// last sub_12352 call. Needed for blocking loops (sub_104a1 quit-prompt,
// sub_10138 viking-switch wait, sub_104A1 transition-text) where many
// sub_12352 calls fire within a single main game frame without an
// intervening FRAME_BEGIN. orig drains in seg000 sub_12352, stashes
// the value here, and v2_read_input_12352_iter reads it (test mode) or drains
// itself (V2_ONLY). Atomically updated by game thread; v2 thread reads after
// INPUT_UPDATE signal-handler barrier.
uint16_t g_last_sub12352_new_keydowns = 0;

// ENTER missed-press investigation: arm a trace on every KEYDOWN sym=13 so
// sub_12352 logs its inputs and computed edge for the next N calls. The trace
// captures whether word_30bbe sees the 0x8000 bit and whether word_28898 ever
// has 0x8000 set after the press. Compare succeeded (#6) vs missed (#9) to
// determine if it's input race (bit never reached sub_12352) or VM consume
// race (edge computed but not read by VM at PC=86D0).
static auto _enter_trace_t0 = std::chrono::steady_clock::now();
static uint32_t enter_trace_ms_now() {
    using namespace std::chrono;
    return (uint32_t)duration_cast<milliseconds>(steady_clock::now() - _enter_trace_t0).count();
}
std::atomic<int>      g_enter_trace_arm{0};   // sub_12352 calls remaining to trace
std::atomic<int>      g_enter_seq{0};         // total Enter KEYDOWNs seen
std::atomic<uint32_t> g_enter_keydown_ms{0};  // ms of last KEYDOWN Enter

// Called from sub_12352 right after word_28898 / word_2889a are set.
void enter_trace_sub12352() {
#ifndef V2_ONLY
    // fn-test: synthetic 0x8000-bit presets would print a line per case
    // (millions) — the diagnostic is for live runs only.
    if (v2_fntest_running) return;
    int armed = g_enter_trace_arm.load(std::memory_order_relaxed);
    bool any_enter_bit = ((word_30bbe | word_28896 | word_28898 | word_2889a | input_keys
                           | sdl_input_press_edges.load(std::memory_order_relaxed)) & INPUT_ACTION) != 0;
    if (armed <= 0 && !any_enter_bit) return;
    int seq = g_enter_seq.load(std::memory_order_relaxed);
    uint32_t ms = enter_trace_ms_now();
    uint32_t dkd = ms - g_enter_keydown_ms.load(std::memory_order_relaxed);
    v2_log(Log::Input,
            "ENTER-TRACE-SUB12352 seq=%d arm=%d t=%ums dkd=%ums "
            "w30bbe=%04X w28896=%04X w28898=%04X w2889a=%04X input_keys=%04X "
            "press_edges=%04X w30bba=%04X w30bbc=%04X w288ac=%04X "
            "queue: rd=%04X wr=%04X | f=%d w287e2=%04X\n",
            seq, armed, ms, dkd,
            word_30bbe, word_28896, word_28898, word_2889a, (uint16_t)input_keys,
            sdl_input_press_edges.load(std::memory_order_relaxed),
            word_30bba, word_30bbc, word_288ac,
            word_2b044, word_2a66f, g_engine.game_frame, word_287e2);
    if (armed > 0) g_enter_trace_arm.fetch_sub(1, std::memory_order_relaxed);
#endif
}

[[maybe_unused]] static bool sdl_spec_is_modifier(uint16_t off) {
    return off == DS_KEY_ALT /* ALT */ || off == 0x9189 /* CTRL */;
}

uint8_t sdl_spec_get(uint16_t off) {
    // Read frame-frozen snap so orig+v2 mirror see SAME value (race-free).
    // snap_take fires at frame_begin AND on first sub_12352 of each pause/dialog
    // iter (see seg000 sub_12352 entry — added for press timing).
    return sdl_spec_snap[off & 0xFF];
}

// Direct held-state read (mirrors orig INT9 ISR's byte_316XX semantics:
// byte=1 between press and release scancodes). Use INSTEAD of sdl_spec_get
// when caller needs press-during-blocking-loop preservation — sdl_spec_get
// reads `snap` which is exchange-to-0 at each frame_begin (consumed even
// when caller doesn't read), so presses occurring during dialog/pause loops
// are lost. State persists until KEYUP clears it.
uint8_t sdl_spec_state_get(uint16_t off) {
    return sdl_spec_state[off & 0xFF].load(std::memory_order_relaxed);
}

// F5/F6 level cheat — handled by orig's existing eip 0x106 check (which reads
// sdl_spec_snap via the same path as F4/F10/etc.) and v2's mirror in
// v2_phase_frame_end. No extra wiring needed — both already work like orig DOS.

// Refresh ONLY sdl_spec_snap (per-scancode held state). DEPRECATED — caused
// orig+v2 race when state changes between orig main thread read and v2 thread
// read of same snap. Kept as no-op to avoid breaking callers.
void sdl_spec_snapshot_refresh_only() {
    // No-op: snap_take at frame_begin only (race-free).
}

// A key of the byte table went down (a typematic repeat is a make code like the press) or up: the INT 9
// handler's store into its byte. Called by the window's event handling of either build and by the replay's
// drain.
void sdl_spec_key_event(uint16_t spec_off, bool down) {
    const int i = spec_off & 0xFF;
    std::lock_guard<std::mutex> lk(sdl_spec_mutex);
    sdl_spec_held[i].store(down ? 1 : 0, std::memory_order_relaxed);
    sdl_spec_state[i].store(down ? 1 : 0, std::memory_order_relaxed);
    // Latch press so brief tap caught by next snap_take.
    if (down) sdl_spec_press_latch[i].store(1, std::memory_order_relaxed);
}

// The keys whose byte the game clears itself (the three places named at sdl_spec_state): S, M, F4.
bool sdl_spec_game_clears(uint16_t spec_off) {
    return spec_off == DS_SPEC_KEY_S || spec_off == DS_SPEC_KEY_M || spec_off == DS_SPEC_KEY_F4;
}

// The game stored 0 into the key's byte after acting on it (the three places named at sdl_spec_state): the
// byte is 0 until the next make code.
void sdl_spec_consumed(uint16_t spec_off) {
    std::lock_guard<std::mutex> lk(sdl_spec_mutex);
    sdl_spec_state[spec_off & 0xFF].store(0, std::memory_order_relaxed);
}

void sdl_spec_snapshot_take() {
    const uint16_t pend = sdl_spec_snapshot_latch();
    if (pend & 0x100) v2_mirror_int9_char(g_game, (uint8_t)(pend & 0xFF));
}
// The latch itself: the snapshot of the keys' bytes, and the character the keyboard has pending for this frame
// boundary — 100h | DOS scan, or 0 — which the caller delivers (sdl_spec_snapshot_take above into the game's state;
// engine/host.cpp v2_host_keys_latch into the state it is asked for, and onto the tape of a twin).
uint16_t sdl_spec_snapshot_latch() {
    // Replay determinism: apply all due frame-gated replay events on
    // THIS (game) thread before latching the snapshot.
    v2_replay_drain_to_state();
    {
        std::lock_guard<std::mutex> lk(sdl_spec_mutex);
        for (int i = 0; i < 256; i++) {
            // snap = state OR press_latch. Latch catches brief KEYDOWN+KEYUP
            // between frame_begins (sub-frame taps that state alone misses).
            // Latch consumed (cleared) after capture so press is visible exactly
            // one frame, not multiple — matches orig DOS INT9 single-press semantic.
            uint8_t latch = sdl_spec_press_latch[i].exchange(0, std::memory_order_relaxed);
            // a make since the last snapshot whose key is still down: the byte is 1 from that make on —
            // where the game cleared it in between (sdl_spec_consumed) as well: the make came after the
            // snapshot the game acted on
            if (latch && sdl_spec_held[i].load(std::memory_order_relaxed)) sdl_spec_state[i].store(1, std::memory_order_relaxed);
            sdl_spec_snap[i] = (uint8_t)(sdl_spec_state[i].load(std::memory_order_relaxed) | latch);
        }
    }
    // No press_snap here anymore: sdl_input_press_edges stays untouched
    // at the frame boundary and is drained by the NEXT sub_12352 call itself
    // (LAYER 1 + same-call ax OR) — single-delivery, no cross-frame replay.
    // Drain the INT9 letter channel - one char per frame boundary,
    // written to BOTH real and shadow DS by v2_mirror_int9_char (the caller's call).
    {
        uint16_t pend = sdl_int9_char_pending.exchange(0, std::memory_order_relaxed);
        if (pend & 0x100) {
            // V2_INT9_LOG=1: per-drain forensics of the [28C] letter channel
            // (KR verification) — which DOS scan lands at which frame.
            static const bool _il = dbg::is_set("V2_INT9_LOG");
            if (_il) {
                // the engine's game_frame: engine/engine.h
                v2_log(Log::Input, "INT9-DRAIN[f%d]: scan=%02X\n",
                        g_engine.game_frame, pend & 0xFF);
            }
            return pend;
        }
    }
    return 0;
}




unsigned int plane4_to_linear(unsigned int plane, unsigned int offset)
{
  return offset * 4 + plane;
}
uint32_t planar_to_linear(uint32_t x, uint32_t y)
{
  return (y * RENDER_WIDTH + x);
}
/*void drawPixel(uint32_t offset, uint8_t color)
{
  myDrawInfo->drawBuffer[offset] = color;
}
void drawPixel(uint32_t x, uint32_t y, uint8_t color)
{
  int offset = planar_to_linear(x, y);

  myDrawInfo->drawBuffer[offset] = color;
}
void setPalette(uint8_t color, uint8_t r, uint8_t g, uint8_t b)
{
  myDrawInfo->drawPalette[color] = {r, g, b, 255};
}*/
void updateDraw()
 {
   auto offset = myDrawInfo->myOffset * 4 + myDrawInfo->myPixelOffset;
   // Cherry-pick 3f2114a: VGA memory wraparound — drawBuffer is 65536*4 bytes,
   // offset+i can exceed it during page-flip transitions. Bounds-safe access
   // prevents reading past buffer (graphics artefacts).
   constexpr int VGA_MEM_SIZE = 65536 * 4;
  // Periodic dump of original viewport content
  {
    static int frame_counter = 0;
    frame_counter++;
    if (frame_counter % 66 == 0 && frame_counter <= 66*30) {
      char fname[512];
      dbg::dump_path(fname, sizeof(fname), "orig_viewport_f%d.pgm", frame_counter);
      FILE* f = fopen(fname, "wb");
      if (f) {
        fprintf(f, "P5\n320 176\n255\n");
        // Extract 320x176 from planar drawBuffer — CRTC unfold, pitch 0x56
        // bytes/row (see v2_fetch_orig_page comment).
        for (int y = 0; y < 176; y++) {
          uint32_t row = ((myDrawInfo->myOffset + y * 0x56u) * 4u + myDrawInfo->myPixelOffset);
          for (int x = 0; x < 320; x++) {
            uint8_t c = myDrawInfo->drawBuffer[(row + x) % VGA_MEM_SIZE];
            fputc(c, f);
          }
        }
        fclose(f);
        v2_log_out(Log::Render, "V2-DBG-ORIG: Saved viewport dump to %s (offset=%x)\n", fname, offset);
      }
    }
  }
  // Viewport rows 0..175: CRT scans from myOffset with CRTC offset reg 0x13 =
  // 0x2B words = 86 bytes/row; drawBuffer is VGA memory ×4 (addr*4+plane), so
  // one screen row = 344 buffer bytes (320 visible + 24 overscan slack).
  // Old linear read (offset + i) sheared 86-pitch content 24 px/row.
  for (int y = 0; y < 176; y++)
  {
	//myDrawInfo->myOffset=0x5be8;
	//myDrawInfo->myOffset=0xa1c8;
	//myDrawInfo->myOffset=0x66a8;
	//myDrawInfo->myOffset=0;
	uint32_t row = (myDrawInfo->myOffset + y * 0x56u) * 4u + myDrawInfo->myPixelOffset;
	for (int x = 0; x < RENDER_WIDTH; x++)
	{
	  auto color = myDrawInfo->drawBuffer[(row + x) % VGA_MEM_SIZE];
	  auto sdl_color = myDrawInfo->drawPalette[color];
	  tempDrawBuffer[y * RENDER_WIDTH + x] = SDL_MapRGBA(myFormat, sdl_color.r, sdl_color.g, sdl_color.b, sdl_color.a);
	}
  }
  // HUD rows 176..199: VGA split screen (CRTC line compare 0x15F → scan row
  // 176) restarts scanning at address 0, same 86-byte row pitch, no pixel pan.
  for (int y = 0; y < RENDER_HEIGHT - 176; y++)
  {
	uint32_t row = (0u + y * 0x56u) * 4u;
	for (int x = 0; x < RENDER_WIDTH; x++)
	{
	  auto color = myDrawInfo->drawBuffer[(row + x) % VGA_MEM_SIZE];
	  auto sdl_color = myDrawInfo->drawPalette[color];
	  tempDrawBuffer[(176 + y) * RENDER_WIDTH + x] = SDL_MapRGBA(myFormat, sdl_color.r, sdl_color.g, sdl_color.b, sdl_color.a);
	}
  }
  SDL_UpdateTexture(myTexture, NULL, tempDrawBuffer, RENDER_WIDTH*sizeof(uint32_t));
  SDL_RenderClear(myRenderer);
  SDL_Rect srcRect = {0, 0, SCREEN_WIDTH, SCREEN_HEIGHT};
  SDL_RenderCopy(myRenderer, myTexture, &srcRect, NULL);
  SDL_RenderPresent(myRenderer);
}

  std::thread render_thread;
  void render_thread_proc(void* _state)
  {
	// myDrawInfo is allocated in render_init() on the game thread BEFORE this
	// detached thread starts — it was calloc'd here, which raced the game
	// thread's first drawPixel under heavy parallel startup → NULL deref @ f0.
	assert(myDrawInfo);

	v2_log_out(Log::Main, "render: Starting initialization...\n");
	if( SDL_Init( SDL_INIT_VIDEO ) < 0 )
    {
	  v2_log_out(Log::Main,  "SDL could not initialize! SDL_Error: %s\n", SDL_GetError() );
    }
	v2_log_out(Log::Main, "render: Creating window...\n");
#ifdef V2_ONLY
	// V2_ONLY: hide orig window — orig m2c renders to myDrawInfo->drawBuffer for v2's
	// drawBuffer mirror but orig window itself is unused.
	uint32_t _window_flags = SDL_WINDOW_HIDDEN;
#else
	uint32_t _window_flags = SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE;
#endif
	// Nearest-neighbor scaling so pixel art stays crisp at any non-integer
	// scale. SDL's default is already "0" (nearest); pin it explicitly.
	SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
	// Позиционируем в левый верхний угол
	myWindow = SDL_CreateWindow( "FFFF", 0, 0, SCREEN_WIDTH * SCREEN_SCALE, SCREEN_HEIGHT * SCREEN_SCALE, _window_flags );
		if( myWindow == NULL )
		{
			v2_log_out(Log::Main,  "Window could not be created! SDL_Error: %s\n", SDL_GetError() );
		}
		else
		{
		  v2_log_out(Log::Main, "render: Window created successfully!\n");
		  v2_log_out(Log::Main, "render: Creating renderer...\n");
		  //struct m2c::_STATE state;
		  //struct m2c::_STATE *_state = &state;
			  //    X86_REGREF

			myRenderer = SDL_CreateRenderer(myWindow, -1, SDL_RENDERER_ACCELERATED);
			// Keep 4:3 aspect at any window size — SDL letterboxes when needed.
			SDL_RenderSetLogicalSize(myRenderer, SCREEN_WIDTH, SCREEN_HEIGHT);

			myTexture = SDL_CreateTexture(myRenderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STREAMING, RENDER_WIDTH, RENDER_HEIGHT);

			myFormat = SDL_AllocFormat(SDL_PIXELFORMAT_RGBA8888);

		   v2_log_out(Log::Main, "render: Entering main loop...\n");
		   while (!need_quit)
			{
			   SDL_Event event;
			   while (v2_input_poll_event(&event) > 0) {
				 // Per-event scope: declared INSIDE while so they reset on each
				 // event. Previously key_val leaked from previous keydown, so
				 // pressing a spec-only key (Q/R/Y/A/N/M/X/ALT/F10/DEL/F4-F6/1-3)
				 // after a movement key would re-OR the leftover bit into input_keys.
				 uint16_t key_val = 0;
				 uint16_t spec_off = 0;
				 switch (event.type) {
				 case SDL_KEYDOWN:
				 case SDL_KEYUP:
				   // F11 = toggle desktop fullscreen on this window (not a
				   // game input, handled before keymap switch).
				   if (event.type == SDL_KEYDOWN && !event.key.repeat &&
				       event.key.keysym.sym == SDLK_F11) {
				       Uint32 wf = SDL_GetWindowFlags(myWindow);
				       SDL_SetWindowFullscreen(myWindow,
				           (wf & SDL_WINDOW_FULLSCREEN_DESKTOP) ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
				       break;
				   }
				   switch( event.key.keysym.sym ){
					 case SDLK_LEFT:
					   key_val = INPUT_LEFT;
					   break;
					 case SDLK_RIGHT:
					   key_val = INPUT_RIGHT;
					   break;
					 case SDLK_UP:
					   key_val = INPUT_UP;
					   break;
					 case SDLK_DOWN:
					   key_val = INPUT_DOWN;
					   break;
					 case SDLK_SPACE:
					 case SDLK_RETURN:
					   key_val = INPUT_ACTION;
					   break;
				     case SDLK_LCTRL:
					 case SDLK_RCTRL:
					   key_val = INPUT_PREV_VIKING;
					   spec_off = 0x9189;  // sc 0x1D byte_31669
					   break;
					 case SDLK_TAB:
					   key_val = INPUT_INVENTORY;
					   break;
					 case SDLK_e:
					   key_val = INPUT_ITEM;
					   break;
					 case SDLK_s:
					   key_val = INPUT_USE;
					   spec_off = 0x918B;  // sc 0x1F byte_3166b — mute SFX
					   break;
					 case SDLK_d:
					   key_val = INPUT_ACTION_2;
					   break;
					 case SDLK_f:
					   key_val = INPUT_ACTION;
					   break;
					 case SDLK_ESCAPE:
					   key_val = INPUT_ESC;
					   break;
					 case SDLK_m:
					   spec_off = 0x919E;  // sc 0x32 byte_3167e — mute music
					   break;
					 case SDLK_x:
					   spec_off = DS_KEY_X;  // sc 0x2D byte_31679
					   break;
					 case SDLK_LALT:
					 case SDLK_RALT:
					   spec_off = DS_KEY_ALT;  // sc 0x38 byte_31684
					   break;
					 case SDLK_F10:
					   spec_off = DS_KEY_F10;  // sc 0x44 byte_31690 — restart level
					   break;
					 case SDLK_DELETE:
					   spec_off = 0x91BF;  // sc 0x53 byte_3169f — CTRL+ALT+DEL combo
					   break;
					 case SDLK_q:
					   spec_off = DS_KEY_Q;  // sc 0x10 byte_3165C — ALT+Q restart level
					   break;
					 case SDLK_r:
					   spec_off = 0x917F;  // sc 0x13 byte_3165F — eip 0x2901 read
					   break;
					 case SDLK_y:
					   spec_off = 0x9181;  // sc 0x15 byte_31661 — yes/no prompt YES
					   break;
					 case SDLK_a:
					   spec_off = 0x918A;  // sc 0x1E byte_3166A — eip 0x2905 read
					   break;
					 case SDLK_n:
					   spec_off = 0x919D;  // sc 0x31 byte_3167D — yes/no prompt NO
					   break;
					 case SDLK_F4:
					   spec_off = 0x91AA;  // sc 0x3E byte_3168A — INT 3 debug trap
					   break;
					 case SDLK_F5:
					   spec_off = 0x91AB;  // sc 0x3F byte_3168B — prev level cheat
					   break;
					 case SDLK_F6:
					   spec_off = 0x91AC;  // sc 0x40 byte_3168C — next level cheat
					   break;
					 case SDLK_1:
					   spec_off = 0x916E;  // sc 0x02 — viking 1 select (orig has no reader; infra ready)
					   break;
					 case SDLK_2:
					   spec_off = 0x916F;  // sc 0x03 — viking 2 select
					   break;
					 case SDLK_3:
					   spec_off = 0x9170;  // sc 0x04 — viking 3 select
					   break;
					 case SDLK_F12:
					   if (event.type == SDL_KEYDOWN && event.key.repeat == 0)
						 g_dump_pgm_request.store(true, std::memory_order_release);
					   break;
				     default:
					   key_val = 0;
					   break;
				   }
				   if (event.type == SDL_KEYDOWN) {
					 // INT9 letter channel — shared helper so the
					 // V2_ONLY event loop (presenter.cpp) and the replay drain
					 // Feed the SAME path as this default-window handler.
					 sdl_int9_note_keydown(event.key.keysym.scancode);
					 input_keys |= key_val;
					 input_keys_v2 |= key_val;
					 // Edge accumulator: catches brief KEYDOWN+KEYUP-same-iter race.
					 // Filter !repeat: only initial press fires the force-edge clear in
					 // sub_12352. Without this, SDL auto-repeat fires KEYDOWN every ~50ms
					 // with repeat=1 → edges OR'd every repeat → new_kd=bit every frame
					 // → sub_12352 clears word_2889a every frame → held key retriggers
					 // edge every frame (scroll explosion). Held keys are tracked via
					 // word_30bbe/input_keys (stays set until KEYUP) — edge fires once on
					 // first press, word_2889a tracks across frames, no re-trigger.
					 // Mirror orig INT9 ISR (seg000_6440_proc eip 0x6458): if word_288AC
					 // == 0x8000 (intro mode), KEYDOWN dispatches via loc_164CA. Non-special
					 // keys hit default → MOV word_30bbe, 0xFFFF (intro skip signal).
					 // Special keys (CTRL/ALT/DEL/F10/X/S/M) set their state byte only,
					 // NO word_30bbe write. Normal mode: OR key_val into word_30bbe.
					 uint16_t cur_288ac;
#ifndef V2_ONLY
					 cur_288ac = word_288ac;
#else
					 cur_288ac = v2_shadow_word_288ac();
#endif
					 bool intro_mode = (cur_288ac == GAME_MODE_DEMO);
					 if (intro_mode) {
						 if (!spec_off && !event.key.repeat) {
							 // Non-special key in intro → orig writes word_30bbe = 0xFFFF.
							 // shadow update mirrors. V2_ONLY: the read of the input takes the shadow's
							 // word (engine/input.cpp), no input_keys overwrite needed.
#ifndef V2_ONLY
							 __atomic_store_n(&word_30bbe, (uint16_t)0xFFFF, __ATOMIC_RELAXED);
#endif
							 v2_shadow_input_or(0xFFFF);
							 sdl_input_press_edges.fetch_or(0xFFFF, std::memory_order_relaxed);
						 }
						 // Special keys: state byte set below in spec_off block. No word_30bbe OR.
					 } else {
						 if (key_val && !event.key.repeat) sdl_input_press_edges.fetch_or(key_val, std::memory_order_relaxed);
						 // Phase 1 (orig ISR mirror): direct atomic write to word_30bbe
						 // (real DS) + shadow DS. sub_12352 reads natively.
						 m2c_input_or(key_val);
					 }
					 // ENTER trace: arm sub_12352 logger for next ~50 calls.
					 if (event.key.keysym.sym == SDLK_RETURN && !event.key.repeat) {
						 [[maybe_unused]] int seq = g_enter_seq.fetch_add(1, std::memory_order_relaxed) + 1;
						 uint32_t ms = enter_trace_ms_now();
						 g_enter_keydown_ms.store(ms, std::memory_order_relaxed);
						 g_enter_trace_arm.store(50, std::memory_order_relaxed);
#ifndef V2_ONLY
						 v2_log(Log::Input,
							 "ENTER-TRACE-KEYDOWN seq=%d t=%ums word_30bbe=%04X (post-OR) "
							 "input_keys=%04X edges=%04X f=%d\n",
							 seq, ms, word_30bbe, (uint16_t)input_keys,
							 sdl_input_press_edges.load(std::memory_order_relaxed),
							 v2_frame_now());
#endif
					 }
				   } else {
					 input_keys &= ~key_val;
					 input_keys_v2 &= ~key_val;
					 m2c_input_and_not(key_val);
					 if (event.key.keysym.sym == SDLK_RETURN) {
						 uint32_t ms = enter_trace_ms_now();
						 [[maybe_unused]] uint32_t dkd = ms - g_enter_keydown_ms.load(std::memory_order_relaxed);
						 [[maybe_unused]] int seq = g_enter_seq.load(std::memory_order_relaxed);
#ifndef V2_ONLY
						 v2_log(Log::Input,
							 "ENTER-TRACE-KEYUP seq=%d t=%ums dkd=%ums word_30bbe=%04X "
							 "(post-AND) input_keys=%04X f=%d\n",
							 seq, ms, dkd, word_30bbe, (uint16_t)input_keys, v2_frame_now());
#endif
					 }
				   }
				   // Spec key SDL state. Modifiers: KEYDOWN sets, KEYUP clears.
				   // Triggers: KEYDOWN sets only (snapshot consumes via exchange).
				   if (event.type == SDL_KEYDOWN) {
					 v2_log(Log::Input, "KEY-DBG sym=%d spec_off=0x%04X repeat=%d\n",
					         (int)event.key.keysym.sym, spec_off, (int)event.key.repeat);
				   }
				   if (spec_off) {
					 // EXACT orig INT9 replication: KEYDOWN scancode → byte_316XX=1,
					 // KEYUP (release scancode) → byte_316XX=0, for ALL spec keys
					 // (modifiers + triggers). orig line 14681/14698. Game code clears
					 // byte=0 after consuming action (e.g. sub_108c8 ALT+M toggle);
					 // typematic KEYDOWN repeat will re-set byte=1 → consume cycle
					 // → multi-toggle on hold, matching orig.
					 sdl_spec_key_event(spec_off, event.type == SDL_KEYDOWN);
				   }
				   break;

				 case SDL_QUIT:
				   v2_log(Log::Main, "SDL_QUIT received — _exit\n");
				   fflush(stderr);
				   _exit(0);
				 case SDL_WINDOWEVENT:
				   if (event.window.event == SDL_WINDOWEVENT_CLOSE) {
					 v2_log(Log::Main, "SDL_WINDOWEVENT_CLOSE (windowID=%u) — _exit\n", event.window.windowID);
					 fflush(stderr);
					 _exit(0);
				   }
				   break;
			      }
			   }
			   //printf("VGA pan: %x %x\n", myDrawInfo->myOffset, myDrawInfo->myPixelOffset);
			   // F12 PGM dump (orig drawBuffer at current VGA offset)
			   if (g_dump_pgm_request.load(std::memory_order_acquire)) {
				 auto cur_offset = myDrawInfo->myOffset * 4 + myDrawInfo->myPixelOffset;
				 // Note: g_dump_pgm_request cleared by v2 side AFTER its dump (so both dump same frame)
				 // CRTC row pitch = 0x56 VGA bytes = 344 drawBuffer bytes.
				 char pgm_path[512];
				 save_pgm(dbg::dump_path(pgm_path, sizeof pgm_path, "orig_ladder.ppm"),
				          myDrawInfo->drawBuffer + cur_offset,
				          0x56 * 4,
				          myDrawInfo->drawPalette);
			   }
			   // Cherry-pick 3f2114a: only update screen when game has finished a
			   // frame (waits in sub_10130). Prevents race with game thread writes
			   // (door/dialog artifacts). V2_ONLY: gate disabled (no m2c).
#ifndef V2_ONLY
			   if (word_3287c > 0)
#endif
#ifdef HEADLESS
			   { /* dummy video driver — the ARGB blit+scale burned
			        ~40% CPU presenting to nowhere; skip in headless. */ }
#else
				   updateDraw();
#endif
			   // RESTORED from orig: render_callback (sub_1797b) DECs word_3287C from
			   // render thread at ~60Hz. Without this, game thread sub_10130 sleeps
			   // 16ms each call (3+ per frame) → severe slowdown.
			   v2_dbg_render_callback_calls++;
			   // ============================================================
			   // Render thread no longer modifies DS. Previously called orig
			   // render_callback (sub_1797b m2c) and v2_render_callback to
			   // DEC word_3287c + dispatch palette at ~60Hz, imitating the
			   // original VGA vsync interrupt. But that asynchronously mutated
			   // shadow_ds[0xA39C] and shadow_ds[0x7EFE] outside v2 mirror's
			   // own write paths, racing with game thread snapshots in
			   // trace_compare → forced these bytes into v2_ds_hash_skip.
			   //
			   // New design (see seg000.cpp sub_10130 comment): each game
			   // thread (orig m2c + v2 mirror) does its own DEC + palette
			   // dispatch synchronously inside sub_10130, so per-thread writes
			   // and DECs are 1:1 and snapshots match byte-for-byte. Render
			   // thread is purely a presenter — it reads SDL framebuffer and
			   // calls updateDraw, nothing else.
			   // ============================================================
			   // Increment render-tick counter + notify any waiter (v2 game thread
			   // waits in v2_phase_post_vm until tick advances, ensuring
			   // shadow[0x7EFE] palette flag is cleared before trace_compare).
			   {
			     v2_render_tick.fetch_add(1, std::memory_order_release);
			     v2_render_tick_cv.notify_all();
			   }
#ifndef HEADLESS
			   // Frame counter in the orig-window title (every ~10 frames) —
			   // matches the .inp frame column when recording replays.
			   {
			       // the engine's game_frame: engine/engine.h
			       static int last_shown = -1;
			       int f = v2_frame_now();
			       if (f - last_shown >= 10 || f < last_shown) {
			           last_shown = f;
			           char t[64];
			           snprintf(t, sizeof(t), "Lost Vikings orig - frame %d", f);
			           if (myWindow) SDL_SetWindowTitle(myWindow, t);
			           { static const bool _tl = dbg::is_set("V2_TITLE_DBG");
			             if (_tl) v2_log(Log::Main, "TITLE-SET f=%d win=%p err=%s\n",
			                              f, (void*)myWindow, SDL_GetError()); }
			       }
			   }
#endif
#ifdef HEADLESS
			   SDL_Delay(0);   // headless: no display → no vsync pacing, run flat out
#else
			   SDL_Delay(15);
#endif
		   }
		}

  }

void render_init(void* state)
{
    // Allocate myDrawInfo synchronously on the game thread BEFORE spawning the
    // detached render thread. The game thread writes myDrawInfo->drawBuffer via
    // drawPixel from frame 0; previously the render thread calloc'd it async, so
    // under heavy parallel startup (CI fuzz oversubscribing cores) the first
    // drawPixel could run before the thread was scheduled → NULL deref @ f0.
    if (!myDrawInfo) {
        myDrawInfo = (myDrawInfoS *)calloc(1, sizeof(myDrawInfoS));
        assert(myDrawInfo);
    }
    render_thread = std::thread(render_thread_proc, state);
	render_thread.detach();
}
