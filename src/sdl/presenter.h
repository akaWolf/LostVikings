// presenter.h — what presenter.cpp gives the other modules: the game's window and its presenter (the SDL events,
// the vsync latch, the frame, the present). The pacing it feeds is in v2_timing.h; the frames it shows are composed
// by compose.cpp (compose.h).
#ifndef PRESENTER_H
#define PRESENTER_H

#include <atomic>
#include <cstdint>
#include <SDL2/SDL.h>

// ============================================================================
// Заголовочный файл для второго окна (render_v2)
// ============================================================================

// Структура данных отрисовки (дубликат для v2)
struct myDrawInfoS_v2
{
  uint8_t drawBuffer[65536*4];   // не используется напрямую
  uint8_t stableBuffer[65536*4]; // рендер-поток: линейный буфер 344x240
  SDL_Color drawPalette[256];
  uint32_t myOffset;
};

// Глобальные переменные (extern)
extern struct myDrawInfoS_v2* myDrawInfo_v2;
extern std::atomic<uint16_t> input_keys_v2;   // (written beside input_keys of render.h, the same way)
extern bool need_quit_v2;
extern SDL_Window* myWindow_v2;   // the game's window (NULL: none)

// Функции API
void render_init_v2(void* state);
// the presenter (presenter.cpp): the window and the renderer, one iteration (the events, the
// vsync latch, the frame, the present), the loop until quit — the test build runs them on its
// render thread, the game build on the main thread
void v2_presenter_init(void* state);
void v2_presenter_iteration(void);
void v2_presenter_loop(void);
void v2_flip_notify(void);                    // game thread, after the flip: the VRR presenter waits on it
// presenter.cpp: the k the presenter composes a frame `cw` wide at in the current window (the
// integer scale FILTER SHARP would pre-scale by; 1 under FILTER NONE) — 0 when the sub-pixel
// path cannot run (no renderer, the headless build, its textures failed)
int v2_present_scale_k(int cw);

#endif // PRESENTER_H
