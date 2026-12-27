// leave.h — the end of the process, in one place. The game leaves by _exit: exit() runs the destructors and the atexit
// handlers under threads that are still alive — a condition variable's destructor waits for its waiter for good, the object
// of a thread nobody joined ends the process in std::terminate, the graphics library goes from under the render thread. So
// nothing is written on its own at the end, and what has to be is written here, whatever the way out: the window closed,
// the quit to DOS, the frame budget, a signal, a fatal error.
#pragma once

// What the end writes: the last line of an input recording (v2_input_recorder.h), the MIDI dumps (v2_midi.h), the
// streams. A second call finds nothing to do.
void v2_last_words(void);
// ... and out.
[[noreturn]] void v2_leave(int code);
// Out of the game while its other threads run: need_quit stops the sound and has the presenter leave its loop, and they
// are given 50 ms — a render thread inside the graphics library when the process ends is a crash report.
[[noreturn]] void v2_leave_running(int code);
