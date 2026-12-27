// ui_service.cpp — the game-thread side of the options menu and the debug tools.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <SDL2/SDL.h>
#include "app/log.h"
#include "app/ui_service.h"
#include "app/locale.h"
#include "app/lvx.h"
#include "app/parallax.h"
#include "app/state_image.h"
#include "debug/vars.h"
#include "engine/engine.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "render.h"
#include "v2_ail.h"
#include "v2_coop.h"   // UX stage 8: per-player input words / active vikings (inert with one player)
#include "v2_gamestate.h"
#include "v2_input_recorder.h"
#include "v2_main.h"
#include "v2_mt32.h"   // UX stage 11: the MT-32 world (v2_ui_service)
#include "v2_net.h"   // UX stage 8: the lobby (host / join), the state image to the peers
#include "v2_sc55.h"   // UX stage 11: the SC-55 option (v2_ui_service)
#include "v2_snes_sound.h"   // UX stage 10: the SNES DE sound option (hooks below)
#include "v2_ui.h"
#include "engine/words.h"

namespace {
// A value the service watches from one tick to the next: what it was at the last tick.
template <class T> struct Watched { T last; };
// The value is not the last tick's: it is recorded, then action(now, before) runs. An action that puts the watched
// thing back (a module that did not start) records that itself, in w.last.
template <class T, class F> inline void on_change(Watched<T>& w, T now, F&& action) {
    if (now == w.last) return;
    const T before = w.last;
    w.last = now;
    action(now, before);
}
}

namespace {
// ============================================================================
// UX stage 3: the game-thread side of the options menu / debug tools
// (v2_ui.h). Runs once per tick at the top of v2_game_loop_pre_vm.
// ============================================================================
void v2_ui_fill_levels(GameState& g) {
    int n = 0;
    for (int lvl = 0; lvl < 37 && n < 64; lvl++) {          // the DS password table (sub_1287a)
        V2UiLevel& e = v2_ui_levels[n++]; e.slot = lvl;
        for (int k = 0; k < 4; k++) e.pw[k] = (char)(g.byte((uint16_t)(0x85A5 + lvl * 4 + k)) & 0x7F);
        e.pw[4] = 0;
    }
    for (int lvl = 48; lvl < 64 && n < 64; lvl++) {          // LVX slots (their own passwords)
        const V2LvxEntry* lx = v2_lvx_find((uint16_t)lvl);
        if (!lx) continue;
        V2UiLevel& e = v2_ui_levels[n++]; e.slot = lvl;
        for (int k = 0; k < 4; k++) e.pw[k] = lx->pw[k] ? (char)lx->pw[k] : ' ';
        e.pw[4] = 0;
    }
    v2_ui_nlevels = n;
}
}  // namespace
void v2_ui_service(GameState& g) {
    v2_options_ensure_loaded();
    if (v2_ui_nlevels.load() == 0 && g.eng.world_loaded) v2_ui_fill_levels(g);
    // the menu pauses the game at the tick boundary (the presenter keeps running) —
    // not in a network game (UX stage 8 tails): one player's menu must not stall everybody
    while (v2_ui_menu_open.load() && !need_quit && !v2_net_active()) SDL_Delay(8);
    // UX stage 8 tails: the menu's HOST GAME / JOIN — the lobby is the menu
    { int port;
      if ((port = v2_ui_req_net_host.exchange(-1)) > 0) {
          const int np = v2_ui_net_players.load(), nd = v2_ui_net_delay.load();
          if (v2_net_listen(port, np, nd)) {
              v2_coop_set_players(np);
              g_v2_local_player = 0;
              v2_input_recorder_net(0, 1);
              v2_ui_toast("HOSTING - PLAYERS MAY JOIN");
          } else v2_ui_toast("HOST FAILED");
      }
      if (v2_ui_req_net_join.exchange(false)) {
          if (v2_net_join_async(v2_ui_net_addr)) v2_ui_toast("CONNECTING...");
          else v2_ui_toast("JOIN FAILED");
      } }
    // UX stage 11: the SC-55 option boots the module when chosen (a second of
    // firmware start-up; the ROMs are the user's — no ROMs: a toast, the OPL stays)
    {
        static Watched<SoundMode> sound{(SoundMode)-1};   // none before the first tick: the mode the game starts with is a change
        on_change(sound, v2_options.sound_mode.load(), [](SoundMode now, SoundMode before) {
            if (now == SoundMode::Sc55) { if (!v2_sc55_start()) { v2_ui_toast(v2_sc55_status()); v2_options.sound_mode = SoundMode::Pc; sound.last = SoundMode::Pc; } }
            else if (before == SoundMode::Sc55) v2_sc55_stop();
        });
        v2_sc55_service();   // the boot gate: channel state replayed once the module's firmware is up
        v2_mt32_service();   // the MT-32 world on/off
        // MUSIC VOL (2026-09-11): a change of the setting reaches the music playing now — the
        // AIL music handle is the slot-0 word [990C] (FFFF = no music registered; the driver
        // no-ops that itself), the SNES engine gets a command for its music track. SFX VOL
        // applies to every effect at its start (v2_ail_sfx_play, the SNES glue). The game build
        // only: test mode keeps the AIL call parity (nothing beyond the original's calls).
#ifdef V2_ONLY
        { static Watched<int> music_volume{-1};   // -1: the first tick's value is where the watch starts, no change
          on_change(music_volume, v2_options.music_volume.load(), [&g](int mv, int before) {
              if (before < 0) return;
              const uint16_t h = g.word(0x990C);
              if (h != 0xFFFF) v2_ail_seq_set_volume(g, h, (uint16_t)(mv < 0 ? 0 : mv > 100 ? 100 : mv));
              if (v2_snes_sound_enabled()) {
                  v2_snes_snd_set_music_volume((uint8_t)(mv < 0 ? 0 : mv > 100 ? 100 : mv));
                  { static const bool tr = dbg::is_one("V2_VOL_TRACE");
                    if (tr) v2_log(Log::Sound, "V2-VOL: SNES music volume %d%% pushed at %u ms\n", mv, v2_snes_snd_wall_ms()); }
              }
          }); }
#endif
    }
    // options: parallax on/off at runtime (display lane), interludes on/off
    static Watched<int> parallax{-1};   // -1: the first tick's value is where the watch starts, no change
    on_change(parallax, v2_options.parallax.load() ? 1 : 0, [&g](int on, int before) {
        if (before < 0) return;
        if (on) v2_parallax_load(g); else g.eng.parallax.on = false;
    });
    // Debug hook: V2_TEST_SOUND_MODE=<pre-VM frame>:<mode> switches the SOUND option
    // at that frame as the F1 menu would (the late-arming worlds — MT32 / SC55
    // turned on in the title or in a level — are testable without a keyboard).
    {
        static int t_frame = -2, t_mode = 0;
        if (t_frame == -2) {
            t_frame = -1;
            const char* e = dbg::var("V2_TEST_SOUND_MODE");
            if (e && *e) { int f = -1, m = -1; if (sscanf(e, "%d:%d", &f, &m) == 2 && m >= 0 && m <= 3) { t_frame = f; t_mode = m; } }
        }
        if (t_frame >= 0 && g.eng.game_frame >= t_frame) {
            v2_log(Log::Ui, "V2: TEST_SOUND_MODE hook -> sound_mode=%d (f%d)\n", t_mode, g.eng.game_frame);
            v2_options.sound_mode = (SoundMode)t_mode;
            t_frame = -1;
        }
    }
    // UX stage 6: the language (a bank swap on the game thread; the next text
    // command reads the new strings/glyphs)
    {
        static bool scanned = false;
        static Watched<int> language{0};
        if (!scanned) {
            v2_locale_scan();
            int idx = v2_locale_index_of(v2_options_lang_code);
            v2_options.language.store(idx);
            if (idx) v2_locale_activate(g, idx);
            language.last = idx; scanned = true;
        }
        // Debug hook: V2_TEST_LANGUAGE=<pre-VM frame>:<code>[,<frame>:<code>...] switches the LANGUAGE option at
        // those frames as the F1 menu would. The menu holds the game while it is open; under the hook the game
        // runs on, and the presenter still paints flips written under the language before (tests/tsan_check.sh).
        {
            struct Step { int frame; char code[8]; };
            static Step steps[8]; static int n_steps = -1, next = 0;
            if (n_steps < 0) {
                n_steps = 0;
                const char* e = dbg::var("V2_TEST_LANGUAGE");
                while (e && *e && n_steps < 8) {
                    int f = -1, used = 0; char c[8];
                    if (sscanf(e, "%d:%7[A-Za-z-]%n", &f, c, &used) != 2 || f < 0) break;
                    steps[n_steps].frame = f; memcpy(steps[n_steps].code, c, sizeof c); n_steps++;
                    e += used; if (*e == ',') e++;
                }
            }
            while (next < n_steps && g.eng.game_frame >= steps[next].frame) {
                v2_log(Log::Ui, "V2: TEST_LANGUAGE hook -> language=%s (f%d)\n", steps[next].code, g.eng.game_frame);
                v2_options.language.store(v2_locale_index_of(steps[next].code));
                next++;
            }
        }
        on_change(language, v2_options.language.load(), [&g](int want, int) { v2_locale_activate(g, want); });
    }
    static Watched<uint16_t> level{0xFFFF};
    on_change(level, (uint16_t)g.level(), [&g](uint16_t lv, uint16_t) {
        // a Genesis interlude slot that just started while scenes are off: hand
        // over to its next level at once — the head copy already put +0x16
        // into DS_LEVEL_LOAD, so arming the transition bit is the exact path
        // a finished scene takes (v2_level_desc_init_116e3 resets the mode).
        if (!v2_options.scenes.load() && v2_lvx_demo_cid(lv)) {
            g.frame_flags(g.frame_flags() | FRAMEF_LOAD);
            v2_ui_toast("SCENE SKIPPED");
        }
    });
    if (!g_debug_mode) return;
    int k;
    if ((k = v2_ui_req_save.exchange(-1)) >= 0) {
        char p[64]; snprintf(p, sizeof p, "v2_save_%d.state", k);
        v2_ui_toast(v2_state_save(p) == 0 ? "STATE SAVED" : "SAVE FAILED");
    }
    const bool net_game = v2_net_active() && v2_net_peer_count() > 0;   // UX stage 8 tails: peers share this state
    if ((k = v2_ui_req_load.exchange(-1)) >= 0) {
        char p[64]; snprintf(p, sizeof p, "v2_save_%d.state", k);
        if (net_game) {
            // a network game: the host's image goes to every peer and is applied by all at the same read; a client cannot load
            std::vector<uint8_t> img;
            if (!v2_net_is_host()) v2_ui_toast("ONLY THE HOST LOADS");
            else if (v2_file_read_all(p, img)) { v2_net_send_image(g_sub12352_seq + 1, img, true); v2_ui_toast("STATE SENT TO ALL"); }
            else v2_ui_toast("LOAD FAILED");
        } else if (v2_state_load(p) == 0) v2_ui_toast("STATE LOADED");
        else v2_ui_toast("LOAD FAILED");
    }
    if ((k = v2_ui_req_level.exchange(-1)) >= 0) {
        if (net_game) v2_ui_toast("NOT IN A NETWORK GAME");
        else {
            g.level_load((uint16_t)k);
            g.frame_flags(g.frame_flags() | FRAMEF_LOAD);   // sub_102ad's arming, as V2_START_LEVEL
            v2_ui_toast("LEVEL JUMP");
        }
    }
    // rewind: a snapshot every 8 ticks; while F8 is held, step back one
    // snapshot every 4 ticks (the captures stop meanwhile)
    static int tick = 0; tick++;
    // debug: V2_UI_TESTREWIND=<tick> holds the rewind for 100 ticks from that
    // tick (headless review of the ring: the VIKDBG positions run backwards)
    { static const int tr = dbg::num_if_value("V2_UI_TESTREWIND", -1);
      if (tr > 0) { if (tick == tr) v2_ui_rewind_hold = true; if (tick == tr + 100) v2_ui_rewind_hold = false; } }
    // debug: V2_UI_TESTLOAD=<tick>:<slot> / V2_UI_TESTSAVE=<tick>:<slot> — the debug LOAD / SAVE of
    // v2_save_<slot>.state requested at that tick (a stand loads a player's state at a known
    // frame, or saves one for a round trip; the request is served at the next tick)
    { static int tl = -2, tls = 1; if (tl == -2) { const char* e = dbg::var("V2_UI_TESTLOAD"); tl = -1; if (e && *e && sscanf(e, "%d:%d", &tl, &tls) < 1) tl = -1; }
      if (tl > 0 && tick == tl) v2_ui_req_load = tls; }
    { static int ts = -2, tss = 1; if (ts == -2) { const char* e = dbg::var("V2_UI_TESTSAVE"); ts = -1; if (e && *e && sscanf(e, "%d:%d", &ts, &tss) < 1) ts = -1; }
      if (ts > 0 && tick == ts) v2_ui_req_save = tss; }
    if (v2_ui_rewind_hold.load() && net_game) {
        if ((tick & 31) == 0) v2_ui_toast("NOT IN A NETWORK GAME");
    } else if (v2_ui_rewind_hold.load()) {
        if ((tick & 3) == 0) { if (!v2_rw_restore(g)) v2_ui_toast("REWIND: EMPTY"); }
    } else if ((tick & 7) == 0) {
        v2_rw_capture();
    }
}
