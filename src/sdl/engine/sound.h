// sound.h — what sound.cpp gives the other files: the game's sound calls: music and effects through the AIL bridge.
#pragma once
#include <cstdint>
#include <map>
#include "v2_gamestate.h"   // GameState

// ---------------------------------------------------------------------------------------------------------------------
// Between the engine's files
// ---------------------------------------------------------------------------------------------------------------------
extern thread_local bool v2_in_replay_anim;
// the size of the sound chunk that has been loaded at a segment of the sound arena
void v2_sound_chunk_note(GameState& g, uint16_t seg, uint32_t size);
bool v2_snes_lane(const GameState& g);   // the console's sound lane hears this state's calls: the option is on and its world is the audible one
// orig sub_178d6 (vikings.exe_seg000.cpp:16062): if music not muted, replay it.
void v2_music_start_178d6_v2(GameState& g);
void v2_audio_tick_108c8(GameState& g);   // sub_108c8 (seg000): Sound state toggle + cleanup.
void v2_ail_init_17561(GameState& g);   // sub_17561: AIL sound driver init.
void v2_ail_exit_1754c(GameState& g);   // sub_1754C: its end, at the quit to DOS and at the fatal exit
void v2_music_dispatch(GameState& g, uint16_t type_byte_offset);
namespace fx {
int play_sfx(GameState& g, uint16_t seq, uint16_t obj);
void play_sfx_no_audit(GameState& g, uint16_t seq);
void play_music(GameState& g, uint16_t bx_seg);
void stop_all_sfx(GameState& g);
}
// they go when those callers take a GameState.
namespace fx {
}
