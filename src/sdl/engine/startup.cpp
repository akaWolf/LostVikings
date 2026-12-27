// startup.cpp — startup and exit: the DOS-side initialisation, the archive, the fatal and the quit paths.
#include <cstdint>
#include <cstring>
#include <cstdio>
#ifndef _WIN32
#include <unistd.h>    // _exit, close, syscall — some libcs pull these in transitively, Ubuntu's does not.
#endif
#include <cerrno>
#include <string>
#include <SDL2/SDL.h>
#include "engine/startup.h"
#include "app/log.h"
#include "engine/engine.h"
#include "engine/fntest.h"
#include "engine/level.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/resources.h"
#include "engine/sound.h"
#include "engine/video.h"
#include "engine/vm_ops.h"
#include "render.h"
#include "presenter.h"
#include "v2_assets.h"
#include "v2_ds_layout.h"
#include "v2_fn_test.h"
#include "v2_gamestate.h"
#include "v2_main.h"
#include "v2_midi.h"   // UX stage 11: the MIDI lane's dump at exit
#include "v2_render_funcs.h"
#include "engine/words.h"

// sub_1237f (seg000): Busy-wait delay loop. No DS writes.
// Verified with seg000 lines 4636-4642. Called from sub_17561 after INT 21h PRINT STRING.
// Original: outer loop di times, inner loop cx=256 iterations.
[[maybe_unused]] static void v2_busy_wait_1237f(GameState& /*g*/, uint16_t di) {
    while (di != 0) {
        // MOV cx, 100h
        // loc_12382: LOOP loc_12382 — busy wait 256 iterations, no DS writes
        di--;                                                            // DEC di
        // JNZ sub_1237f
    }
    // RETN
}

// sub_128a9 (seg000 28A9): the INT 21h wrapper of the file calls — `mov cs:byte_128A8, 0 / int 21h / pushf /
// test cs:byte_128A8, 0FFh / jz` and, the flag set, sub_16807 between a push and a pop of every register, then
// `popf / retn`: CF and AX are DOS's. The flag is the critical-error handler's (INT 24h, seg000 28D1: it puts the
// screen into text mode for its prompt and raises the flag at 28F2), sub_16807 is the entry into the game's video
// mode: the wrapper brings the picture back after such a call. No DS writes (the flag is a byte of the code
// segment). The port has no DOS and no critical errors: its file calls are the C library's (engine/resources.cpp).
[[maybe_unused]] static void v2_dos_call_128a9(GameState& /*g*/) {
    // MOV cs:byte_128A8, 0 — commented (no critical-error handler in the port)
    // INT 21h — the caller's file call (v2_dos_read_at)
    // the flag is never set: no sub_16807
}

// sub_1292f (seg000 292F): the INT 24h critical-error vector goes back — `mov ax,[86AC]; or ax,[86AE]; jz`
// (nothing saved: return), else ds:dx = the saved vector and `mov ax,2524h; int 21h`. No DS write. The port
// installs no critical-error handler and v2_dos_init_12948 writes 0 to both words, so the jz path is the only one.
// The original calls it at the fatal exit (sub_10dba 0DD2) and at the quit to DOS (loc_10e35 0E7D).
static void v2_dos_int24_restore_1292f(GameState& /*g*/) {
    // ds:86AC|86AE == 0 in the port: the jz path, no INT 21h/25
}

// ============================================================================
// V2 Startup — one-time init functions (eip 0x0000..0x0014).
// Called ONCE before first v2_load_level_11080, AFTER init_shadow_early copies static DS.
// Replaces original sub_12948..sub_108b8 call chain.
// ============================================================================

// sub_12948: DOS memory resize + critical error handler + PRNG seed.
// Original: INT 21h/4Ah (resize), INT 21h/35h/25h (interrupt vectors), sub_16528
//           (keyboard INT 9 handler), INT 21h/2Ch (get time → PRNG seed).
static void v2_dos_init_12948(GameState& g) {
    // INT 21h/4Ah: resize memory block — not needed (no DOS memory management)
    // INT 21h/35h: get interrupt vector 24h → ds:0x86AC/0x86AE (old vector saved)
    // INT 21h/25h: set interrupt vector 24h — not needed
    // sub_16528: save/set INT 9h (keyboard) handler — not needed (SDL handles input)
    // INT 21h/35h: old INT 24h vector → ds:0x86AC/0x86AE
    // v2 standalone: no DOS, write 0 (expected diff)
    g.int24_vector(0);
    g.int24_vector_hi(0);

    // INT 21h/2Ch: get current time → PRNG seed (dword at ds:0x8639)
    // asm.cpp returns fixed cx=0x1234, dx=0x5678 for deterministic PRNG
    g.rng_seed_lo(0x5678); // dx
    g.startup_cx(0x1234); // cx
}

// sub_12989: open DATA.DAT, read header, validate, read game config.
// ---------------------------------------------------------------------------------------------
// sub_10dba (seg000 0x0DBA, 87 bytes): the fatal exit of the original — the error exits of the
// startup (sub_12989: the archive, the VGA, the 386, the copy protection), of the memory allocator
// and of the chunk loader (loc_1098e) end here, and it never returns.
//   0DBA push seg004 / 0DBD pop ds — DS = the game's data segment, where the texts live
//   0DBE push bx (the DOS error code)   0DBF push ax (the message's offset)
//   0DC0 sub_16546 — the keyboard interrupt vector back to the one sub_16528 saved (cs:16436|16438, INT 21h/25 al=9;
//        the port hooks no INT 9 — nothing to do)
//   0DC3 sub_1754c — the AIL exit (the driver's own memory)
//   0DC6 INT 21h/3E bx=[2BB2] — closes the archive
//   0DCF sub_1686f — the VGA mode restore ([92FF] = 0 unless [9300] == FF; v2_vga_mode_restore_1686f)
//   0DD2 sub_1292f — the critical-error vector back (ds:86AC|86AE, INT 21h/25 al=24h; v2_dos_int24_restore_1292f —
//        the port saved none)
//   0DD5 INT 21h/09 dx=2BBE — "*** An Error has occured while running PC Vikings ***"
//   0DDD pop dx; 0DDE INT 21h/09 — the message
//   0DE3 pop ax; 0DE4 or ax,ax; 0DE6 jz 0E30 — a zero code prints no code line
//   0DE8..0E24 — the four hex digits of ax through the word table at DS:931F (bx = nibble*2 - 6CE1h
//        wraps to 931F + 2n; the low byte is the digit): al & F -> [2E59], al >> 4 -> [2E58],
//        ah & F -> [2E57], ah >> 4 -> [2E56] — the blanks of the template at DS:2E45
//   0E28 INT 21h/09 dx=2E45 — "Error code is: XXXX"
//   0E30 INT 21h/4C al=0 — back to DOS, exit code 0
// The port writes the same bytes to stderr (the DOS console) and, where it has a window, shows them
// in a message box before the exit (v2_fatal_box_at_exit — a desktop launch has no console to read):
// the startup runs on the main thread, before the game thread exists (v2_main.cpp: v2_game_entry
// → v2_startup, then v2_game_thread_start, then the presenter loop), so a fatal there shows the box at once; a fatal
// raised by the game thread parks that thread and the presenter shows the box after its loop. The
// dummy video driver (the stands) has no display: the console text is all there is. Until 2026-10-13 the
// mirror printed a trace line at these exits and went on with an empty world: a black window with
// the frame counter running, a tester's report. The fn-test isolator: the oracle's INT 21h/4C
// escapes it (UB-skip), so the mirror returns there like the other DOS exits (v2_fntest_vm_soft).
static std::string v2_dos_string(const GameState& g, uint16_t off) {   // a '$'-terminated string of the data segment (INT 21h/09)
    std::string t;
    for (uint32_t i = off; i < 0x10000 && g.byte(i) != '$'; i++) t += (char)g.byte(i);
    return t;
}
static std::string v2_fatal_box_text;                                 // the pending message box of a fatal exit (set by the game thread, shown by the presenter)
SDL_threadID v2_main_thread_id = 0;                                   // v2_main.cpp sets it at its start: the presenter's thread, the one a message box belongs to
void v2_fatal_box_at_exit(void);
// 0E30: the console text has been printed; a windowed game shows it before the process leaves
static void v2_dos_exit_fatal(const std::string& text) {
    fflush(stdout); fflush(stderr);
#if defined(V2_ONLY) && !defined(HEADLESS)
    if (myWindow_v2) {
        v2_fatal_box_text = text;
        if (v2_main_thread_id == 0 || SDL_ThreadID() == v2_main_thread_id) v2_fatal_box_at_exit();   // the main thread (the startup): the box now, then the exit — never returns
        need_quit = true;          // the game thread: the presenter leaves its loop and shows the box (v2_fatal_box_at_exit)
        for (;;) SDL_Delay(1000);                          // this thread is done; the process ends from the main thread
    }
#endif
    headless_golden_dump();                                // the DOS exits are clean exits (all builds), as at the quit sites
    need_quit = true; SDL_Delay(50);
    v2_midi_shutdown();
    _exit(0);                                              // INT 21h/4C00
}
void v2_fatal_box_at_exit(void) {                          // v2_main.cpp, after the presenter loop (the main thread)
    if (v2_fatal_box_text.empty()) return;
    std::string t;                                         // the console bytes without the DOS line ends, trimmed
    for (char c : v2_fatal_box_text) if (c != '\r') t += c;
    while (!t.empty() && t.front() == '\n') t.erase(t.begin());
    while (!t.empty() && t.back() == '\n') t.pop_back();
    const char* vd = SDL_GetCurrentVideoDriver();
    if (!(vd && strcmp(vd, "dummy") == 0))                 // no display behind the dummy driver (the stands)
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "PC Vikings", t.c_str(), myWindow_v2);
    fflush(stdout); fflush(stderr);
    v2_midi_shutdown();
    _exit(0);                                              // INT 21h/4C00
}
// The port's own fatal exit (engine/startup.h): no exit of the original's — a file of the port is missing. It
// is raised by the startup, on the thread the window belongs to.
void v2_port_fatal(const std::string& text) {
    fprintf(stderr, "%s\n", text.c_str());
    fflush(stdout); fflush(stderr);
#if defined(V2_ONLY) && !defined(HEADLESS)
    if (myWindow_v2) {
        const char* vd = SDL_GetCurrentVideoDriver();
        if (!(vd && strcmp(vd, "dummy") == 0))             // no display behind the dummy driver (the stands)
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "PC Vikings", text.c_str(), myWindow_v2);
    }
#endif
    v2_midi_shutdown();
    _exit(1);
}
// loc_10e35 (seg000 0E35–0E83): the quit to DOS — the way out of the F10 / Alt-X / Alt-Q quit (sub_10350:
// 037C with the game mode 8000h, 0386 with the level flag 8), of the quit prompt's "End game" (sub_103ca
// 0418: word_28814 & 2), of the menu's Quit (sub_1434c loc_143eb) and of a failed DOS free (loc_10db7 —
// unreachable in the port, which has no DOS memory). The chain of the fatal exit less the messages:
//   0E35 sub_16546 — the keyboard interrupt vector back to the one sub_16528 saved (the port hooks no INT 9)
//   0E38 sub_1754c — the AIL exit ([A39A] != 0: far 1C22E(0, 0) into the driver); in the port the sound stops
//        with need_quit — the audio pump's choke sees it (v2_native_opl.cpp) — and v2_midi_shutdown closes the
//        MIDI dump
//   0E3B..0E6F INT 21h/49 ×6 — es = [2E5F] [2E5D] [2E61] [2E63] [2E67] [2E77]: the DOS memory blocks (none here)
//   0E71 INT 21h/3E bx=[2BB2] — closes the archive (the engine's archive)
//   0E7A sub_1686f — the VGA mode restore: [92FF] = 0 unless [9300] == FF (v2_vga_mode_restore_1686f)
//   0E7D sub_1292f — the INT 24h vector back (v2_dos_int24_restore_1292f: nothing saved in the port)
//   0E80 INT 21h/4C al=0 — back to DOS
// The port's own, in this order: the golden end-state dump (direction V) after the chain's DS write — the
// state the original leaves at INT 21h/4C — and before need_quit, because the audio pump exits the process
// on need_quit (v2_only_clean_exit) and the dump must be on disk first; then the flushes, need_quit with
// 50 ms for the render threads to leave their Mesa call (static destructors would run mid-call otherwise),
// _exit. The V2-QUIT line names the frame and the two bytes for the stands (tests/quit_chain_check.sh).
// Never returns (the menu site keeps the fn-test isolator's guard before the call).
void v2_quit_to_dos_10e35(GameState& g) {
    // 0E35 sub_16546: no INT 9 hook in the port — nothing to restore
    // 0E38 sub_1754c: the sound stop — need_quit below
    // 0E3B..0E6F INT 21h/49 ×6: no DOS memory in the port
    const uint8_t page_flag_before = g.vga_page_flag_b();
    if (g.eng.archive) { fclose(g.eng.archive); g.eng.archive = nullptr; }   // 0E71 INT 21h/3E [2BB2]
    v2_vga_mode_restore_1686f(g);                                              // 0E7A sub_1686f
    v2_dos_int24_restore_1292f(g);                                             // 0E7D sub_1292f
    if (v2_fntest_vm_soft) { v2_fntest_vm_soft = 3; return; }                  // a unit's case: the exit comes back to its runner
    v2_log(Log::Game, "V2-QUIT: loc_10e35 at frame %d — the archive closed, [92FF] %02X -> %02X ([9300] %02X)\n",
            g.eng.game_frame, page_flag_before, g.vga_page_flag_b(), g.vga_mode_byte_b());
    headless_golden_dump();                                                    // direction V: a quit is a clean exit (all builds)
    fflush(stdout); fflush(stderr);
    need_quit = true; SDL_Delay(50);                    // 0E38's effect in the port: the sound stops, the threads finish
    v2_midi_shutdown();                                                        // UX stage 11: V2_MIDI_DUMP (_exit skips atexit)
    _exit(0);                                                                  // 0E80 INT 21h/4C00
}

void v2_fatal_10dba(GameState& g, uint16_t msg_off, uint16_t code) {
    if (v2_fntest_vm_soft) {                                // a unit's case: the exit comes back to its runner, with what it was raised with
        v2_fntest_vm_soft = 3;
        v2_fntest_fatal_msg = msg_off; v2_fntest_fatal_code = code;
        return;
    }
#if defined(V2_ONLY) && !defined(HEADLESS)
    // Stop the device before the fatal dialog can wait for user input. This
    // also waits for an in-flight callback; fatal callers are not audio callbacks.
    SDL_PauseAudio(1);
#endif
    // 0DC0 restores the DOS keyboard vector; SDL does not install one.
    // 0DC3 shuts down AIL if initialized. The native device is paused above;
    // process termination releases the remaining backend resources.
    if (g.eng.archive) { fclose(g.eng.archive); g.eng.archive = nullptr; }   // 0DC6 INT 21h/3E [2BB2]
    v2_vga_mode_restore_1686f(g);                                              // 0DCF sub_1686f
    v2_dos_int24_restore_1292f(g);                                             // 0DD2 sub_1292f
    std::string text = v2_dos_string(g, 0x2BBE) + v2_dos_string(g, msg_off);  // 0DD5, 0DDE
    if (code) {                                                                // 0DE4 or ax,ax
        const uint8_t al = (uint8_t)code, ah = (uint8_t)(code >> 8);
        const uint16_t lut = 0x931F;                                           // the word table: bx = nibble*2 - 6CE1h
        g.byte(0x2E59, g.byte((uint16_t)(lut + (al & 0x0F) * 2)));             // 0DF3 byte_2B339
        g.byte(0x2E58, g.byte((uint16_t)(lut + ((al & 0xF0) >> 3))));          // 0E04 byte_2B338
        g.byte(0x2E57, g.byte((uint16_t)(lut + (ah & 0x0F) * 2)));             // 0E13 byte_2B337
        g.byte(0x2E56, g.byte((uint16_t)(lut + ((ah & 0xF0) >> 3))));          // 0E24 byte_2B336
        text += v2_dos_string(g, 0x2E45);                                      // 0E28
    }
    fputs(text.c_str(), stderr);                                               // the DOS console
    v2_dos_exit_fatal(text);
}
// INT 21h's ax for the C library's errno of a failed open (3Dh), read (3Fh) and seek (42h) — DOS's
// documented codes (2 file not found, 3 path not found, 4 too many open files, 5 access denied,
// 6 invalid handle, 19h seek error, 1Eh read fault), 1Fh "general failure" for anything else
uint16_t v2_dos_err_open(int e) {
    switch (e) {
        case ENOENT: return 0x02;
        case ENOTDIR: return 0x03;
        case EMFILE: case ENFILE: return 0x04;
        case EACCES: case EPERM: case EISDIR: return 0x05;
        default: return 0x1F;
    }
}
uint16_t v2_dos_err_read(int e) { switch (e) { case EBADF: return 0x06; case EIO: return 0x1E; default: return 0x1F; } }
uint16_t v2_dos_err_seek(int e) { switch (e) { case EBADF: return 0x06; case EINVAL: return 0x19; default: return 0x1F; } }

// Original: INT 21h/3Dh (open file), fread header, BIOS checksum, DOS version check,
//           joystick calibration, copy sound driver flags from header.
//           Its error exits (open: loc_12A8C, read / seek: loc_12A84, magic: loc_12A9D) go to
//           sub_10dba and never return — v2_fatal_10dba above.
static void v2_open_data_dat_12989(GameState& g) {
    // INT 21h/3Dh: open "DATA.DAT" for reading
    // Stage 5.2: the asset branch must run BEFORE the archive-open gate —
    // the whole point is booting with DATA.DAT absent.
    if (!v2_assets_on()) {
        if (!g.eng.archive) {
            g.eng.archive = v2_open_data_dat();
        }
        if (!g.eng.archive) {
            // 2991 JC loc_12A8C: bx = ax = the DOS error of the open, the message DS:2C34
            // "Cannot find 'data.dat' file in the current directory."
            const int e = errno;
            printf("V2-STARTUP: failed to open DATA.DAT\n");
            v2_fatal_10dba(g, 0x2C34, v2_dos_err_open(e));
            return;
        }
    }
    // 2995 mov [2BB2h], ax: DOS's handle — 5, the first behind the five a program starts with (stdin, stdout, stderr,
    // aux, prn). Nothing of v2 goes through it: its file is the engine's archive.
    g.archive_handle(5);

    // fread 8 bytes → ds:0x2BB4..0x2BBB (chunk table header)
    // Original: INT 21h/3Fh, cx=8, dx=0x2BB4
    // Stage 5.2: with the open-asset tree the same bytes come from record 0
    // — its 8B header IS the first 8 bytes of the archive table, and its
    // comp block starts exactly at offset[0] where the 0x20 game header
    // lives (structural fact: the game header is chunk 0's comp block).
    bool hdr_from_assets = false;
    if (v2_assets_on()) {
        static uint8_t rec0[64];
        uint8_t hdr8[8]; uint16_t lead = 0;
        uint32_t n = v2_assets_read(0, hdr8, &lead, rec0, sizeof(rec0));
        if (n >= 0x20) {
            g.store(DS_CHUNK_HDR, hdr8, 8);
            g.store(0x86B0, rec0, 0x20);
            hdr_from_assets = true;
        }
    }
    if (!hdr_from_assets) {
        if (!g.eng.archive) {
            // the open-asset tree without its record 0: nothing to read the header from — the
            // port's own case (the archive was never opened), reported as the read fault
            v2_fatal_10dba(g, 0x2CE7, 0x1E);
            return;
        }
        // 299A INT 21h/3F bx=handle cx=8 dx=2BB4 through sub_128a9 (a PUSHF/POPF wrapper: CF is
        // DOS's — set by an error, not by a short read: DOS returned the bytes it had, the magic
        // check below catches a short file); 29A5 JC loc_12A84: bx = ax = the DOS error, the
        // message DS:2CE7 "Unable to read data file."
        fseek(g.eng.archive, 0, SEEK_SET);
        clearerr(g.eng.archive);
        uint8_t entry[8];
        size_t got = fread(entry, 1, 8, g.eng.archive);
        g.store(DS_CHUNK_HDR, entry, (uint32_t)got);   // the bytes DOS returned, into ds:2BB4h on
        if (got < 8 && ferror(g.eng.archive)) { v2_fatal_10dba(g, 0x2CE7, v2_dos_err_read(errno)); return; }

        // 29A9 INT 21h/42 al=0 cx:dx = [2BB6]:[2BB4] (the seek, from the start); 29B7 JC loc_12A84
        // 29BB INT 21h/3F cx=20h dx=86B0 (the game header → ds:0x86B0..0x86CF); 29C6 JC loc_12A84
        uint32_t header_offset = (uint32_t)g.word(DS_CHUNK_HDR) | ((uint32_t)g.word(DS_CHUNK_HDR + 2) << 16);   // cx:dx = [2BB6]:[2BB4]
        if (fseek(g.eng.archive, (long)header_offset, SEEK_SET)) { v2_fatal_10dba(g, 0x2CE7, v2_dos_err_seek(errno)); return; }
        uint8_t head[0x20];
        got = fread(head, 1, 0x20, g.eng.archive);
        g.store(0x86B0, head, (uint32_t)got);          // the game header: mute_src/sound_card/music_card/magic
        if (got < 0x20 && ferror(g.eng.archive)) { v2_fatal_10dba(g, 0x2CE7, v2_dos_err_read(errno)); return; }
    }

    // 29CA CMP [86C4], 6969h; 29D0 JNZ loc_12A9D: bx = 0, the message DS:2D57
    // "Data.dat has been corrupted. Please re-install."
    if (g.datadat_magic() != 0x6969) {
        printf("V2-STARTUP: bad DATA.DAT magic %04X\n", g.datadat_magic());
        v2_fatal_10dba(g, 0x2D57, 0);
        return;
    }

#ifdef V2_ONLY
    // The game build runs the Sound Blaster Pro FM configuration whatever the
    // original SETUP wrote into the header's six card words (issue #3: a header
    // set to sound 0 / music 0 — the PC-speaker driver 0x1C7 and the music set
    // 0 — left the port's sound dead: no timbres, the sequence slots never
    // playing, the smart bomb's effect never finishing for the script).
    //   +6  [86B6] sound card → the driver chunk 0x1C7+k (v2_alloc_segments_12ab8,
    //                           seg000:6458)
    //   +8  [86B8] music set  → the bank 0x20C+k, the SFX set 0x207+k, every
    //                           track's variant table[track]+k (sub_1775d)
    //   +A..+10 [86BA..86C0]  → IO/IRQ/DMA/DRQ: pushed to the detect sub_1c615
    //                           = fn65 alone (sub_17561 eip 0x75B0..0x75C4); the
    //                           install sub_1c61b = fn66 takes the driver
    //                           descriptor's own words es:[bx+0C..12] (eip
    //                           0x75D3..0x75EB; SBPFM.ADV: 220h, FFFF, FFFF, FFFF)
    // The port models that one card: the SB Pro port block 220h..225h
    // (v2_native_opl.cpp) with the FM driver SBPFM.ADV 0x1CC on it; the MT-32
    // and SC-55 worlds load card 8 for themselves (v2_mt32.cpp). Another choice
    // in the header can only break it: a driver for hardware the port has not
    // got, or a detect probe at a port the model does not answer (the original
    // mutes the game on a failed detect, eip 0x7679; the m2c side answers the
    // detect with 1). So the six words become SETUP's canonical SB Pro record
    // (sound 5, music 2, 220h, IRQ 7, DMA 1, no DRQ); the header's mute
    // switches +2/+4 (→ ds:302/304, the "no music" / "no sound effects"
    // choice) and the rest of the record stay the file's, the file itself is
    // not touched. The TEST build keeps the file's words: the orig side reads
    // the same file. Same place for both sources of the record (the archive
    // and the content pack's 0000.bin, a copy of the pack builder's own header).
    {
        static_assert(DS_MUSIC_CARD == DS_SOUND_CARD + 2, "the six card words are contiguous");
        static const uint16_t sbpro[6] = { 5, 2, 0x220, 7, 1, 0xFFFF };
        uint16_t have[6];
        bool differs = false;
        for (int i = 0; i < 6; i++) {
            have[i] = g.word(DS_SOUND_CARD + 2 * i);
            if (have[i] != sbpro[i]) differs = true;
        }
        if (differs) {
            v2_log_out(Log::Game, "V2-STARTUP: the DATA.DAT header (written by the original SETUP) selects sound card %u, music %u, "
                   "IO %03Xh IRQ %u DMA %u DRQ %04X; the port runs the Sound Blaster Pro FM configuration "
                   "(sound 5, music 2, 220h, IRQ 7, DMA 1) - the file is left as it is\n",
                   have[0], have[1], have[2], have[3], have[4], have[5]);
            for (int i = 0; i < 6; i++) g.word(DS_SOUND_CARD + 2 * i, sbpro[i]);
        }
    }
#endif

    // BIOS ROM checksum at F000:0000 (0x7FF8 words) → ds:0x86D0
    // Original: gs=F000h, sum loop, XOR with INT 21h/36h (disk space), INT 21h/30h (DOS version)
    // BIOS ROM checksum + DOS disk/version XOR → ds:0x86D0
    // Original: gs=F000, sum 0x7FF8 words, XOR with INT 21h/36h + INT 21h/30h.
    // Copy protection check. Copy from real DS if available, else 0.
    if (v2_vm_real_ds_ptr) {
        g.bios_checksum(ld16u(v2_vm_real_ds_ptr + 0x86D0));
    } else {
        g.bios_checksum(0);
    }

    // Copy sound driver flags from game header
    // Original: ds:0x302 = ds:0x86B2, ds:0x304 = ds:0x86B4
    g.music_mute(g.music_mute_src());
    g.sfx_mute(g.sfx_mute_src());

    // INT 10h/1Ah: VGA display combination check — not needed (we know it's VGA)
    // CPU detection (EFLAGS test) — not needed (we're on modern CPU)

    // sub_179a8 / sub_179fb: joystick calibration — the port's transplanted
    // RETN was removed (the orig 2A55-2A7D detect runs again), so the mirror
    // must reproduce its DS writes. Under the deterministic 8253-latch model
    // (asm.cpp: latch step 0x1C00 per OUT 43h, pit starts 0xFFFF):
    //   sub_179a8: one lap — latch1=0xE3FF into [32880] (79C4/79CB byte
    //   writes), [3287E] accumulates one 0x10 step, elapsed 0x1C00 >= 0x1BF8
    //   exits; sub_179fb probes the idle port (IN 0x201 -> 0xFF, NOT=0,
    //   TEST 3 == 0) -> full LOOPE -> JCXZ bail: [32882] untouched, CF=1 ->
    //   the 2A61 JC skips the 86D2..86D8 threshold writes.
    g.vsync_calib(0x0010); // word_3287E
    g.pit_latch(0xE3FF);   // word_32880
    g.joystick_present(0); // ds:86DA = 0 (2A58 + no 2A7D)
}

// sub_12ca3: game state initialization — clear misc state variables.
static void v2_game_state_init_12ca3(GameState& g) {
    g.scratch_32e_b(0);               // byte ds:32Eh
    g.scratch_28_b(0);                // byte ds:28h
    g.hud_sel_si(0);         // word ds:3D4h
    g.game_mode_ac(0);         // word ds:3CCh (word_288AC)
    g.scratch_336(0);         // word ds:336h
    g.scratch_34a(0);         // word ds:34Ah
    g.scratch_34c(0);         // word ds:34Ch
    g.frame_flags(0);         // word ds:334h
    g.scratch_331(0);         // word ds:331h
    g.music_track(0xFFFF);   // word ds:25AFh (current music track = none)
    g.active_viking(0xFFFF);    // word ds:3C2h (active viking = none)
}

// sub_108b8: set starting level + init health.
// Calls sub_12ce4 (health init), sets word_2AAA9 = 0x27 (level 39), word_288A2 = 0.
static void v2_start_level_set_108b8(GameState& g) {
    v2_viking_health_init_12ce4(g);                      // sub_12CE4: health init
    g.level_load(0x27);     // word_2AAA9 = starting level (39 = 0x27)
    g.active_viking(0);     // word_288A2 = active viking = 0
}

// v2_startup: one-time initialization — replaces eip 0x0000..0x0014 call chain.
// 1. Load ds_static.bin (pristine EXE data segment)
// 2. Run sub_12948..sub_108b8 on shadow DS (fills runtime data)
// After this, shadow DS is equivalent to real DS after original startup.
void v2_startup(GameState& g) {
    if (g.eng.startup_done) return;
    g.eng.startup_done = true;

    // Step 1: Load static EXE data into shadow DS. Without it there is no game to run: the startup used to print
    // a line and go on with an empty data segment — a black window with the frame counter running.
    if (!v2_load_exe_ds(g)) {
        printf("V2-STARTUP: FAILED — ds_static.bin not found\n");
        v2_port_fatal("ds_static.bin is missing or is not the 65536 bytes it ships with.\n"
                      "The file belongs to the game: it is looked for in the directory the game is started from "
                      "and beside the vikings binary.");
    }

    // Stage 4 II.c: the live shadow becomes the canonical evac world —
    // evacuated fields are carried by g_gs_evac members from here on
    // (write-through keeps the image identical; per-frame check guards).
    if (g.ds) v2_gs_evac_set_canonical(g.ds);   // (a state that is its own fields is bound to nothing)

    v2_log_out(Log::Game, "V2-STARTUP: running one-time init (sub_12948..sub_108b8)\n");
    v2_dos_init_12948(g);   // PRNG seed
    v2_open_data_dat_12989(g);   // DATA.DAT open + header
    v2_alloc_segments_12ab8(g);   // segment alloc + chunk decompress (level tables)
    v2_ail_init_17561(g);   // AIL sound init: the driver is up from here on (v2_ail_boot)
    v2_vga_modex_init_167ff(g);   // VGA Mode X: the DS flags (the port sets no video mode)
    v2_game_state_init_12ca3(g);   // game state clear
    v2_start_level_set_108b8(g);   // starting level + health

    // --debug CLI flag: enable orig debug-build cheats (F4 INT 3, F5/F6 level
    // cheats). Orig conditional at eip 0xFE: TEST word_286E2, 0xFFFFh; JZ skip.
    // MUST be after ds_static.bin load (which would overwrite earlier writes).
    if (g_debug_mode) {
        g.flag_202(1);
        v2_log_out(Log::Game, "V2-STARTUP: shadow word_286E2=1 (debug cheats enabled)\n");
    }

    v2_log_out(Log::Game, "V2-STARTUP: complete\n");
}

// Legacy API: copy real DS + segments from original emulator.
// Still used for segment data copy and for verification (v2_vm_real_ds_ptr).
void v2_vm_init_shadow_early(uint16_t ds_val) {
    if (!v2_m2c_base) return;
    [[maybe_unused]] uint8_t* ds = v2_m2c_base + ((uint32_t)ds_val << 4);
    v2_current_ds_val = ds_val;
#ifdef V2_ONLY
    // V2_ONLY: orig m2c main loop disabled, real DS not updated per-frame.
    // Setting v2_vm_real_ds_ptr=nullptr disables ALL verify/compare paths
    // (PSNAP, PRE-VM-CMP, POSTVM-HASH, ITEM-TRAP, replay_verify, etc).
    v2_vm_real_ds_ptr = nullptr;
    v2_log_out(Log::Game, "V2: init_shadow_early: V2_ONLY mode — real DS verify disabled\n");
#else
    v2_vm_real_ds_ptr = ds;
    // DS is NOT copied — loaded from ds_static.bin + v2_startup instead.
    // Only set real_ds_ptr for verification comparisons.
    v2_log_out(Log::Game, "V2: init_shadow_early: real DS at 0x%04X (for verify only)\n", ds_val);
#endif
    // (HW WP disabled — using ANIMDATA full compare instead.)
}

void v2_vm_run_init(GameState& g, uint16_t ds_val) {
    if (!g.eng.world_loaded) return;
    v2_vm_init_table(); // ensure VM opcode table initialized before sub_115d2
    v2_current_ds_val = ds_val;
#ifndef V2_ONLY
    // Don't reset real_ds_ptr in V2_ONLY mode — keep nullptr to disable verify.
    v2_vm_real_ds_ptr = v2_m2c_base + ((uint32_t)ds_val << 4);
#endif
    v2_log_out(Log::Game, "V2: running v2_load_level_11080 on shadow DS (level=%d)...\n", g.eng.current_level);
    v2_log_out(Log::Game, "V2: shadow seg ptrs: ES=%04X TG=%04X AN=%04X GS=%04X FS=%04X CH=%04X\n",
           g.seg_tilemap(), g.seg_tilegfx(),
           g.seg_anim(), g.seg_gs(),
           g.seg_fs(), g.seg_chunk());
    v2_load_level_11080(g);
    // Mirror orig seg000.cpp:1934 eip 0x18 (right after first CALL sub_11080):
    //   MOV word_3287C, 1   ; arms vsync counter for first main-loop iteration
    // Without this, shadow[0xA39C]=0 (last sub_10130 in fade-in DECd it) while
    // real[0xA39C]=1 → 1-byte verify diff at frame 1.
    g.vsync_count(1);
    v2_log_out(Log::Game, "V2: v2_load_level_11080 complete, level=%d\n", g.eng.current_level);
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/startup.inc"
#endif
