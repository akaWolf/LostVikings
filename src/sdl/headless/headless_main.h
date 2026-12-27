// headless_main.h — what headless_main.cpp gives the other modules: the headless builds' command line and their
// frame limit.
#pragma once
#include <cstdint>

// The headless builds' start: the command line, the dummy SDL drivers, the dump directory, the SIGSEGV handler, the
// keymap and the input recorder in strict replay mode.
void headless_init(int argc, char* argv[]);
extern const char* g_headless_dump_dir;   // --dump-dir=<path>: where a divergence dump goes
extern int g_headless_max_frames;         // --max-frames=<N>
// Called at the frame boundaries of the game loop: at the frame limit it prints the final reports (the SFX audit,
// the opcode coverage, the judge's counts, the render-diff summary), writes the golden dump and exits the process.
int headless_check_exit(void);
