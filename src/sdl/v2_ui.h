// UX stage 3: the options menu (every mode) and the debug tools (--debug only:
// state save/load slots, rewind, level jump). Render-thread side = input +
// overlay drawing; game-thread side = v2_ui_service in app/ui_service.cpp, driven by the
// atomics below. Nothing here touches the DS except through the game thread.
#pragma once
#include <cstdint>
#include <atomic>
#include <SDL2/SDL.h>

// The options that choose among several values. The numbers are the ones v2_options.cfg holds, and stay.
enum class Smooth : int { None = 0, Auto = 1, On = 2 };
enum class Filter : int { Nearest = 0, Sharp = 1, Linear = 2, Xbrz = 3, Hqx = 4, None = 5 };
enum class Border : int { Black = 0, Glow = 1 };
enum class Wide : int { Off = 0, W16x10 = 1, W16x9 = 2 };
enum class Pacing : int { Vsync = 0, Vrr = 1 };
enum class SoundMode : int { Pc = 0, Snes = 1, Sc55 = 2, Mt32 = 3 };
enum class Motion : int { Original = 0, Exact = 1 };
enum class Camera : int { Original = 0, Smooth = 1 };
// An option's next value, d steps on (back with a negative d) among its n, around the end.
template <class E> inline E v2_option_step(E value, int d, int n) { return (E)(((int)value + d + n) % n); }

struct V2Options {
    std::atomic<bool> parallax{true};   // the SNES parallax layer (mod levels)
    std::atomic<bool> scenes{true};     // play the Genesis interludes (slots 53-57)
    std::atomic<bool> snes_balance{false};   // the SNES 1993 level variants (13 levels), takes effect at the next level load
    std::atomic<int> language{0};            // UX6: index into the language banks (0 = the English original)
    std::atomic<Smooth> smooth{Smooth::Auto};           // UX9 (reworked 2026-09-11): 0 NONE, 1 AUTO (interpolate between the sub-frames only on a display whose refresh is no multiple of 60 Hz), 2 ON
    std::atomic<bool> console_finale{true};  // UX9: the SNES finale's BG2 dragon layer + crowd on the concert (next load)
    // UX9 step 3 — the presenter's picture (render thread only, no game state):
    std::atomic<Filter> filter{Filter::Sharp};           // 0 NEAREST, 1 SHARP (integer pre-scale + linear; the default since 2026-09-10), 2 LINEAR, 3 XBRZ, 4 HQX, 5 NONE
    std::atomic<bool> integer_scale{false};  // whole multiples of the 320x240 (or 320xH) canvas only
    std::atomic<Border> border{Border::Black};           // 0 BLACK, 1 GLOW (the frame blurred and dimmed behind the picture)
    std::atomic<Wide> wide{Wide::Off};           // UX9 step 4: 0 OFF (the 320-px raster), 1 16:10, 2 16:9 — the view width of the next level (v2_wide_view_width)
    std::atomic<int>  music_volume{100};     // 2026-09-11: MUSIC VOL 0..100 % — the AIL sequence volume (fnB1) of the music, the SNES track volume
    std::atomic<int>  sfx_volume{100};       // 2026-09-11: SFX VOL 0..100 % — the same for the effects; 100 = the original's call stream untouched
    std::atomic<int>  audio_buffer{512};     // 2026-09-11: the SDL audio device buffer in frames (256 / 512 / 1024), applied at the next start
    std::atomic<Pacing> pacing{Pacing::Vsync};           // 2026-09-11: 0 VSYNC (the game's vsync = the display's, presenter.cpp), 1 VRR (no vsync wait, one present per flip, the display follows the game)
    std::atomic<int>  stats{0};              // 2026-09-11: the STATS overlay (v2_stats.h)
    std::atomic<SoundMode> sound_mode{SoundMode::Pc};       // 0 PC (OPL3, the original), 1 SNES (UX10: the SNES DE music/effects, next level), 2 SC55 (UX11: Nuked-SC55 on the driver's MIDI events), 3 MT32 (UX11: the game's MT-32 driver on Munt)
    std::atomic<bool> subpixel{true};        // 2026-09-15: SUBPIXEL — a tile frame composed as layers on the GPU at the window's integer scale k, every layer at 1/k of a game pixel (compose.h V2PresentLayers); off = the flat frame
    std::atomic<Motion> motion{Motion::Exact};           // 2026-09-15: MOTION — 0 ORIGINAL (the engine's whole-pixel sub-frame steps), 1 EXACT (the sprites on the exact 16.8 trajectories of their objects; compose.h)
    std::atomic<Camera> camera{Camera::Smooth};           // 2026-09-15: CAMERA — 0 ORIGINAL (the engine's stepped viewport), 1 SMOOTH (the presenter's own camera on a leash around the exact logical one; needs SUBPIXEL; compose.h)
    std::atomic<bool> frame_delay{false};    // 2026-09-15: FRAME DLY — the frame's input read and VM moved close to render1's vsync (v2_timing.h); off by default until proven on the user's display
    std::atomic<bool> viking_keys{false};    // 2026-10-06: KEYS 1/2/3 — the digits select Erik / Baleog / Olaf directly (not in the DOS game: off by default; the bits 0x1/0x2/0x4 of the input word, masked off while the option is off — v2_input_bits_mask; a replay takes it from its '# viking_keys' header, a network game from the host)
};
extern V2Options v2_options;
void v2_options_ensure_loaded();        // v2_options.cfg, once: the working directory's, the one beside the executable or the user's (app/config_dir.h)
void v2_options_apply_line(const char* line);   // one `key = value` line of that file (a line that names no option is passed over)
void v2_options_save();                 // back to the file that was read, or into the user's settings directory (app/config_dir.h)
// The options that shape the simulation (a different world at the next level or read): one
// "k=v k=v ..." line — the host's go to the clients in HELLO (v2_net.cpp), a recording's go
// into its '# options' header (v2_input_recorder.cpp) and are applied over the replayer's cfg.
void v2_options_sim_string(char* buf, size_t n);
void v2_options_sim_apply(const char* s);
extern char v2_options_lang_code[8];   // the cfg's language code until the banks are scanned
extern char v2_options_sc55_roms[256]; // the cfg's sc55_roms=<dir> (empty = roms/sc55)
extern char v2_options_mt32_roms[256]; // the cfg's mt32_roms=<dir> (empty = roms/mt32)
int v2_locale_count();                 // app/locale.cpp: 1 + the banks found
const char* v2_locale_code_at(int i);

// render thread
bool v2_ui_handle_event(const SDL_Event* e);            // true = consumed (keys; controller events go to v2_ui_handle_pad)
// 2026-10-06: a game controller drives the menu — R3 opens / closes it; open: d-pad / left stick,
// A, B. True = the event belongs to the menu (it toggled it, or the menu is open): nothing of it
// reaches the game. The caller still feeds the pads' state machine (v2_coop_pad_events) and drops
// its output while the menu is open.
bool v2_ui_handle_pad(const SDL_Event* e);
void v2_ui_pad_tick();                                  // once per presenter iteration: the held direction's repeat
// transparent: the buffer is a transparent overlay (the sub-pixel presentation draws it over the
// picture on the GPU) — the boxes darken by alpha instead of reading the pixels beneath.
// Returns true when anything was drawn (the STATS box, the menu, a toast).
bool v2_ui_draw(uint32_t* rgba, int w, int h, SDL_PixelFormat* fmt, bool transparent = false);
void v2_ui_toast(const char* text);                     // ~1.5 s message

// game thread <- render thread
extern std::atomic<bool> v2_ui_menu_open;               // game thread waits at the tick boundary
// UX9 step 4: the view width the WIDE option asks for, in game pixels: 320 when
// off; for a 16:10 / 16:9 picture 400 / 426 with the 4:3 pixel (the 320x200
// raster shown as 4:3, pixel aspect 1.2) and 320 / 356 with square pixels.
// Read by sub_113b0 at level init (clamped to the map there).
int v2_wide_view_width();
extern std::atomic<int>  v2_ui_req_save;                // slot or -1
extern std::atomic<int>  v2_ui_req_load;
extern std::atomic<int>  v2_ui_req_level;               // level slot or -1
extern std::atomic<bool> v2_ui_rewind_hold;
// UX stage 8 tails: the co-op lobby lives in the menu (v2_net.h)
extern std::atomic<int>  v2_ui_req_net_host;            // a port to host on, or -1
extern std::atomic<bool> v2_ui_req_net_join;            // connect to v2_ui_net_addr (written before the flag is raised)
extern char              v2_ui_net_addr[64];
extern std::atomic<int>  v2_ui_net_players;             // 2..3
extern std::atomic<int>  v2_ui_net_delay;               // 1..8 reads

// level list for the menu (filled by the game thread)
struct V2UiLevel { int slot; char pw[5]; };
extern V2UiLevel v2_ui_levels[64];
extern std::atomic<int> v2_ui_nlevels;
