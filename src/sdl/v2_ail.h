// v2_ail.h — what v2_ail.cpp gives the other modules: the bridge between the game's sound calls and the AIL
// driver (the interpreted blob or its native port). Every entry point mirrors one tail of the original's sound
// functions; g = the state of the world the call belongs to.
#pragma once
#include <cstdint>
#include <map>
#include "v2_gamestate.h"   // GameState

// The sound world of an engine: one driver, and what the game's sound calls keep beside the DS. The game's own
// world is the audible one — its driver's port writes reach the chip, and the MT-32 and SNES lanes hear its calls.
// The world of another engine of the process is not: the same driver on a silent chip, ticked by its engine's
// frame counter (v2_ail_pump).
struct V2NatWorld;   // v2_ail_native.h: an instance of the native driver
struct V2SilentOpl { uint8_t idx[2] = {0, 0}; uint8_t regs[2][256] = {{0}}; uint8_t mixer_idx = 0; uint8_t mixer[256] = {0}; };
struct V2SoundWorld {
    bool audible = false;                        // the game's own world
    bool booted = false;                         // the driver is up: sub_17561's tail has run on this world
    double tick_hz = 0.0;                        // the driver's tick rate: two per refresh (v2_timing.h); 0 before the boot
    // The timbre cache fn9A hands to the driver: the block sub_10D96 has from DOS for the size fn99 answers (E00h: the
    // Sound Blaster Pro FM's), recorded in [9934]:[9932] — the last of the original's allocations (engine/memory.h).
    // UX stage 8 tails: the cache is part of the state image (the "AILC" block) —
    // without it a loaded state (or a joining lockstep client) runs the sound
    // driver on another timbre cache than the world it copies and the driver's DS
    // words (slots, timbre offsets) drift apart.
    uint8_t cache[0x10000 + 16] = {};
    std::map<uint16_t, uint32_t> chunk_sizes;    // the sound chunks' sizes by the paragraph of the arena they begin at (engine/sound.cpp)
    int id_music = 0;                            // the handle of the music playing; 0 = none (engine/sound.cpp)
    // --- a world that is not the audible one ---
    V2NatWorld* nat = nullptr;                   // its driver (the audible world's is the native module's own instance)
    V2SilentOpl chip;                            // its chip: the latches and the timer status, no sound
    uint32_t opl_hash = 0x811C9DC5u;             // what its driver sent to the chip: FNV-1a over every (port, value) ...
    uint32_t opl_count = 0;                      // ... and how many writes
    double tick_acc = 0.0; int tick_frame = -1;  // its ticks, accrued by its engine's frame counter
    explicit V2SoundWorld(bool is_audible = false) : audible(is_audible) {}
    ~V2SoundWorld();
    V2SoundWorld(const V2SoundWorld&) = delete;
    V2SoundWorld& operator=(const V2SoundWorld&) = delete;
};

// The gate: 1 everywhere but in the unit world (the function tests' synthetic DS holds garbage segment words and
// must never boot the driver).
int v2_ail_native_on();
// The unit-world marker: set by v2_fn_test.cpp (absent in V2_ONLY builds).
extern int v2_fntest_running;

// boot — sub_17561's calls of the driver (7581h..7633h), at the procedure's place in the startup
// (engine/sound.cpp v2_ail_init_17561); 1 once a world's driver is up
int v2_ail_boot(GameState& g, uint8_t* snd, uint32_t snd_size, uint16_t ds_val, uint32_t blob_size, uint32_t bank_size);
int v2_ail_booted(const GameState& g);
// the library's end — sub_1C22E(0, 0), called by sub_1754C (engine/sound.cpp v2_ail_exit_1754c): no tick comes any more, and
// the driver's function 68h stops its sequences and resets the chip
void v2_ail_shutdown_1c22e(GameState& g);
// A world has been restored from a state image (app/state_image.cpp). Its segments are where the build that wrote the image
// had them; the driver's variables and the state blocks in the DS hold addresses of that numbering, so the driver finds the
// sound arena and the timbre cache there from now on as well, and the MT-32 world the game's track and effects.
void v2_ail_world_restored(GameState& g);

// music / sequence start — the exact sub_176bd tail. si selects the slot family: 0 = music, 2/4/6/8 = the SFX
// slots. Returns the driver handle (0xFFFF on failure).
uint16_t v2_ail_seq_start(GameState& g, uint16_t ds_val, uint16_t bx_seg, uint16_t ax_seq, uint16_t si);
// per-slot stop — the sub_17912 body for one slot: fnAB stop, fn98 release, the slot words cleared
void v2_ail_seq_stop_slot(GameState& g, uint16_t si);
// music fade — sub_178f1: fnB1 on the music handle, down to 0 over 1000 ms
void v2_ail_music_fade(GameState& g);
// music mute-stop — sub_108c8 loc_10959: fnAB stop + fn98 release on the music handle, the DS slot words kept
void v2_ail_music_mute_stop(GameState& g);
// SFX start — the exact sub_177bb tail (the slot scan si = 8..2); the handle, 0xFFFF when muted or no slot is free
uint16_t v2_ail_sfx_play(GameState& g, uint16_t ds_val, uint16_t ax_seq);
// SFX stop by sequence — the shared slot-scan body of sub_1782a / sub_1787f
void v2_ail_sfx_stop_seq(GameState& g, uint16_t ax_seq);
// MUSIC VOL / SFX VOL (2026-09-11, the game build only): fnB1(handle, pct, 0), the sequence volume set at once
void v2_ail_seq_set_volume(GameState& g, uint16_t handle, uint16_t pct);

// the timer tick — one fn67 of the game's driver, on every live instance of it under one lock
void v2_ail_tick();
// The game thread's pump of a world's ticks, called where the original's timer interrupt would have fired between
// two of the game's steps (the frame's begin, a turn of the retrace wait, an iteration of a blocking loop): the
// audible world's goes to the chip's module (v2_nopl_pump — the frame mode's ticks; the real-time mode ticks on the
// audio thread), another world's ticks are accrued here by its engine's frame counter, the frame mode's schedule.
void v2_ail_pump(GameState& g);
// what the AIL timer callback returns (the PIT divisor snapshot): the MT-32 instance's timer callback
uint16_t v2_ail_pit_cb_value(void);

// The audible sink of the test build, on the audio thread: drain the bridged calls and tick it up to the
// sample position `pos`
void v2_ail_sink_pump(uint64_t pos);

// The REAL-world instance of the test build, fed by the sub_1bec2 bridge of seg002: the ORIGINAL m2c code runs every
// AIL chain and only the jump INTO the blob is redirected here. The gate (0 in the game build: no m2c world), the
// call of the handler the original's lookup resolved, with the caller's stack words (returns ax), and dx of that call.
int v2_ail_orig_enabled();
uint16_t v2_ail_orig_bridge(uint16_t handler_off, const uint16_t* args, int argc);
uint16_t v2_ail_orig_last_dx();

// The check at a frame's top of the test build, where both programs stand: AIL call parity + OPL stream parity of the two worlds
void v2_ail_parity_verify(int frame);

// the timbre cache the game's driver was handed — a block of the state image ("AILC")
uint8_t* v2_ail_cache_data(uint32_t* size);
// the timbre cache of the world a state belongs to: the far model's tenth block (engine/memory.cpp)
uint8_t* v2_ail_cache_of(const GameState& g);
