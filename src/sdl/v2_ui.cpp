// UX stage 3: options menu + debug tools overlay. See v2_ui.h.
#include "v2_ui.h"
#include "app/config_dir.h"
#include "app/log.h"
#include "v2_net.h"        // UX stage 8 tails: the lobby items and the status line
#include "v2_stats.h"      // 2026-09-11: the STATS overlay's figures
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <cstdlib>
#include "frame_callback.h"
#include "v2_input_recorder.h"
#include "v2_main.h"
#include "v2_timing.h"
#include "debug/vars.h"

V2Options v2_options;
std::atomic<bool> v2_ui_menu_open{false};
std::atomic<int>  v2_ui_req_save{-1};
std::atomic<int>  v2_ui_req_load{-1};
std::atomic<int>  v2_ui_req_level{-1};
std::atomic<int>  v2_ui_req_net_host{-1};
std::atomic<bool> v2_ui_req_net_join{false};
char              v2_ui_net_addr[64] = "127.0.0.1:7420";
std::atomic<int>  v2_ui_net_players{3};
std::atomic<int>  v2_ui_net_delay{2};
std::atomic<bool> v2_ui_rewind_hold{false};
V2UiLevel v2_ui_levels[64];
std::atomic<int> v2_ui_nlevels{0};

namespace {
// ---------------------------------------------------------------- options --
const char* OPT_NAME = "v2_options.cfg";
// The file the options were read from and, behind a save, the file they went to: the working directory's, the
// one beside the executable or the one in the user's settings directory (app/config_dir.h). Empty: none yet.
std::mutex g_opt_path_mtx;
std::string g_opt_path;
}  // namespace
char v2_options_lang_code[8] = "en";
char v2_options_sc55_roms[256] = "";
char v2_options_mt32_roms[256] = "";
// One line of v2_options.cfg — `key = value` — applied to v2_options (the language code and the two ROM directories
// to their texts beside it). A value out of an option's range gives the option's default; a line that names no
// option is passed over.
void v2_options_apply_line(const char* line) {
    char key[64]; int val = 0; char sval[16];
    if (sscanf(line, " language = %15[A-Za-z-]", sval) == 1) { strncpy(v2_options_lang_code, sval, 7); v2_options_lang_code[7] = 0; return; }
    { char pv[256]; if (sscanf(line, " sc55_roms = %255s", pv) == 1) { snprintf(v2_options_sc55_roms, sizeof v2_options_sc55_roms, "%s", pv); return; } }
    { char pv[256]; if (sscanf(line, " mt32_roms = %255s", pv) == 1) { snprintf(v2_options_mt32_roms, sizeof v2_options_mt32_roms, "%s", pv); return; } }
    if (sscanf(line, " %63[a-z_] = %d", key, &val) == 2) {
        if (!strcmp(key, "parallax")) v2_options.parallax = val != 0;
        else if (!strcmp(key, "scenes")) v2_options.scenes = val != 0;
        else if (!strcmp(key, "snes_balance")) v2_options.snes_balance = val != 0;
        else if (!strcmp(key, "smooth")) v2_options.smooth = (Smooth)((val >= 0 && val <= 2) ? val : 1);   // 0 NONE, 1 AUTO (an old cfg's ON = the new default), 2 ON
        else if (!strcmp(key, "console_finale")) v2_options.console_finale = val != 0;
        else if (!strcmp(key, "filter")) v2_options.filter = (Filter)((val >= 0 && val <= 5) ? val : 1);   // out of range: the default, SHARP
        else if (!strcmp(key, "subpixel")) v2_options.subpixel = val != 0;   // 2026-09-15: the sub-pixel presentation (compose.h V2PresentLayers)
        else if (!strcmp(key, "motion")) v2_options.motion = (Motion)((val >= 0 && val <= 1) ? val : 1);   // 2026-09-15: MOTION < ORIGINAL | EXACT >
        else if (!strcmp(key, "camera")) v2_options.camera = (Camera)((val >= 0 && val <= 1) ? val : 1);   // 2026-09-15: CAMERA < ORIGINAL | SMOOTH >
        else if (!strcmp(key, "frame_delay")) v2_options.frame_delay = val != 0;   // 2026-09-15: FRAME DLY (v2_timing.h)
        else if (!strcmp(key, "viking_keys")) v2_options.viking_keys = val != 0;   // 2026-10-06: KEYS 1/2/3 (direct viking selection)
        else if (!strcmp(key, "integer_scale")) v2_options.integer_scale = val != 0;
        // (square_pixels — the step-3 ASPECT toggle — is gone, 2026-09-06: the
        // canvas is always the 320x240 raster; an old cfg's key is ignored here)
        else if (!strcmp(key, "border")) v2_options.border = (Border)((val >= 0 && val <= 1) ? val : 0);
        else if (!strcmp(key, "snes_sound")) { if (val != 0) v2_options.sound_mode = SoundMode::Snes; }   // the pre-UX11 key
        else if (!strcmp(key, "sound")) v2_options.sound_mode = (SoundMode)((val >= 0 && val <= 3) ? val : 0);
        else if (!strcmp(key, "wide")) v2_options.wide = (Wide)((val >= 0 && val <= 2) ? val : 0);
        else if (!strcmp(key, "audio_buffer")) v2_options.audio_buffer = (val == 256 || val == 512 || val == 1024) ? val : 512;
        else if (!strcmp(key, "pacing")) v2_options.pacing = (Pacing)((val >= 0 && val <= 1) ? val : 0);
        else if (!strcmp(key, "stats")) v2_options.stats = val != 0;
        else if (!strcmp(key, "music_volume")) v2_options.music_volume = (val >= 0 && val <= 100) ? val : 100;
        else if (!strcmp(key, "sfx_volume")) v2_options.sfx_volume = (val >= 0 && val <= 100) ? val : 100;
    }
}
void v2_options_ensure_loaded() {
    static std::atomic<bool> done{false};
    if (done.exchange(true)) return;
    const std::string path = v2_config_find(OPT_NAME);
    { std::lock_guard<std::mutex> lk(g_opt_path_mtx); g_opt_path = path; }
    if (path.empty()) return;
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return;
    if (path != OPT_NAME) v2_log(Log::Ui, "V2-OPTIONS: read from %s\n", path.c_str());
    char line[128];
    while (fgets(line, sizeof line, f)) v2_options_apply_line(line);
    fclose(f);
}
// UX9 step 4: the WIDE option's view width. The DOS raster is 320x240 Mode X —
// 4:3 with SQUARE pixels — so a picture of R:1 keeping the 240-row height and
// square pixels is W = 240 * R columns: 16:10 -> 384, 16:9 -> 426.
int v2_wide_view_width() {
    switch (v2_options.wide.load()) {
        case Wide::W16x10: return 384;   // 16:10 = 240 * 16/10
        case Wide::W16x9: return 426;    // 16:9  = 240 * 16/9
        default: return 320;
    }
}
void v2_options_save() {
    std::string from, to;
    { std::lock_guard<std::mutex> lk(g_opt_path_mtx); from = g_opt_path; }
    FILE* f = v2_config_open_for_write(OPT_NAME, from, &to);
    if (!f) return;
    if (to != from) {
        { std::lock_guard<std::mutex> lk(g_opt_path_mtx); g_opt_path = to; }
        v2_log(Log::Ui, "V2-OPTIONS: written to %s\n", to.c_str());
    }
    fprintf(f, "parallax=%d\nscenes=%d\nsnes_balance=%d\nlanguage=%s\nsmooth=%d\nconsole_finale=%d\n", (int)v2_options.parallax.load(), (int)v2_options.scenes.load(), (int)v2_options.snes_balance.load(), v2_locale_code_at(v2_options.language.load()), (int)v2_options.smooth.load(), (int)v2_options.console_finale.load());
    fprintf(f, "filter=%d\ninteger_scale=%d\nborder=%d\nsound=%d\nwide=%d\n", (int)v2_options.filter.load(), (int)v2_options.integer_scale.load(), (int)v2_options.border.load(), (int)v2_options.sound_mode.load(), (int)v2_options.wide.load());
    fprintf(f, "audio_buffer=%d\npacing=%d\nstats=%d\n", v2_options.audio_buffer.load(), (int)v2_options.pacing.load(), (int)v2_options.stats.load());
    fprintf(f, "music_volume=%d\nsfx_volume=%d\n", v2_options.music_volume.load(), v2_options.sfx_volume.load());
    fprintf(f, "subpixel=%d\nmotion=%d\ncamera=%d\nframe_delay=%d\n", (int)v2_options.subpixel.load(), (int)v2_options.motion.load(), (int)v2_options.camera.load(), (int)v2_options.frame_delay.load());
    fprintf(f, "viking_keys=%d\n", (int)v2_options.viking_keys.load());
    if (v2_options_sc55_roms[0]) fprintf(f, "sc55_roms=%s\n", v2_options_sc55_roms);
    if (v2_options_mt32_roms[0]) fprintf(f, "mt32_roms=%s\n", v2_options_mt32_roms);
    fclose(f);
}

// ------------------------------------------------------------------- font --
// 5x7 glyphs, one string per row, '#' = pixel.
struct Glyph { char ch; const char* rows[7]; };
namespace {
const Glyph FONT[] = {
    {'A', {" ### ", "#   #", "#   #", "#####", "#   #", "#   #", "#   #"}},
    {'B', {"#### ", "#   #", "#   #", "#### ", "#   #", "#   #", "#### "}},
    {'C', {" ####", "#    ", "#    ", "#    ", "#    ", "#    ", " ####"}},
    {'D', {"#### ", "#   #", "#   #", "#   #", "#   #", "#   #", "#### "}},
    {'E', {"#####", "#    ", "#    ", "#### ", "#    ", "#    ", "#####"}},
    {'F', {"#####", "#    ", "#    ", "#### ", "#    ", "#    ", "#    "}},
    {'G', {" ####", "#    ", "#    ", "# ###", "#   #", "#   #", " ####"}},
    {'H', {"#   #", "#   #", "#   #", "#####", "#   #", "#   #", "#   #"}},
    {'I', {"#####", "  #  ", "  #  ", "  #  ", "  #  ", "  #  ", "#####"}},
    {'J', {"    #", "    #", "    #", "    #", "    #", "#   #", " ### "}},
    {'K', {"#   #", "#  # ", "# #  ", "##   ", "# #  ", "#  # ", "#   #"}},
    {'L', {"#    ", "#    ", "#    ", "#    ", "#    ", "#    ", "#####"}},
    {'M', {"#   #", "## ##", "# # #", "# # #", "#   #", "#   #", "#   #"}},
    {'N', {"#   #", "##  #", "# # #", "#  ##", "#   #", "#   #", "#   #"}},
    {'O', {" ### ", "#   #", "#   #", "#   #", "#   #", "#   #", " ### "}},
    {'P', {"#### ", "#   #", "#   #", "#### ", "#    ", "#    ", "#    "}},
    {'Q', {" ### ", "#   #", "#   #", "#   #", "# # #", "#  # ", " ## #"}},
    {'R', {"#### ", "#   #", "#   #", "#### ", "# #  ", "#  # ", "#   #"}},
    {'S', {" ####", "#    ", "#    ", " ### ", "    #", "    #", "#### "}},
    {'T', {"#####", "  #  ", "  #  ", "  #  ", "  #  ", "  #  ", "  #  "}},
    {'U', {"#   #", "#   #", "#   #", "#   #", "#   #", "#   #", " ### "}},
    {'V', {"#   #", "#   #", "#   #", "#   #", "#   #", " # # ", "  #  "}},
    {'W', {"#   #", "#   #", "#   #", "# # #", "# # #", "## ##", "#   #"}},
    {'X', {"#   #", "#   #", " # # ", "  #  ", " # # ", "#   #", "#   #"}},
    {'Y', {"#   #", "#   #", " # # ", "  #  ", "  #  ", "  #  ", "  #  "}},
    {'Z', {"#####", "    #", "   # ", "  #  ", " #   ", "#    ", "#####"}},
    {'0', {" ### ", "#   #", "#  ##", "# # #", "##  #", "#   #", " ### "}},
    {'1', {"  #  ", " ##  ", "  #  ", "  #  ", "  #  ", "  #  ", " ### "}},
    {'2', {" ### ", "#   #", "    #", "   # ", "  #  ", " #   ", "#####"}},
    {'3', {"#####", "   # ", "  #  ", "   # ", "    #", "#   #", " ### "}},
    {'4', {"   # ", "  ## ", " # # ", "#  # ", "#####", "   # ", "   # "}},
    {'5', {"#####", "#    ", "#### ", "    #", "    #", "#   #", " ### "}},
    {'6', {"  ## ", " #   ", "#    ", "#### ", "#   #", "#   #", " ### "}},
    {'7', {"#####", "    #", "   # ", "  #  ", " #   ", " #   ", " #   "}},
    {'8', {" ### ", "#   #", "#   #", " ### ", "#   #", "#   #", " ### "}},
    {'9', {" ### ", "#   #", "#   #", " ####", "    #", "   # ", " ##  "}},
    {' ', {"     ", "     ", "     ", "     ", "     ", "     ", "     "}},
    {':', {"     ", "  #  ", "  #  ", "     ", "  #  ", "  #  ", "     "}},
    {'-', {"     ", "     ", "     ", "#####", "     ", "     ", "     "}},
    {'[', {" ### ", " #   ", " #   ", " #   ", " #   ", " #   ", " ### "}},
    {']', {" ### ", "   # ", "   # ", "   # ", "   # ", "   # ", " ### "}},
    {'<', {"   # ", "  #  ", " #   ", "#    ", " #   ", "  #  ", "   # "}},
    {'>', {" #   ", "  #  ", "   # ", "    #", "   # ", "  #  ", " #   "}},
    {'=', {"     ", "     ", "#####", "     ", "#####", "     ", "     "}},
    {'(', {"   # ", "  #  ", " #   ", " #   ", " #   ", "  #  ", "   # "}},
    {')', {" #   ", "  #  ", "   # ", "   # ", "   # ", "  #  ", " #   "}},
    {'.', {"     ", "     ", "     ", "     ", "     ", " ##  ", " ##  "}},
    {'/', {"    #", "    #", "   # ", "  #  ", " #   ", "#    ", "#    "}},
};
const Glyph* glyph(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    for (const Glyph& g : FONT) if (g.ch == c) return &g;
    return nullptr;
}
void put_text(uint32_t* rgba, int w, int h, SDL_PixelFormat* fmt, int x, int y, const char* s, uint32_t color) {
    for (; *s; s++, x += 6) {
        const Glyph* g = glyph(*s);
        if (!g) continue;
        for (int r = 0; r < 7; r++)
            for (int c = 0; c < 5; c++)
                if (g->rows[r][c] == '#') {
                    int px = x + c, py = y + r;
                    if (px >= 0 && px < w && py >= 0 && py < h) rgba[py * w + px] = color;
                }
    }
}
bool g_ui_transparent = false;   // v2_ui_draw(transparent): the buffer is an overlay blended over the picture on the GPU
void darken_box(uint32_t* rgba, int w, int h, SDL_PixelFormat* fmt, int x0, int y0, int bw, int bh) {
    const uint32_t veil = SDL_MapRGBA(fmt, 0, 0, 0, 192);   // three quarters black over the picture — what the r/4 below does to the pixel beneath
    for (int y = y0; y < y0 + bh && y < h; y++)
        for (int x = x0; x < x0 + bw && x < w; x++) {
            if (x < 0 || y < 0) continue;
            if (g_ui_transparent) { rgba[y * w + x] = veil; continue; }
            Uint8 r, g, b, a;
            SDL_GetRGBA(rgba[y * w + x], fmt, &r, &g, &b, &a);
            rgba[y * w + x] = SDL_MapRGBA(fmt, r / 4, g / 4, b / 4, 255);
        }
}
}  // namespace

// ------------------------------------------------------------------- menu --
enum Item { IT_PARALLAX, IT_SCENES, IT_BALANCE,
            IT_VIKKEYS,                                                    // 2026-10-06: KEYS 123 [ON/OFF] — direct viking selection by 1 / 2 / 3 (not in the DOS game; the host's in a network game)
            IT_LANG, IT_SMOOTH, IT_FINALE, IT_FILTER,
            IT_SUBPIXEL,                                                   // 2026-09-15: SUBPIXEL [ON/OFF] — the layers on the GPU at 1/k (compose.h V2PresentLayers)
            IT_MOTION,                                                     // 2026-09-15: MOTION < ORIGINAL | EXACT > — the sprites on their objects' exact trajectories
            IT_CAMERA,                                                     // 2026-09-15: CAMERA < ORIGINAL | SMOOTH > — the presenter's own camera (needs SUBPIXEL)
            IT_INTEGER, IT_BORDER, IT_WIDE, IT_SOUND,
            IT_MUSICVOL, IT_SFXVOL,                                        // 2026-09-11: MUSIC VOL / SFX VOL (0..100 %, step 10)
            IT_AUDIOBUF, IT_PACING,                                        // 2026-09-11: the audio device buffer, PACING < VSYNC | VRR >
            IT_FRAMEDLY,                                                   // 2026-09-15: FRAME DLY [ON/OFF] — the frame's start close to render1's vsync (v2_timing.h)
            IT_STATS,                                                      // 2026-09-11: the STATS overlay
            IT_NET_PLAYERS, IT_NET_DELAY, IT_NET_HOST, IT_NET_JOIN,      // UX stage 8 tails: the co-op lobby
            IT_LEVEL, IT_SAVE, IT_LOAD, IT_COUNT };
namespace {
// cfg codes: 0 NEAREST, 1 SHARP, 2 LINEAR (stage 9), 3 XBRZ, 4 HQX, 5 NONE (stage 11 tail); the menu walks NONE..HQX
const char* const FILTER_NAMES[6] = { "NEAREST", "SHARP  ", "LINEAR ", "XBRZ   ", "HQX    ", "NONE   " };
const Filter FILTER_ORDER[6] = { Filter::None, Filter::Nearest, Filter::Sharp, Filter::Linear, Filter::Xbrz, Filter::Hqx };
Filter filter_step(Filter code, int d) {
    int i = 0; for (int k = 0; k < 6; k++) if (FILTER_ORDER[k] == code) i = k;
    return FILTER_ORDER[(i + d + 6) % 6];
}
const char* const BORDER_NAMES[2] = { "BLACK", "GLOW " };
int cursor = 0, sel_slot = 1, sel_level_idx = 0, net_port = 7420;
bool editing_addr = false;           // the JOIN line takes the address from the keyboard
std::string toast_text; uint32_t toast_until = 0;
}  // namespace
void v2_ui_toast(const char* text) { toast_text = text; toast_until = SDL_GetTicks() + 1500; }

namespace {
int n_items() { return g_debug_mode ? IT_COUNT : IT_LEVEL; }
// UX stage 8 tails: in a network game the options that shape the simulation
// are the host's for everybody (they came with HELLO); changing one here would
// split the worlds at the next level
bool net_locked() {
    if (!v2_net_active() || v2_net_peer_count() == 0) return false;
    v2_ui_toast("NOT IN A NETWORK GAME");
    return true;
}
// 2026-10-06: the same options are fixed while a recording or a replay runs — a recording
// carries them in its header once, at its start, and a replay plays the recorded world
bool sim_locked() {
    if (net_locked()) return true;
    const int m = v2_input_recorder_mode();
    if (m) { v2_ui_toast(m == 1 ? "NOT WHILE RECORDING" : "NOT WHILE REPLAYING"); return true; }
    return false;
}
}  // namespace

// the simulation-shaping options as one line, and back (v2_ui.h)
void v2_options_sim_string(char* buf, size_t n) {
    v2_options_ensure_loaded();
    snprintf(buf, n, "snes_balance=%d scenes=%d console_finale=%d wide=%d language=%s viking_keys=%d",
             (int)v2_options.snes_balance.load(), (int)v2_options.scenes.load(),
             (int)v2_options.console_finale.load(), (int)v2_options.wide.load(), v2_options_lang_code,
             (int)v2_options.viking_keys.load());
}
void v2_options_sim_apply(const char* opts) {
    v2_options_ensure_loaded();      // the cfg first, the given values over it
    int v; char lang[16];
    const char* c = opts;
    while (*c) {
        while (*c == ' ') c++;
        if (sscanf(c, "snes_balance=%d", &v) == 1) v2_options.snes_balance = v != 0;
        else if (sscanf(c, "scenes=%d", &v) == 1) v2_options.scenes = v != 0;
        else if (sscanf(c, "console_finale=%d", &v) == 1) v2_options.console_finale = v != 0;
        else if (sscanf(c, "wide=%d", &v) == 1) v2_options.wide = (Wide)((v >= 0 && v <= 2) ? v : 0);
        else if (sscanf(c, "viking_keys=%d", &v) == 1) v2_options.viking_keys = v != 0;
        else if (sscanf(c, "language=%15[A-Za-z-]", lang) == 1) { strncpy(v2_options_lang_code, lang, 7); v2_options_lang_code[7] = 0; }
        while (*c && *c != ' ') c++;
    }
}
namespace {
void activate() {
    switch (cursor) {
    case IT_PARALLAX: v2_options.parallax = !v2_options.parallax.load(); v2_options_save(); break;
    case IT_SCENES:   if (sim_locked()) break; v2_options.scenes = !v2_options.scenes.load(); v2_options_save(); break;
    case IT_BALANCE:  if (sim_locked()) break; v2_options.snes_balance = !v2_options.snes_balance.load(); v2_options_save(); v2_ui_toast("SNES BALANCE: NEXT LEVEL"); break;
    case IT_VIKKEYS:  if (sim_locked()) break; v2_options.viking_keys = !v2_options.viking_keys.load(); v2_options_save(); break;
    case IT_LANG:     { if (sim_locked()) break; int n = v2_locale_count(); if (n > 1) { v2_options.language = (v2_options.language.load() + 1) % n; v2_options_save(); } break; }
    case IT_SMOOTH:   v2_options.smooth = v2_option_step(v2_options.smooth.load(), 1, 3); v2_options_save(); break;
    case IT_FINALE:   if (sim_locked()) break; v2_options.console_finale = !v2_options.console_finale.load(); v2_options_save(); v2_ui_toast("FINALE: NEXT LOAD"); break;
    case IT_FILTER:   v2_options.filter = filter_step(v2_options.filter.load(), 1); v2_options_save(); break;
    case IT_SUBPIXEL: v2_options.subpixel = !v2_options.subpixel.load(); v2_options_save(); break;
    case IT_MOTION:   v2_options.motion = v2_option_step(v2_options.motion.load(), 1, 2); v2_options_save(); break;
    case IT_CAMERA:   v2_options.camera = v2_option_step(v2_options.camera.load(), 1, 2); v2_options_save(); break;
    case IT_INTEGER:  v2_options.integer_scale = !v2_options.integer_scale.load(); v2_options_save(); break;
    case IT_BORDER:   v2_options.border = v2_option_step(v2_options.border.load(), 1, 2); v2_options_save(); break;
    case IT_WIDE:     if (sim_locked()) break; v2_options.wide = v2_option_step(v2_options.wide.load(), 1, 3); v2_options_save(); v2_ui_toast("WIDE: NEXT LEVEL"); break;
    case IT_SOUND:    v2_options.sound_mode = v2_option_step(v2_options.sound_mode.load(), 1, 4); v2_options_save(); { const SoundMode m = v2_options.sound_mode.load(); v2_ui_toast(m == SoundMode::Snes ? "SOUND: SNES (NEXT LEVEL)" : m == SoundMode::Sc55 ? "SOUND: SC-55" : m == SoundMode::Mt32 ? "SOUND: MT-32" : "SOUND: PC"); } break;
    case IT_MUSICVOL: v2_options.music_volume = (v2_options.music_volume.load() + 10) % 110; v2_options_save(); break;
    case IT_SFXVOL:   v2_options.sfx_volume = (v2_options.sfx_volume.load() + 10) % 110; v2_options_save(); break;
    case IT_AUDIOBUF: { const int b = v2_options.audio_buffer.load(); v2_options.audio_buffer = (b == 256) ? 512 : (b == 512) ? 1024 : 256; v2_options_save(); v2_ui_toast("AUDIO BUF: NEXT START"); break; }
    case IT_PACING:   v2_options.pacing = v2_option_step(v2_options.pacing.load(), 1, 2); v2_options_save(); break;
    case IT_FRAMEDLY: v2_options.frame_delay = !v2_options.frame_delay.load(); v2_options_save(); break;
    case IT_STATS:    v2_options.stats = !v2_options.stats.load(); v2_options_save(); break;
    case IT_NET_PLAYERS: v2_ui_net_players = (v2_ui_net_players.load() == 3) ? 2 : 3; break;
    case IT_NET_DELAY:   v2_ui_net_delay = v2_ui_net_delay.load() % 8 + 1; break;
    case IT_NET_HOST:    if (v2_net_active()) { v2_ui_toast("ALREADY IN A NETWORK GAME"); break; }
                         v2_ui_req_net_host = net_port; v2_ui_menu_open = false; break;
    case IT_NET_JOIN:    if (v2_net_active()) { v2_ui_toast("ALREADY IN A NETWORK GAME"); break; }
                         editing_addr = true; break;
    case IT_LEVEL:    if (v2_ui_nlevels.load() > 0) { v2_ui_req_level = v2_ui_levels[sel_level_idx].slot; v2_ui_menu_open = false; } break;
    case IT_SAVE:     v2_ui_req_save = sel_slot; v2_ui_menu_open = false; break;
    case IT_LOAD:     v2_ui_req_load = sel_slot; v2_ui_menu_open = false; break;
    }
}
void adjust(int d) {
    switch (cursor) {
    case IT_PARALLAX: case IT_SCENES: case IT_BALANCE: case IT_VIKKEYS: case IT_FINALE: case IT_SUBPIXEL: case IT_MOTION: case IT_CAMERA: case IT_INTEGER: activate(); break;
    case IT_SMOOTH:   v2_options.smooth = v2_option_step(v2_options.smooth.load(), d, 3); v2_options_save(); break;
    case IT_SOUND:    v2_options.sound_mode = v2_option_step(v2_options.sound_mode.load(), d, 4); v2_options_save(); break;
    case IT_FILTER:   v2_options.filter = filter_step(v2_options.filter.load(), d); v2_options_save(); break;
    case IT_BORDER:   v2_options.border = v2_option_step(v2_options.border.load(), d, 2); v2_options_save(); break;
    case IT_WIDE:     if (sim_locked()) break; v2_options.wide = v2_option_step(v2_options.wide.load(), d, 3); v2_options_save(); v2_ui_toast("WIDE: NEXT LEVEL"); break;
    case IT_LANG: { if (sim_locked()) break; int n = v2_locale_count(); if (n > 1) { v2_options.language = (v2_options.language.load() + d + n) % n; v2_options_save(); } break; }
    case IT_MUSICVOL: { int v = v2_options.music_volume.load() + 10 * d; v2_options.music_volume = v < 0 ? 0 : v > 100 ? 100 : v; v2_options_save(); break; }
    case IT_SFXVOL:   { int v = v2_options.sfx_volume.load() + 10 * d; v2_options.sfx_volume = v < 0 ? 0 : v > 100 ? 100 : v; v2_options_save(); break; }
    case IT_AUDIOBUF: { const int b = v2_options.audio_buffer.load(); v2_options.audio_buffer = d > 0 ? ((b == 256) ? 512 : (b == 512) ? 1024 : 256) : ((b == 1024) ? 512 : (b == 512) ? 256 : 1024); v2_options_save(); v2_ui_toast("AUDIO BUF: NEXT START"); break; }
    case IT_PACING: case IT_FRAMEDLY: case IT_STATS: activate(); break;
    case IT_NET_PLAYERS: activate(); break;
    case IT_NET_DELAY:   v2_ui_net_delay = (v2_ui_net_delay.load() - 1 + d + 8) % 8 + 1; break;
    case IT_NET_HOST:    net_port = (net_port + d < 1024) ? 1024 : (net_port + d > 65535) ? 65535 : net_port + d; break;
    case IT_LEVEL: { int n = v2_ui_nlevels.load(); if (n > 0) sel_level_idx = (sel_level_idx + d + n) % n; break; }
    case IT_SAVE: case IT_LOAD: sel_slot = (sel_slot - 1 + d + 9) % 9 + 1; break;
    }
}
// the JOIN line's address editor: letters, digits, '.', ':', '-', BACKSPACE; RETURN connects, ESC cancels
bool edit_addr_key(SDL_Keycode k) {
    std::string a = v2_ui_net_addr;
    if (k == SDLK_ESCAPE) { editing_addr = false; return true; }
    if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
        editing_addr = false;
        if (!a.empty()) { v2_ui_req_net_join = true; v2_ui_menu_open = false; }
        return true;
    }
    if (k == SDLK_BACKSPACE) { if (!a.empty()) a.pop_back(); }
    else if ((k >= 'a' && k <= 'z') || (k >= '0' && k <= '9') || k == '.' || k == ':' || k == '-') { if (a.size() < 60) a.push_back((char)k); }
    else if (k >= SDLK_KP_1 && k <= SDLK_KP_9) { if (a.size() < 60) a.push_back((char)('1' + (k - SDLK_KP_1))); }
    else if (k == SDLK_KP_0) { if (a.size() < 60) a.push_back('0'); }
    else if (k == SDLK_KP_PERIOD) { if (a.size() < 60) a.push_back('.'); }
    else return true;
    snprintf(v2_ui_net_addr, sizeof v2_ui_net_addr, "%s", a.c_str());
    return true;
}

// the F1 / R3 toggle: the menu opens with its cursor on a valid item
void menu_toggle() { v2_ui_menu_open = !v2_ui_menu_open.load(); if (cursor >= n_items()) cursor = 0; }
}  // namespace

// Game controllers (2026-10-06, a player's request): a controller drives the
// menu too. R3 (the right stick's click — the game itself has no use for it,
// v2_coop.cpp button_bits) opens and closes it; while it is open the d-pad or
// the left stick moves the cursor and changes values, A toggles / confirms,
// B closes (cancels the JOIN address edit first). The raw SDL event is read
// here so the menu does not depend on the pads' game-bit state machine
// (v2_coop_pad_events keeps running beside it: the pads' held state stays
// coherent for the moment the menu closes). A held direction repeats after
// 400 ms every 100 ms (v2_ui_pad_tick from the presenter loop).
namespace {
enum PadNav { NAV_NONE = 0, NAV_UP, NAV_DOWN, NAV_LEFT, NAV_RIGHT };
int      g_nav_held = NAV_NONE;        // the direction currently held (d-pad or stick), for the repeat
uint32_t g_nav_next_ms = 0;            // when the held direction fires again
int16_t  g_nav_ax = 0, g_nav_ay = 0;   // the left stick, for its own edge detection
const int NAV_DEADZONE = 16000;        // the pads' dead zone (v2_coop.cpp dir_bits)
const uint32_t NAV_REPEAT_DELAY_MS = 400, NAV_REPEAT_MS = 100;

// V2_UI_TRACE=1: one line per menu action taken from a controller (the stands)
void ui_trace(const char* what) {
    static const bool on = dbg::is_set("V2_UI_TRACE");
    if (on) v2_log(Log::Input, "V2-UI-PAD: %s -> menu=%d cursor=%d parallax=%d scenes=%d snes_balance=%d\n", what,
                    v2_ui_menu_open.load() ? 1 : 0, cursor, (int)v2_options.parallax.load(), (int)v2_options.scenes.load(), (int)v2_options.snes_balance.load());
}
void nav_fire(int nav) {
    if (editing_addr) { if (nav == NAV_LEFT || nav == NAV_RIGHT) return; }   // the address line takes letters only
    switch (nav) {
    case NAV_UP:    cursor = (cursor - 1 + n_items()) % n_items(); break;
    case NAV_DOWN:  cursor = (cursor + 1) % n_items(); break;
    case NAV_LEFT:  adjust(-1); break;
    case NAV_RIGHT: adjust(+1); break;
    default: break;
    }
    ui_trace(nav == NAV_UP ? "up" : nav == NAV_DOWN ? "down" : nav == NAV_LEFT ? "left" : "right");
}
void nav_press(int nav) {
    nav_fire(nav);
    g_nav_held = nav; g_nav_next_ms = SDL_GetTicks() + NAV_REPEAT_DELAY_MS;
}
void nav_release(int nav) { if (g_nav_held == nav) g_nav_held = NAV_NONE; }
int nav_of_button(Uint8 b) {
    switch (b) {
    case SDL_CONTROLLER_BUTTON_DPAD_UP:    return NAV_UP;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:  return NAV_DOWN;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT:  return NAV_LEFT;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return NAV_RIGHT;
    default: return NAV_NONE;
    }
}
// the stick as a d-pad: one direction at a time, the larger axis wins, edges on crossing the dead zone
int nav_of_stick() {
    const int ax = g_nav_ax, ay = g_nav_ay;
    if (ax > -NAV_DEADZONE && ax < NAV_DEADZONE && ay > -NAV_DEADZONE && ay < NAV_DEADZONE) return NAV_NONE;
    if ((ax < 0 ? -ax : ax) >= (ay < 0 ? -ay : ay)) return ax < 0 ? NAV_LEFT : NAV_RIGHT;
    return ay < 0 ? NAV_UP : NAV_DOWN;
}
int g_stick_nav = NAV_NONE;            // the stick's current direction (edge detection)
} // namespace

bool v2_ui_handle_pad(const SDL_Event* e) {
    v2_options_ensure_loaded();
    if (e->type == SDL_CONTROLLERBUTTONDOWN && e->cbutton.button == SDL_CONTROLLER_BUTTON_RIGHTSTICK) {
        menu_toggle();
        if (!v2_ui_menu_open.load()) { g_nav_held = NAV_NONE; g_stick_nav = NAV_NONE; }
        ui_trace("R3");
        return true;
    }
    if (!v2_ui_menu_open.load()) {
        // the menu is closed: only track the stick so its first move inside the menu is an edge
        if (e->type == SDL_CONTROLLERAXISMOTION) {
            if (e->caxis.axis == SDL_CONTROLLER_AXIS_LEFTX) g_nav_ax = e->caxis.value;
            else if (e->caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) g_nav_ay = e->caxis.value;
            g_stick_nav = nav_of_stick();
        }
        return false;
    }
    if (e->type == SDL_CONTROLLERBUTTONDOWN || e->type == SDL_CONTROLLERBUTTONUP) {
        const bool down = e->type == SDL_CONTROLLERBUTTONDOWN;
        const Uint8 b = e->cbutton.button;
        const int nav = nav_of_button(b);
        if (nav != NAV_NONE) { if (down) nav_press(nav); else nav_release(nav); return true; }
        if (!down) return true;                  // the menu swallows every release while open
        if (b == SDL_CONTROLLER_BUTTON_A) { if (editing_addr) edit_addr_key(SDLK_RETURN); else activate(); ui_trace("A"); return true; }
        if (b == SDL_CONTROLLER_BUTTON_B) { if (editing_addr) editing_addr = false; else v2_ui_menu_open = false; g_nav_held = NAV_NONE; ui_trace("B"); return true; }
        return true;                             // the other buttons do nothing in the menu, and never reach the game
    }
    if (e->type == SDL_CONTROLLERAXISMOTION) {
        if (e->caxis.axis == SDL_CONTROLLER_AXIS_LEFTX) g_nav_ax = e->caxis.value;
        else if (e->caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) g_nav_ay = e->caxis.value;
        else return true;
        const int nav = nav_of_stick();
        if (nav != g_stick_nav) {
            if (g_stick_nav != NAV_NONE) nav_release(g_stick_nav);
            if (nav != NAV_NONE) nav_press(nav);
            g_stick_nav = nav;
        }
        return true;
    }
    return true;                                 // any other controller event while the menu is open
}

void v2_ui_pad_tick() {
    if (!v2_ui_menu_open.load() || g_nav_held == NAV_NONE) return;
    const uint32_t now = SDL_GetTicks();
    if ((int32_t)(now - g_nav_next_ms) < 0) return;
    nav_fire(g_nav_held);
    g_nav_next_ms = now + NAV_REPEAT_MS;
}

// Keyboard only: the controller events go through the event loop's controller case, which
// calls v2_ui_handle_pad AND the pads' state machine for every event (an early dispatch here
// starved the state machine of the events taken by the menu — a d-pad direction released
// inside the menu stayed "held" and its next press after the menu produced no edge).
bool v2_ui_handle_event(const SDL_Event* e) {
    if (e->type != SDL_KEYDOWN && e->type != SDL_KEYUP) return false;
    v2_options_ensure_loaded();
    const SDL_Keycode k = e->key.keysym.sym;
    const bool down = e->type == SDL_KEYDOWN, rep = e->key.repeat != 0;
    if (k == SDLK_F1) {                          // every mode: the options menu
        if (down && !rep) menu_toggle();
        return true;
    }
    if (g_debug_mode) {                          // debug tools outside the menu
        if (k == SDLK_F8) { v2_ui_rewind_hold = down; return true; }
        if (k == SDLK_F2) { if (down && !rep) v2_ui_req_save = sel_slot; return true; }
        if (k == SDLK_F3) { if (down && !rep) v2_ui_req_load = sel_slot; return true; }
    }
    if (!v2_ui_menu_open.load()) return false;
    if (!down) return true;                      // swallow releases while open
    if (editing_addr) return edit_addr_key(k);
    switch (k) {
    case SDLK_ESCAPE: v2_ui_menu_open = false; break;
    case SDLK_UP:     cursor = (cursor - 1 + n_items()) % n_items(); break;
    case SDLK_DOWN:   cursor = (cursor + 1) % n_items(); break;
    case SDLK_LEFT:   adjust(-1); break;
    case SDLK_RIGHT:  adjust(+1); break;
    case SDLK_RETURN: case SDLK_SPACE: case SDLK_KP_ENTER: activate(); break;
    default: break;
    }
    return true;
}

bool v2_ui_draw(uint32_t* rgba, int w, int h, SDL_PixelFormat* fmt, bool transparent) {
    g_ui_transparent = transparent;
    bool drew = false;
    // debug: V2_UI_TEST=<frame> opens the menu by itself after that many
    // presented frames (headless/dummy-video review of the overlay)
    { static int frames = 0; frames++;
      static const int test = dbg::num_if_value("V2_UI_TEST", -1);
      if (test > 0 && frames == test) v2_ui_menu_open = true; }
    const uint32_t WHITE = SDL_MapRGBA(fmt, 255, 255, 255, 255);
    const uint32_t YELLOW = SDL_MapRGBA(fmt, 255, 230, 80, 255);
    const uint32_t GREY = SDL_MapRGBA(fmt, 160, 160, 160, 255);
    // STATS overlay (2026-09-11): the pacing, the sub-frame delivery and the audio health, top
    // right — painted first, so the options menu below draws over it when both are up
    if (v2_options.stats.load()) {
        char st[8][48]; int m = 0;
        static const char* const SMOOTH_NAMES[3] = { "NONE", "AUTO", "ON" };
        // MEAS = the refresh measured over the long window (presenter.cpp; -- until it settles)
        if (v2_stats.vsync_locked.load()) {
            const int mh = v2_stats.measured_hz_x100.load();
            if (mh) snprintf(st[m++], 48, "LOCK ON %.2f HZ  MEAS %.2f HZ  PRESENT %.2f MS", v2_stats.display_hz_x100.load() / 100.0, mh / 100.0, v2_stats.present_ms_x100.load() / 100.0);
            else snprintf(st[m++], 48, "LOCK ON %.2f HZ  MEAS --  PRESENT %.2f MS", v2_stats.display_hz_x100.load() / 100.0, v2_stats.present_ms_x100.load() / 100.0);
        }
        else snprintf(st[m++], 48, "NO VSYNC LOCK  TIMER 60 HZ  PRESENT %.2f MS", v2_stats.present_ms_x100.load() / 100.0);
        snprintf(st[m++], 48, "PACING %s  SMOOTH %s %s  KX %d", v2_options.pacing.load() == Pacing::Vrr ? "VRR" : "VSYNC", SMOOTH_NAMES[(int)v2_options.smooth.load() % 3], v2_smooth_effective() ? "ON" : "OFF", v2_stats.kx.load());   // KX = the sub-pixel presentation's k (0 = the flat frame)
        snprintf(st[m++], 48, "SUBFRAMES %d/FRAME  DROPS %u  DOUBLES %u  LATE %u", v2_stats.subframes_per_frame.load(), (unsigned)v2_stats.flip_drops.load(), (unsigned)v2_stats.flip_doubles.load(), (unsigned)v2_stats.present_late.load());
        snprintf(st[m++], 48, "FRAME %.1f MS  WORK %.1f MS  SLOW %u", v2_stats.frame_ms_x100.load() / 100.0, v2_stats.work_ms_x100.load() / 100.0, (unsigned)v2_stats.slow_frames.load());
        snprintf(st[m++], 48, "PRESENTER %.2f MS AFTER LATCH", v2_stats.presenter_ms_x100.load() / 100.0);   // its own work before the present (sizes the latch margin)
        if (v2_options.frame_delay.load()) snprintf(st[m++], 48, "FRAME DELAY %.1f MS  LATE %u", v2_stats.frame_delay_ms_x100.load() / 100.0, (unsigned)v2_stats.frame_delay_late.load());   // the game's late frame start (v2_timing.h)
        snprintf(st[m++], 48, "AUDIO %d @ %d  UNDERRUNS %u  CLIP %u  CB OVER %u", v2_stats.audio_samples.load(), v2_stats.audio_rate.load(), (unsigned)v2_stats.audio_underruns.load(), (unsigned)v2_stats.audio_clips.load(), (unsigned)v2_stats.audio_cb_overruns.load());
        int maxlen = 0; for (int i = 0; i < m; i++) maxlen = maxlen > (int)strlen(st[i]) ? maxlen : (int)strlen(st[i]);
        const int bw = maxlen * 6 + 10, bh = m * 9 + 6, y0 = 4;
        int x0 = v2_present_w - bw - 4; if (x0 < 0) x0 = 0;
        darken_box(rgba, w, h, fmt, x0, y0, bw, bh);
        for (int i = 0; i < m; i++) put_text(rgba, w, h, fmt, x0 + 5, y0 + 3 + i * 9, st[i], i == 0 ? YELLOW : WHITE);
        drew = true;
    }
    if (v2_ui_menu_open.load()) {
        // the title, every item of the enum (IT_COUNT in debug mode, IT_LEVEL otherwise), the
        // REWIND hint of debug mode and the network status — sized from the enum so a new item
        // grows the buffer: a fixed 28 (written for 22 items) overflowed by three rows in debug
        // mode once the items reached 28 (2026-10-07: a SIGSEGV at F1 on an ARM build)
        enum { MENU_LINES = 1 + IT_COUNT + 1 + 1 };
        char lines[MENU_LINES][48]; int n = 0;
        snprintf(lines[n++], 40, "OPTIONS  (F1/ESC CLOSE)");
        snprintf(lines[n++], 40, "PARALLAX  [%s]", v2_options.parallax.load() ? "ON " : "OFF");
        snprintf(lines[n++], 40, "SCENES    [%s]", v2_options.scenes.load() ? "ON " : "OFF");
        snprintf(lines[n++], 40, "SNES BAL. [%s]", v2_options.snes_balance.load() ? "ON " : "OFF");
        snprintf(lines[n++], 40, "KEYS 123  [%s]", v2_options.viking_keys.load() ? "ON " : "OFF");   // the labels are 10 columns wide
        { char lc[8]; snprintf(lc, sizeof lc, "%s", v2_locale_code_at(v2_options.language.load()));
          for (char* c = lc; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
          snprintf(lines[n++], 40, "LANGUAGE  < %s >", lc); }
        { static const char* const SMOOTH_NAMES[3] = { "NONE", "AUTO", "ON  " };
          const Smooth sm = v2_options.smooth.load();
          const char* const name = SMOOTH_NAMES[(int)sm % 3];
          // AUTO shows what it decided for this display; the refresh the game's vsync is locked to follows
          if (v2_vsync_locked()) snprintf(lines[n++], 44, "SMOOTH    < %s >%s %.0f HZ", name, sm == Smooth::Auto ? (v2_smooth_effective() ? " ON " : " OFF") : "", v2_vsync_display_hz());
          else snprintf(lines[n++], 44, "SMOOTH    < %s >%s NO VSYNC", name, sm == Smooth::Auto ? " OFF" : ""); }
        snprintf(lines[n++], 40, "FINALE    [%s]", v2_options.console_finale.load() ? "SNES" : "PC ");
        { // under SUBPIXEL the picture is the k x target: LINEAR, XBRZ and HQX (they want the 1x frame) show as SHARP does
          const Filter fl = v2_options.filter.load();
          const bool wants_1x = fl == Filter::Linear || fl == Filter::Xbrz || fl == Filter::Hqx;
          snprintf(lines[n++], 44, "FILTER    < %s >%s", FILTER_NAMES[(int)fl % 6], (v2_options.subpixel.load() && wants_1x) ? "  (SUBPIXEL: SHARP)" : ""); }
        // the k of the frame shown (0 while a chunk screen — the title, the menus — is up: those are the flat page)
        { const int kx = v2_stats.kx.load();
          if (v2_options.subpixel.load() && kx) snprintf(lines[n++], 40, "SUBPIXEL  [ON ]  K=%d", kx);
          else snprintf(lines[n++], 40, "SUBPIXEL  [%s]", v2_options.subpixel.load() ? "ON " : "OFF"); }
        snprintf(lines[n++], 40, "MOTION    < %s >", v2_options.motion.load() == Motion::Exact ? "EXACT   " : "ORIGINAL");
        snprintf(lines[n++], 44, "CAMERA    < %s >%s", v2_options.camera.load() == Camera::Smooth ? "SMOOTH  " : "ORIGINAL",
                 (v2_options.camera.load() == Camera::Smooth && !v2_options.subpixel.load()) ? "  (NEEDS SUBPIXEL)" : "");
        snprintf(lines[n++], 40, "INT.SCALE [%s]", v2_options.integer_scale.load() ? "ON " : "OFF");
        snprintf(lines[n++], 40, "BORDER    < %s >", BORDER_NAMES[(int)v2_options.border.load() % 2]);
        { static const char* const WIDE_NAMES[3] = { "OFF  ", "16:10", "16:9 " };
          snprintf(lines[n++], 40, "WIDE      < %s >", WIDE_NAMES[(int)v2_options.wide.load() % 3]); }
        { static const char* const SOUND_NAMES[4] = { "PC  ", "SNES", "SC55", "MT32" };
          snprintf(lines[n++], 40, "SOUND     < %s >", SOUND_NAMES[(int)v2_options.sound_mode.load() % 4]); }
        snprintf(lines[n++], 40, "MUSIC VOL < %3d%% >", v2_options.music_volume.load());
        snprintf(lines[n++], 40, "SFX VOL   < %3d%% >", v2_options.sfx_volume.load());
        snprintf(lines[n++], 40, "AUDIO BUF < %d >%s", v2_options.audio_buffer.load(),
                 v2_stats.audio_samples.load() && v2_stats.audio_samples.load() != v2_options.audio_buffer.load() ? " (NEXT START)" : "");
        snprintf(lines[n++], 40, "PACING    < %s >", v2_options.pacing.load() == Pacing::Vrr ? "VRR  " : "VSYNC");
        { const int fd = v2_stats.frame_delay_ms_x100.load();   // the last frame's delay (0 = none: no lock, or the work fills the refresh)
          if (v2_options.frame_delay.load() && fd) snprintf(lines[n++], 40, "FRAME DLY [ON ]  %.1f MS", fd / 100.0);
          else snprintf(lines[n++], 40, "FRAME DLY [%s]", v2_options.frame_delay.load() ? "ON " : "OFF"); }
        snprintf(lines[n++], 40, "STATS     [%s]", v2_options.stats.load() ? "ON " : "OFF");
        // UX stage 8 tails: the co-op lobby
        snprintf(lines[n++], 40, "CO-OP     < %d PLAYERS >", v2_ui_net_players.load());
        snprintf(lines[n++], 40, "DELAY     < %d READS >", v2_ui_net_delay.load());
        snprintf(lines[n++], 40, "HOST GAME < PORT %d >  ENTER", net_port);
        if (editing_addr) snprintf(lines[n++], 40, "JOIN      %s_", v2_ui_net_addr);
        else              snprintf(lines[n++], 40, "JOIN      %s  ENTER", v2_ui_net_addr);
        if (g_debug_mode) {
            int nl = v2_ui_nlevels.load();
            if (nl > 0 && sel_level_idx < nl)
                snprintf(lines[n++], 40, "LEVEL     < %02d %s >  ENTER=GO", v2_ui_levels[sel_level_idx].slot, v2_ui_levels[sel_level_idx].pw);
            else snprintf(lines[n++], 40, "LEVEL     (NOT READY)");
            snprintf(lines[n++], 40, "SAVE SLOT < %d >  ENTER (F2)", sel_slot);
            snprintf(lines[n++], 40, "LOAD SLOT < %d >  ENTER (F3)", sel_slot);
            snprintf(lines[n++], 40, "REWIND: HOLD F8");
        }
        // the network status under the items (not selectable)
        snprintf(lines[n++], 40, "%.39s", v2_net_status());
        int maxlen = 0; for (int i = 0; i < n; i++) maxlen = maxlen > (int)strlen(lines[i]) ? maxlen : (int)strlen(lines[i]);
        const int x0 = 8, y0 = 8, bw = maxlen * 6 + 14, bh = n * 9 + 8;
        darken_box(rgba, w, h, fmt, x0, y0, bw, bh);
        for (int i = 0; i < n; i++) {
            bool cur = (i >= 1 && i - 1 == cursor && i - 1 < n_items());
            if (cur) put_text(rgba, w, h, fmt, x0 + 3, y0 + 4 + i * 9, ">", YELLOW);
            put_text(rgba, w, h, fmt, x0 + 10, y0 + 4 + i * 9, lines[i], (i == 0 || i == n - 1) ? GREY : (cur ? YELLOW : WHITE));
        }
        drew = true;
    }
    if (!toast_text.empty() && SDL_GetTicks() < toast_until) {
        int len = (int)toast_text.size();
        darken_box(rgba, w, h, fmt, 8, h - 20, len * 6 + 8, 13);
        put_text(rgba, w, h, fmt, 12, h - 17, toast_text.c_str(), YELLOW);
        drew = true;
    }
    return drew;
}
