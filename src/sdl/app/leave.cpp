// leave.cpp — the end of the process (leave.h).
#include "app/leave.h"
#include <cstdio>
#include <SDL2/SDL.h>
#include <unistd.h>   // _exit (glibc pulls it in through other headers, other libcs do not)
#include "render.h"   // need_quit
#include "v2_input_recorder.h"
#include "v2_midi.h"

void v2_last_words(void) {
    v2_input_recorder_shutdown();
    v2_midi_shutdown();
    fflush(stdout); fflush(stderr);
}

void v2_leave(int code) {
    v2_last_words();
    _exit(code);
}

void v2_leave_running(int code) {
    need_quit = true;
    SDL_Delay(50);
    v2_leave(code);
}
