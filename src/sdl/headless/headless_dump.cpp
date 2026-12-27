// HEADLESS divergence dump implementation.
// See header for protocol.

#include "headless_dump.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>
#include <csignal>
#include <atomic>

#include "../app/log.h"
#include "../debug/dumps.h"
#include "../debug/vars.h"
#include "../render.h"
#include "../engine/loop.h"
#include "../engine/watch.h"
#include "../engine/memory.h"
#include "../engine/words.h"
#ifndef V2_ONLY
#include "../verify/judge.h"             // v2_judge_muted
#endif
#include "../v2_render_funcs.h"
#include "app/leave.h"
#include "engine/engine.h"
#ifdef __linux__
#include <execinfo.h>
#endif

// What this file reads of the engine comes from the headers above: the game's state and the real DS, the
// frame counter and the quit flag, the render buffers, and the orig drawBuffer through myDrawInfo
// (defined in render.cpp; its layout: render.h).
#define v2_vm_real_ds_ptr  v2_vm_get_real_ds()

namespace {

std::atomic<bool> g_already_dumped{false};
char g_dump_dir[512] = "";   // empty until headless_dump_init names it; a dump asked before that gets the default

void mkdir_p(const char* path) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char* p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

void write_binary(const char* path, const void* data, size_t size) {
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fwrite(data, 1, size, f);
    fclose(f);
}

// CRTC unfold of the visible orig page: drawBuffer models VGA
// Mode X memory ×4 (byte_addr*4 + plane); the CRT scans each screen row from
// myOffset + y*0x56 (CRTC offset reg 0x13 = 0x2B words = 86 bytes/row), plus
// pixel pan myPixelOffset (0..3). A flat 320-wide read shears 24 px/row.
uint8_t g_orig_unfold[320 * 176];
const uint8_t* orig_page_unfold() {
    if (!myDrawInfo) return nullptr;
    for (uint32_t y = 0; y < 176; y++) {
        uint32_t base = (myDrawInfo->myOffset + y * 0x56u) * 4u + myDrawInfo->myPixelOffset;
        if (base + 320 > sizeof(myDrawInfo->drawBuffer)) return nullptr;
        memcpy(g_orig_unfold + y * 320, myDrawInfo->drawBuffer + base, 320);
    }
    return g_orig_unfold;
}

} // namespace

void headless_dump_init(const char* dump_dir) {
    if (dump_dir && dump_dir[0]) {
        snprintf(g_dump_dir, sizeof(g_dump_dir), "%s", dump_dir);
    } else {
        dbg::dump_path(g_dump_dir, sizeof(g_dump_dir), "headless_%d", (int)getpid());
    }
    mkdir_p(g_dump_dir);
    v2_log(Log::Main, "headless_dump: dump directory = %s\n", g_dump_dir);
}

void headless_write_ppm(const char* path, const uint8_t* pixels,
                                    int w, int h, const SDL_Color* palette) {
    if (!path || !pixels) return;
    FILE* f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "headless_dump: PPM open FAILED: %s\n", path);
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    if (palette) {
        for (int i = 0; i < w * h; i++) {
            uint8_t c = pixels[i];
            uint8_t rgb[3] = {palette[c].r, palette[c].g, palette[c].b};
            fwrite(rgb, 1, 3, f);
        }
    } else {
        // No palette → grayscale
        for (int i = 0; i < w * h; i++) {
            uint8_t c = pixels[i];
            uint8_t rgb[3] = {c, c, c};
            fwrite(rgb, 1, 3, f);
        }
    }
    fclose(f);
}

void headless_write_diff_ppm(const char* path,
                                         const uint8_t* a, const uint8_t* b,
                                         int w, int h, const SDL_Color* palette) {
    if (!path || !a || !b) return;
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; i++) {
        uint8_t rgb[3];
        if (a[i] != b[i]) {
            // Differ → RED
            rgb[0] = 255; rgb[1] = 0; rgb[2] = 0;
        } else if (palette) {
            rgb[0] = palette[a[i]].r;
            rgb[1] = palette[a[i]].g;
            rgb[2] = palette[a[i]].b;
        } else {
            rgb[0] = rgb[1] = rgb[2] = a[i];
        }
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

void headless_dump_divergence(const char* source, int frame, const char* detail) {
#ifndef V2_ONLY
    if (v2_judge_muted(source)) {            // V2_JUDGE_MUTE (tests/judge_alive.sh)
        static int said = 0;
        if (said++ < 5) fprintf(stderr, "JUDGE-MUTED [%s @ f%d]: %s\n", source, frame, detail ? detail : "");
        return;
    }
#endif
    // Idempotent — first call wins.
    bool expected = false;
    if (!g_already_dumped.compare_exchange_strong(expected, true)) {
        return;
    }

    if (!g_dump_dir[0]) headless_dump_init(nullptr);
    // the game's state as 64 KB of bytes: its image (test mode's shadow DS), or its fields gathered — without
    // the sound driver's lock: the dump may be asked for by a thread that watches a game thread stuck with it
    static uint8_t held[0x10000];
    const uint8_t* const shadow = g_game.segment(held);
    char subdir[640];
    snprintf(subdir, sizeof(subdir), "%s/diverge_f%d_%s", g_dump_dir, frame, source);
    mkdir_p(subdir);

    fprintf(stderr, "\n=== HEADLESS DIVERGENCE [%s @ f%d] ===\n", source, frame);
    fprintf(stderr, "  detail: %s\n", detail ? detail : "(none)");
    fprintf(stderr, "  dump dir: %s\n", subdir);

    // 1. context.txt — human-readable summary
    {
        char p[768];
        snprintf(p, sizeof(p), "%s/context.txt", subdir);
        FILE* f = fopen(p, "w");
        if (f) {
            fprintf(f, "source: %s\nframe: %d\ndetail: %s\n",
                    source, frame, detail ? detail : "");
            if (shadow) {
                fprintf(f, "level: 0x%04X\n", ld16u(shadow + 0x25AD));
                fprintf(f, "obj_idx: 0x%04X\n", ld16u(shadow + 0x42));
            }
            fclose(f);
        }
    }

    // 2. DS binary dumps
    if (v2_vm_real_ds_ptr) {
        char p[768];
        snprintf(p, sizeof(p), "%s/ds_orig.bin", subdir);
        write_binary(p, v2_vm_real_ds_ptr, 0x10000);
    }
    if (shadow) {
        char p[768];
        snprintf(p, sizeof(p), "%s/ds_v2.bin", subdir);
        write_binary(p, shadow, 0x10000);
    }

    // 3. DS diff text — first 100 byte differences
    if (v2_vm_real_ds_ptr && shadow) {
        char p[768];
        snprintf(p, sizeof(p), "%s/ds_diff.txt", subdir);
        FILE* f = fopen(p, "w");
        if (f) {
            int diffs = 0;
            for (uint32_t i = 0; i < 0x10000 && diffs < 100; i++) {
                uint8_t r = v2_vm_real_ds_ptr[i];
                uint8_t s = shadow[i];
                if (r != s) {
                    fprintf(f, "  0x%04X: orig=0x%02X v2=0x%02X (diff=%+d)\n",
                            (uint16_t)i, r, s, (int)s - (int)r);
                    diffs++;
                }
            }
            fprintf(f, "(total scanned 64KB, first 100 diffs shown)\n");
            fclose(f);
        }
    }

    // 4. PPM dumps — the page both show (viewport region 320x176), what differs in it, and the engine's composition.
    if (const uint8_t* orig_px = orig_page_unfold()) {
        char p[768];
        snprintf(p, sizeof(p), "%s/orig_buffer.ppm", subdir);
        headless_write_ppm(p, orig_px, 320, 176, myDrawInfo->drawPalette);
    }
    static uint8_t mine_px[320 * 176];
    const bool mine = v2_vga_fetch_page(mine_px, sizeof mine_px) != 0;
    {
        char p[768];
        // Use orig palette if available, else null (grayscale)
        const SDL_Color* pal = myDrawInfo ? myDrawInfo->drawPalette : nullptr;
        if (mine) {
            snprintf(p, sizeof(p), "%s/v2_buffer.ppm", subdir);
            headless_write_ppm(p, mine_px, 320, 176, pal);
        }
        snprintf(p, sizeof(p), "%s/v2_composed.ppm", subdir);
        headless_write_ppm(p, g_engine.frame.render_buf, 320, 176, pal);
    }
    if (const uint8_t* orig_px = mine ? orig_page_unfold() : nullptr) {
        char p[768];
        snprintf(p, sizeof(p), "%s/diff.ppm", subdir);
        headless_write_diff_ppm(p, orig_px, mine_px, 320, 176, myDrawInfo->drawPalette);
    }

    // Dump final atexit reports (the listeners of v2_watch_final_reports) before
    // _exit bypasses atexit handlers.
    v2_watch_final_reports();

    // HEADLESS_KEEP_GOING=1 (forensics): dump the FIRST divergence but
    // keep the run alive so later verify channels (per-opcode trace_compare
    // after RENDER3) still fire and localize the split precisely. Default
    // behavior (exit 1 on first divergence) is unchanged.
    if (dbg::is_set("HEADLESS_KEEP_GOING")) {
        fprintf(stderr, "=== Dump complete. HEADLESS_KEEP_GOING=1 — continuing run. ===\n");
        fflush(stdout); fflush(stderr);
        return;
    }
    fprintf(stderr, "=== Dump complete. Exit code 1. ===\n");
    need_quit = true;
    v2_leave(1);
}

namespace {
void headless_sigsegv_handler(int sig) {
    fprintf(stderr, "\n=== HEADLESS SIGSEGV (sig=%d) @ f%d ===\n", sig, g_engine.game_frame);
#ifdef __linux__
    void* bt[40];
    int n = backtrace(bt, 40);
    backtrace_symbols_fd(bt, n, fileno(stderr));
#endif
    // Try to dump current state — may fail if memory corrupt.
    headless_dump_divergence("SEGFAULT", g_engine.game_frame, "process crashed");
    _exit(4);
}
}  // namespace

void headless_install_sigsegv_handler(void) {
    signal(SIGSEGV, headless_sigsegv_handler);
    signal(SIGBUS,  headless_sigsegv_handler);
    signal(SIGABRT, headless_sigsegv_handler);
}
