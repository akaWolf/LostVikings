// engine.h — the engine: what a running game is beside its DS.
//
// The game's state is two things. Its DS — the original's data segment, the fields of v2_gamestate.h — is what the
// original's code reads and stores, and what a function of the engine takes as `GameState& g`. Everything else the
// port keeps for a running game is the engine below: the level's segments (the original's other allocations), and
// what the port's own code remembers from one call to the next. A state knows its engine — g.eng — so a function
// reaches the two through the one handle it is given. (What the process around the engine keeps — the window's
// keyboard adapters and the replay, the presenter, the audio device, the options — is not the engine's: the engine
// asks for it, engine/host.h.)
//
// The big parts are objects of their own that an engine names — the level's segments, the frame the game thread
// composes, the pages' lists, the shadow VGA, the sound driver's world: the game's own stand in engine/engine.cpp,
// a second engine brings its own. The words are the engine's members, each with the value it starts with.
#pragma once
#include <cstdint>
#include <cstdio>
#include <memory>
#include "app/locale.h"      // V2TextItem
#include "app/parallax.h"    // V2ParallaxLayer
#include "engine/memory.h"   // V2FarMemory
#include "v2_coop.h"         // V2Coop
struct V2Frame;   // v2_render_funcs.h: the frame the game thread composes — the render buffer, the HUD band
struct V2Pages;   // v2_render_funcs.h: the pages' lists, their tile words and erase epochs, the frame's lists
struct V2Video;   // v2_render_funcs.h: the shadow VGA and its DAC
struct V2SoundWorld;   // v2_ail.h: the sound driver and what the game's sound calls keep beside the DS
struct V2HostTape;     // engine/host.h: what the host answered the front engine, for a twin that follows it

// Whose question it is whether to give up: Esc's (sub_1047C), or F10's, Alt+X's and Alt+Q's (sub_103CA).
enum class V2Prompt { Esc, F10 };

struct Engine {
    V2FarMemory& mem;   // the level's segments (engine/memory.h)
    V2Frame& frame;     // what the passes paint for the game thread (v2_render_funcs.h)
    V2Pages& pages;     // what the three VGA pages hold (v2_render_funcs.h)
    V2Video& video;     // the shadow VGA and its DAC (v2_render_funcs.h)
    V2SoundWorld& sound;   // the sound driver's world (v2_ail.h)

    // --- the host (engine/host.h) ---
    // The game the process shows and plays is the FRONT engine's — the game's own, g_engine: its flips go to the
    // window, its sound to the audio device, its keys come from the keyboard adapters and the replay, its frames
    // keep the display's pace. Another engine of the process has no devices: it is answered from the tape — what
    // the host answered the front engine, in the order of the questions — publishes nothing and waits for nothing.
    const bool front;
    V2HostTape* tape = nullptr;           // the front engine's: where its answers are written, when a twin follows; a twin's: where it takes its own
    // --- the loader (engine/resources.cpp) ---
    FILE* archive = nullptr;              // v2's own DATA.DAT handle: the original's is the DOS handle at ds:2BB2h
    // --- the level (engine/level.cpp, engine/loop.cpp) ---
    bool world_loaded = false;            // the first level has been loaded (the startup, a state image): there is a world to show, to save, to list
    uint16_t current_level = 0xFFFF;      // the level the loader loaded last (v2_load_level_11080 skips a level that is loaded)
    // The world generation: bumped on the game thread wherever the world is rebuilt wholesale — a level load
    // (sub_11080 mirror, after the fade-out of the old world; a transition, a death restart of the same level
    // number, the password / debug / START_LEVEL jumps all pass there), a state image (debug LOAD, the lockstep's
    // images), a rewind step. The presenter's history across flips (the camera's frame ring, the presentation
    // camera, the object motion history, the sub-frame pairing) holds within one generation only: the camera and
    // the objects of a new world did not travel from where the old world left them. (engine/loop.h says more.)
    uint32_t world_gen = 0;
    // UX stage 9: the console-finale variant head is loaded (v2_load_template);
    // op 13/D9 then keeps palette row 192 for the crowd like the SNES does
    bool console_variant = false;
    // The transpiled gen-code bakes template bytecode constants
    // into C. A modded template chunk (e.g. the SMD-scene ladder patch in 1C6)
    // would silently execute canon constants — detect it when the template is
    // (re)loaded and route that world through the classic interpreter instead.
    // Canon FNV-1a over the six template chunks' decompressed payloads
    // (assets == DATA.DAT stream, round-trip-judged in stage 5).
    bool gen_tmpl_dirty = false;
    // --- the view (engine/camera.cpp) ---
    // UX stage 9: the view height of the loaded level in px — 0xB0 (176, the
    // orig VGA split) on every canonical level, 224 on an LVX_TALL224 variant.
    // Set by v2_load_template; read by sub_113b0/113d8 and the sprite culling.
    int view_h = 0xB0;
    // UX stage 9, step 4 (wide screen): the view WIDTH of the loaded level in px —
    // 0x140 (320, the VGA line) on every canonical level; with the WIDE option a
    // level takes the option's width, never more than its map (min(W, map*16)) and
    // never below 0x140. Every window the engine derives from viewport_x is a
    // formula of it — proven by the three originals (SNES 256 / PC 320 / Genesis
    // 320, docs2/WIDESCREEN_ANALYSIS.md §2): the spawn/despawn window
    // -0x10 .. W+0x10 (SNES $CC9B: SBC #$10 / ADC #$0120; PC 0x160), the scroll
    // bands W+0x10 (SNES $CCCC: ADC #$0110; PC 0x150), the camera dead zone
    // W/2 +- 0x10 (SNES $856C: #$70/#$90; PC 0x90/0xB0), the camera start W/2
    // (SNES $9ED3: #$80; PC 0xA0), the sprite culling W (SNES #$0100; PC 0x140),
    // the scroll limit map - W. Set by sub_113b0 at level init from view_w_opt.
    int view_w = 0x140;
    int view_w_opt = 0x140;   // the WIDE option (v2_ui): 0x140, 384 (16:10) or 426 (16:9) — 240 rows × the ratio, square pixels
    // --- the input (engine/input.cpp) ---
    // The port's INT 9 in the attract mode (v2_input_intro_mask): the keys of the last read, and whether a key
    // event has come since the mode began — the handler's FFFFh in word_30BBE, which stays until the level's
    // reload.
    struct IntroKeys { uint16_t prev = 0; bool sticky = false; } intro_keys;
    // UX stage 8 tails: the frame's pre_vm input read is in progress (not a wait loop's) — set around it; the
    // lockstep's image points (the host's snapshot, a client's apply: v2_input_recorder.cpp) sit on this read only.
    bool input_main_read = false;
    // --- the script VM (engine/vm_core.cpp) ---
    // Carries the shadow DI across objects within a VM pass: the
    // dispatcher itself never writes di, so each object's entry di is the
    // previous object's exit di / the priority-loop counter at sub_14207.
    uint16_t vm_di_track = 0;
    uint16_t pre_vm_transition = 0;       // ds:0x32F before pre-VM phase modifies it (test mode's watch reads it)
    int tile_dirty_calls = 0;             // the calls of sub_13fc2's mirror so far (the verification prints it)
    // --- the palette (engine/palette.cpp) ---
    uint8_t pal_tick_acc = 0;             // the console palette-tick accumulator (LVX_PALTICK3; v2_pal_ui_cycle_101be has the model). Reset on level load.
    // --- the frame loop (engine/loop.cpp, engine/video.cpp) ---
    bool frame_active = false;            // true between frame_begin and frame_end, false when JMP sub_11080 skips rest
    bool cmd_answer_due = false;          // test mode: a command of a dialogue has run, and the flags wait for the read of the input behind it (loop.cpp)
    bool frame_waited = false;            // test mode: the original's sub_10138 has answered this frame's flags with its wait, whose turns came as phases (loop.cpp)
    bool in_115d2_transition_render = false;   // transition-path flag (see note at v2_game_loop_post_vm)
    // Set true ONLY while inside v2_phase_post_vm (NOT when game_loop_post_vm is called
    // from sub_11080 transition path — a level's load, the game's entry included). Used to gate
    // check_hash so it doesn't compare against stale snapshot during level init.
    bool in_phase_post_vm = false;
    // The question whether to give up, while it stands on the screen (loop.cpp, v2_prompt_*): what its parts hand on.
    struct Prompt {
        V2Prompt which = V2Prompt::Esc;
        bool shaded = false;              // the picture was shaded for it (sub_1450B): sub_14590 takes the shade back behind it
        uint16_t answer = 1;              // sub_105CB's ax: 0 — yes
    } prompt;
    // The game-frame counter: bumped at the FRAME_BEGIN barrier — the one sync point the original and the mirror
    // cross together — and once per iteration of a blocking loop (v2_blocking_loop_tick). The replays' frame
    // coordinate. (engine/loop.h: v2_frame_step, and the copy of it the other threads read.)
    int game_frame = 0;
    int post_vm_iter = 0;                 // its pair for the diagnostics: bumped at the post-VM phase's entry
    int render_frame = 0;                 // the deterministic render-frame index: one per game frame, not inflated by the blocking loops
    int pageflip_count = 0;               // the page flips so far (sub_16775's mirror)
    // The page lists (v2_render_funcs.h): what the type handler just painted — nothing (a window gate
    // returned), or the sprite with this column mask and these top/bottom strip clips. Filled
    // by the three handlers, read by the sub_1DD9C mirror right after the dispatch.
    struct DrawClip { uint8_t drawn, mand, clip_top, clip_bot; } draw_clip = {};
    // --- co-op (net/coop_engine.cpp, v2_coop.h) ---
    V2Coop coop;                          // the players' words and cameras, the level their assignments belong to
    // --- the display lane (app/parallax.cpp, app/locale.cpp): never part of the DS ---
    V2ParallaxLayer parallax = {};                 // the game thread's: the layer of the level it runs (app/parallax.h)
    std::shared_ptr<const void> parallax_block;    // the block that layer points into: a flip's snapshot holds it too (v2_parallax_hold)
    // The CJK text items (app/locale.h V2TextItem): the game thread's alone — the text commands add and retire
    // them, a flip's snapshot carries a copy.
    V2TextItem text_items[V2_TEXT_ITEMS] = {};
    // --- the startup (engine/startup.cpp) ---
    bool startup_done = false;            // v2_startup has run: the one-time initialization of the original's 0000h..0014h call chain

    constexpr Engine(V2FarMemory& memory, V2Frame& frame_, V2Pages& pages_, V2Video& video_, V2SoundWorld& sound_,
                     bool is_front = false)
        : mem(memory), frame(frame_), pages(pages_), video(video_), sound(sound_), front(is_front) {}
};
// (The game's own engine, g_engine, is declared beside GameState in v2_gamestate.h — it is the engine of a state
// made without one — and defined in engine/engine.cpp.)

// An engine with parts of its own, for what makes one beside the game's: the parts first, then the engine that
// names them.
struct V2EngineParts {
    V2FarMemory* mem; V2Frame* frame; V2Pages* pages; V2Video* video; V2SoundWorld* sound;
    V2EngineParts();    // every part new and in its starting state (engine/engine.cpp)
    ~V2EngineParts();
    V2EngineParts(const V2EngineParts&) = delete;
    V2EngineParts& operator=(const V2EngineParts&) = delete;
};
