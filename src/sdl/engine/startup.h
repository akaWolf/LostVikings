// startup.h — what startup.cpp gives the other files: startup and exit: the DOS-side initialisation, the archive, the
// fatal and the quit paths.
#pragma once
#include <cstdint>
#include <string>
#include <SDL2/SDL.h>
#include "v2_gamestate.h"   // GameState

// Test mode: the engine's image of the program (engine/memory.h) is the translation's memory at its start. The game takes
// it from exe_static.bin, which has to be the same: another file there ends the process.
#ifndef V2_ONLY
void v2_load_exe_image_of(const uint8_t* program);
#endif

// A fatal exit raised by the game thread (sub_10dba's mirror) shows its console text in a message box: v2_main.cpp
// calls this after the presenter loop, on the thread a message box belongs to (v2_main.cpp sets the id at its start).
void v2_fatal_box_at_exit(void);
extern SDL_threadID v2_main_thread_id;
// The port's own fatal exit — a file the game cannot run without is not there: the text on the console and, in the
// windowed game, in a message box (the startup's thread is the window's); the process ends with status 1.
[[noreturn]] void v2_port_fatal(const std::string& text);

// ---------------------------------------------------------------------------------------------------------------------
// Between the engine's files
// ---------------------------------------------------------------------------------------------------------------------
void v2_quit_to_dos_10e35(GameState& g);
void v2_fatal_10dba(GameState& g, uint16_t msg_off, uint16_t code);
uint16_t v2_dos_err_open(int e);
uint16_t v2_dos_err_read(int e);
uint16_t v2_dos_err_seek(int e);
void v2_startup(GameState& g);
