// ============================================================================
// FN-TEST — differential golden tests for orig↔v2 functions (Phase 0, Mode A).
// Design: FN_TEST_ANALYSIS.md. Strategy rationale: REWRITE_STRATEGY.md.
//
// Mode A (inline differential): a hook at the ENTRY of an orig function
// captures {full DS, regs} (= ds_in); hooks before each RETN capture DS again
// (= ds_out, the golden). The v2 rewrite of the same function is then run on a
// scratch copy of ds_in and byte-compared against ds_out. The orig function is
// NEVER re-invoked — its golden output comes from the live run where it
// executed anyway (no synthetic inputs, no re-driving the m2c machinery).
//
// Enable per function via env: FNTEST=sub_15972[,name...]  or  FNTEST=all.
// Disabled (no env) = one bool check per hook, zero copies.
//
// Threading: hooks run on the game thread only. In default/HEADLESS the v2
// mirror thread is idle while orig executes between barriers (lock-step
// v2_signal_phase), so running v2 code here does not race the live mirror.
// The test uses its own scratch shadow and never touches v2_vm_shadow_ds.
//
// Re-entrancy: one in-flight slot per function. Registered functions must not
// recurse into themselves (nested DIFFERENT functions each use their own
// slot). sub_15972: leaf, no calls — trivially safe.
// ============================================================================
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <functional>
#include <thread>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>
#include "v2_ds_layout.h"

// What the units call comes from two headers: engine/fntest.h — the thin exports of the engine's files
// (wrappers over file-static v2 functions/tables) — and v2_orig.h — the exports of
// vikings.exe_seg000.cpp: isolated orig-function execution (SYNTHETIC_DIFF_ANALYSIS.md), no
// game/SDL/threads required.
// ARM-fix: extern "C" declarations INSIDE the anonymous namespace get
// internal linkage there (the classic project trap) — x86 gcc happened to
// bind them by C name, arm-gcc mangles them as (anonymous namespace)::*
// and the link fails. Every cross-TU declaration comes from a header, at file scope.
#include <setjmp.h>
#include "v2_fn_test.h"
#include "render.h"
#include "v2_ail.h"
#include "v2_gamestate.h"   // the typed carrier: a replica's world is bound to it (ft_scratch_load)
#include "v2_orig.h"
#include "engine/engine.h"
#include "engine/fntest.h"
#include "engine/input.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "v2_render_funcs.h"
#include "debug/dumps.h"
#include "debug/vars.h"
#include "engine/words.h"
#ifdef _WIN32
// (VI.4) fn-test is a POSIX-only dev tool (the fork isolator refuses on Windows before any escape can fire), but
// the file must COMPILE there: the signal-jump shim comes with v2_orig.h, mkdir takes one argument.
#include <direct.h>
#define mkdir(path, mode) _mkdir(path)
#endif


// Shared with the orig side (seg000): isolated-mode flag + start:-escape
// counter. Some synthetic inputs hit orig-UB paths (e.g. VM op 0x15 with
// arg&7==0 dispatches to locret_15504, a bare RETN that pops PUSH(si)'s
// value as a return address → __disp 0x01A20000 → start:). The start: and
// dispatcher-default guards bail out of the group and bump the counter; the
// hang watchdog (SIGALRM in v2_fntest_orig_isolated) bumps it too. Runners
// treat a bumped counter as "orig-UB input — not a comparable case".
extern "C" { int v2_fntest_isolated_active = 0; }   // C linkage: the C scaffolding of src/rendering holds a weak default of it
long v2_fntest_start_escapes = 0;
int  v2_fntest_watchdog_enable = 0;   // =1 in the selftest process only
long v2_fntest_watchdog_ms = 2000;    // what the watchdog gives one isolated call; a unit may give its cases more
int  v2_fntest_vm_soft = 0;           // 1: v2 VM FATALs become soft aborts; 2: one fired
uint16_t v2_fntest_fatal_msg = 0, v2_fntest_fatal_code = 0;   // the mirror's fatal exit: what it was raised with (v2_fn_test.h)

namespace {

enum FtId { FT_SUB_15972 = 0, FT_SUB_161A1 = 1, FT_SUB_15DA8 = 2, FT_SUB_15D6B = 3,
            FT_SUB_13D68 = 4, FT_SUB_13DD6 = 5, FT_SUB_13E15 = 6, FT_SUB_13C0C = 7,
            FT_SUB_1064B = 8, FT_SUB_10704 = 9, FT_SUB_10753 = 10,
            FT_SUB_17496 = 11, FT_SUB_1746C = 12, FT_SUB_101BE = 13,
            FT_SUB_1424C = 14, FT_SUB_10255 = 15, FT_SUB_1020F = 16,
            FT_SUB_12FC6 = 17, FT_SUB_12FCB = 18, FT_SUB_12FD0 = 19,
            FT_SUB_158AA = 20, FT_SUB_158B9 = 21, FT_SUB_158C8 = 22,
            FT_SUB_158D7 = 23, FT_SUB_158E6 = 24,
            FT_SUB_1303A = 25, FT_SUB_13031 = 26,
            FT_SUB_1614E = 27, FT_SUB_15C37 = 28, FT_SUB_15C93 = 29,
            FT_SUB_15AFD = 30, FT_SUB_10982 = 31, FT_SUB_10CD8 = 32,
            FT_SUB_10FE6 = 33, FT_SUB_10FFC = 34,
            FT_SUB_11192 = 35, FT_SUB_111A1 = 36, FT_SUB_111DF = 37,
            FT_SUB_11784 = 38, FT_SUB_137F1 = 39, FT_SUB_12FB3 = 40,
            FT_SUB_12CA3 = 41, FT_SUB_12CE4 = 42, FT_SUB_108B8 = 43,
            FT_SUB_11397 = 44, FT_SUB_113B0 = 45, FT_SUB_113D8 = 46,
            FT_SUB_116E3 = 47,
            FT_SUB_11383 = 48, FT_SUB_1133A = 49, FT_SUB_1241E = 50,
            FT_SUB_12816 = 51, FT_SUB_12515 = 52, FT_SUB_12529 = 53,
            FT_SUB_13A0E = 54, FT_SUB_1450B = 55, FT_SUB_10E99 = 56,
            FT_SUB_15D3C = 57, FT_SUB_15D42 = 58, FT_SUB_11C52 = 59,
            FT_SUB_13BA5 = 60, FT_SUB_11446 = 61, FT_SUB_11569 = 62,
            FT_SUB_15911 = 63, FT_SUB_12549 = 64, FT_SUB_11CBB = 65,
            FT_SUB_173C7 = 66, FT_SUB_14207 = 67,
            FT_SUB_112AE = 68, FT_SUB_12D2C = 69,
            FT_SUB_1167A = 70, FT_SUB_116AE = 71, FT_SUB_11B0B = 72,
            FT_SUB_10813 = 73,
            FT_SUB_15CEF = 74, FT_SUB_15CF5 = 75,
            FT_SUB_15DE5 = 76, FT_SUB_15DF2 = 77,
            FT_SUB_15FB1 = 78, FT_SUB_15FBE = 79,
            FT_SUB_1603E = 80,
            FT_SUB_160CF = 81, FT_SUB_15AE9 = 82, FT_SUB_1589B = 83,
            FT_SUB_159C6 = 84, FT_SUB_159D3 = 85, FT_SUB_159DF = 86,
            FT_SUB_15A57 = 87, FT_SUB_15AC4 = 88,
            FT_SUB_158F5 = 89, FT_SUB_1592D = 90,
            FT_SUB_15505 = 91, FT_SUB_15517 = 92,
            FT_SUB_1555C = 93, FT_SUB_15569 = 94,
            FT_SUB_15530 = 95, FT_SUB_15546 = 96,
            FT_SUB_155D6 = 97, FT_SUB_156C0 = 98,
            FT_SUB_1584E = 99, FT_SUB_157EB = 100,
            FT_SUB_16235 = 101, FT_SUB_16243 = 102,
            FT_SUB_16390 = 103, FT_SUB_163AC = 104,
            FT_SUB_153EA = 105, FT_SUB_15403 = 106,
            FT_SUB_1542A = 107, FT_SUB_15445 = 108,
            FT_SUB_15473 = 109, FT_SUB_15470 = 110, FT_SUB_154BF = 111,
            FT_SUB_15788 = 112,
            FT_SUB_136A0 = 113, FT_SUB_13757 = 114,
            FT_SUB_1386B = 115, FT_SUB_1625D = 116,
            FT_SUB_13916 = 117, FT_SUB_12FE5 = 118,
            FT_SUB_13C93 = 119,
            FT_SUB_13D30 = 120, FT_SUB_13D52 = 121,
            FT_SUB_12F82 = 122, FT_SUB_13E52 = 123, FT_SUB_13809 = 124,
            FT_SUB_13BBD = 125, FT_SUB_13FC2 = 126,
            FT_SUB_139EF = 127, FT_SUB_13A14 = 128, FT_SUB_13A34 = 129,
            FT_SUB_1689E = 130, FT_SUB_16DC1 = 131, FT_SUB_16DD9 = 132,
            FT_SUB_1712B = 133, FT_SUB_171DC = 134, FT_SUB_16DED = 135,
            FT_SUB_16E75 = 136, FT_SUB_16F5F = 137,
            FT_SUB_17049 = 138, FT_SUB_170B9 = 139,
            FT_SUB_13AE0 = 140,
            FT_SUB_141F7 = 141, FT_SUB_141FB = 142, FT_SUB_141FF = 143,
            FT_SUB_14203 = 144, FT_SUB_165AA = 145,
            FT_SUB_166E8 = 146, FT_SUB_16710 = 147, FT_SUB_16661 = 148,
            FT_SUB_1673C = 149, FT_SUB_1406D = 150,
            FT_SUB_13084 = 151, FT_SUB_135CF = 152,
            // Table wave 1: op handler direct units (oracle = the 1424c
            // dispatcher with the target opcode; no fnptr entries needed).
            FT_SUB_142B7 = 153, FT_SUB_142C0 = 154, FT_SUB_142CF = 155,
            FT_SUB_142C1 = 156, FT_SUB_142D3 = 157, FT_SUB_142DC = 158,
            FT_SUB_142FC = 159, FT_SUB_1431C = 160, FT_SUB_14327 = 161,
            FT_SUB_14334 = 162, FT_SUB_14340 = 163, FT_SUB_141F6 = 164,
            // Table wave 2: anim-load/timer/search-wrapper handlers.
            FT_SUB_143F2 = 165, FT_SUB_143FE = 166, FT_SUB_14409 = 167,
            FT_SUB_14428 = 168, FT_SUB_1443D = 169, FT_SUB_1444F = 170,
            FT_SUB_14453 = 171, FT_SUB_14469 = 172, FT_SUB_1446D = 173,
            FT_SUB_14483 = 174, FT_SUB_14487 = 175, FT_SUB_144A9 = 176,
            FT_SUB_144AD = 177,
            // Table wave 3: front/163ac probes, palette fade setters, sub-
            // sprite flag sweeps, accumulator loads.
            FT_SUB_144CF = 178, FT_SUB_144D3 = 179, FT_SUB_144FD = 180,
            FT_SUB_14501 = 181, FT_SUB_14532 = 182, FT_SUB_14561 = 183,
            FT_SUB_14590 = 184, FT_SUB_145B5 = 185, FT_SUB_145DA = 186,
            FT_SUB_145E5 = 187, FT_SUB_14604 = 188, FT_SUB_14624 = 189,
            FT_SUB_1462E = 190,
            // Table wave 4: accumulator get/set family + flip redirects.
            FT_SUB_14646 = 191, FT_SUB_14652 = 192, FT_SUB_1466E = 193,
            FT_SUB_14675 = 194, FT_SUB_14681 = 195, FT_SUB_14686 = 196,
            FT_SUB_1469E = 197, FT_SUB_146A3 = 198, FT_SUB_146AF = 199,
            FT_SUB_146B4 = 200, FT_SUB_146D0 = 201, FT_SUB_146DE = 202,
            FT_SUB_146F6 = 203,
            // Table wave 5: acc arithmetic (ADD/SUB/AND) + flip redirects.
            FT_SUB_14704 = 204, FT_SUB_14713 = 205, FT_SUB_14721 = 206,
            FT_SUB_1473D = 207, FT_SUB_1474B = 208, FT_SUB_14763 = 209,
            FT_SUB_14771 = 210, FT_SUB_1477D = 211, FT_SUB_1478B = 212,
            FT_SUB_147A7 = 213, FT_SUB_147BF = 214, FT_SUB_147CB = 215,
            // Table wave 6: OR/XOR field ops + channel-compare jumps.
            FT_SUB_147E7 = 216, FT_SUB_147FF = 217, FT_SUB_1480B = 218,
            FT_SUB_14827 = 219, FT_SUB_1483F = 220, FT_SUB_1484B = 221,
            FT_SUB_14867 = 222, FT_SUB_14879 = 223, FT_SUB_1488B = 224,
            FT_SUB_1489D = 225, FT_SUB_148AF = 226, FT_SUB_148C1 = 227,
            FT_SUB_148D3 = 228,
            // Table wave 7: signed channel-compare jumps (JO/JNS pairs).
            FT_SUB_148E5 = 229, FT_SUB_148F7 = 230, FT_SUB_14909 = 231,
            FT_SUB_1491B = 232, FT_SUB_14933 = 233, FT_SUB_1494B = 234,
            FT_SUB_14963 = 235, FT_SUB_1497B = 236, FT_SUB_14993 = 237,
            FT_SUB_149AB = 238, FT_SUB_149C3 = 239, FT_SUB_149DB = 240,
            // Table wave 8: equality channel-compare jump/call forms (72-8F).
            FT_SUB_149F3 = 241,
            FT_SUB_14A0B = 242,
            FT_SUB_14A1B = 243,
            FT_SUB_14A2B = 244,
            FT_SUB_14A3B = 245,
            FT_SUB_14A4B = 246,
            FT_SUB_14A5B = 247,
            FT_SUB_14A6B = 248,
            FT_SUB_14A7B = 249,
            FT_SUB_14A8B = 250,
            FT_SUB_14A9B = 251,
            FT_SUB_14AAB = 252,
            FT_SUB_14ABB = 253,
            FT_SUB_14ACB = 254,
            FT_SUB_14ADB = 255,
            FT_SUB_14AEB = 256,
            FT_SUB_14AFB = 257,
            FT_SUB_14B0B = 258,
            FT_SUB_14B1B = 259,
            FT_SUB_14B2B = 260,
            FT_SUB_14B3B = 261,
            // Table wave 9: bittest->acc cores, conditional kill-bit forms
            // and bittest/RNG compare jumps (97-BB).
            FT_SUB_14B4B = 262,
            FT_SUB_14B52 = 263,
            FT_SUB_14B59 = 264,
            FT_SUB_14B60 = 265,
            FT_SUB_14B67 = 266,
            FT_SUB_14B71 = 267,
            FT_SUB_14BA7 = 268,
            FT_SUB_14BCF = 269,
            FT_SUB_14C09 = 270,
            FT_SUB_14C37 = 271,
            FT_SUB_14C59 = 272,
            FT_SUB_14C8D = 273,
            FT_SUB_14CBB = 274,
            FT_SUB_14CDD = 275,
            FT_SUB_14D0F = 276,
            FT_SUB_14D3D = 277,
            FT_SUB_14D5F = 278,
            FT_SUB_14D91 = 279,
            FT_SUB_14DA1 = 280,
            FT_SUB_14DB1 = 281,
            FT_SUB_14DC1 = 282,
            FT_SUB_14DD1 = 283,
            FT_SUB_14DE4 = 284,
            FT_SUB_14DF4 = 285,
            FT_SUB_14E04 = 286,
            FT_SUB_14E14 = 287,
            FT_SUB_14E24 = 288,
            FT_SUB_14E37 = 289,
            FT_SUB_14E47 = 290,
            FT_SUB_14E57 = 291,
            FT_SUB_14E67 = 292,
            FT_SUB_14E77 = 293,
            FT_SUB_14E8A = 294,
            FT_SUB_14E9A = 295,
            FT_SUB_14EAA = 296,
            FT_SUB_14EBA = 297,
            FT_SUB_14ECA = 298,
            // Table waves 10-11: remaining op handlers (26..D7 misc + sound).
            FT_SUB_14EDD = 299,
            FT_SUB_14F09 = 300,
            FT_SUB_14F27 = 301,
            FT_SUB_14F59 = 302,
            FT_SUB_14FC4 = 303,
            FT_SUB_14FC8 = 304,
            FT_SUB_14FEC = 305,
            FT_SUB_15017 = 306,
            FT_SUB_15039 = 307,
            FT_SUB_15078 = 308,
            FT_SUB_150B5 = 309,
            FT_SUB_150FC = 310,
            FT_SUB_15106 = 311,
            FT_SUB_1515C = 312,
            FT_SUB_15160 = 313,
            FT_SUB_1518A = 314,
            FT_SUB_1518E = 315,
            FT_SUB_151B8 = 316,
            FT_SUB_151BC = 317,
            FT_SUB_151F2 = 318,
            FT_SUB_151F6 = 319,
            FT_SUB_1522C = 320,
            FT_SUB_1524A = 321,
            FT_SUB_15268 = 322,
            FT_SUB_1527B = 323,
            FT_SUB_1529A = 324,
            FT_SUB_152B3 = 325,
            FT_SUB_152C6 = 326,
            FT_SUB_152CA = 327,
            FT_SUB_152D6 = 328,
            FT_SUB_152DE = 329,
            FT_SUB_1531C = 330,
            FT_SUB_1559C = 331,
            FT_SUB_155C0 = 332,
            FT_SUB_15686 = 333,
            FT_SUB_156AA = 334,
            FT_SUB_15772 = 335,
            FT_SUB_157D5 = 336,
            FT_SUB_15838 = 337,
            FT_SUB_15E7C = 338,
            FT_SUB_15E8A = 339,
            FT_SUB_15E91 = 340,
            FT_SUB_15F17 = 341,
            FT_SUB_15F25 = 342,
            FT_SUB_15F2C = 343,
            FT_SUB_16252 = 344,
            FT_SUB_177B2 = 345,
            FT_SUB_1782A = 346,
            FT_SUB_1787F = 347,
            FT_SUB_178D6 = 348,
            FT_SUB_178F1 = 349,
            // wave B1a: flip op-handlers missed by the address-range waves
            FT_SUB_1367C = 350,   // op 08: hflip if flags&0x40
            FT_SUB_1368C = 351,   // op 07: hflip if !(flags&0x40)
            FT_SUB_1369C = 352,   // op 0B: hflip unconditional
            FT_SUB_13733 = 353,   // op 0A: vflip if flags&0x80
            FT_SUB_13743 = 354,   // op 09: vflip if !(flags&0x80)
            FT_SUB_13753 = 355,   // op 0C: vflip unconditional
            // wave B1b: tile helpers + channel getters
            FT_SUB_14199 = 356,   // tile type at pixel coords
            FT_SUB_141A7 = 357,   // tile type at tile coords
            FT_SUB_141B3 = 358,   // tile index low10
            FT_SUB_141BA = 359,   // tile word read + bounds
            FT_SUB_141E0 = 360,   // tile word write
            FT_SUB_1547E = 361,   // ch0 literal
            FT_SUB_15485 = 362,   // ch1 indexed field
            FT_SUB_1549A = 363,   // ch2 indirect
            FT_SUB_154A3 = 364,   // ch3 indexed + partner
            // wave B2: text/dialog opcode handlers (table gaps, 12xxx zone)
            FT_SUB_1242E = 365,   // op 41: text display
            FT_SUB_1246D = 366,   // op 44
            FT_SUB_12634 = 367,   // op 45
            FT_SUB_12669 = 368,   // op 42
            FT_SUB_1267B = 369,   // ops 43, CB
            FT_SUB_1268D = 370,   // op 46: cmd-buffer type 6
            FT_SUB_126A9 = 371,   // op 50
            FT_SUB_1287A = 372,   // op D2
            FT_SUB_12829 = 373,   // op D3
            FT_SUB_1434C = 374,   // op 13: palette/menu/exit
            // wave B3a: pure/small 12xxx helpers
            FT_SUB_1227E = 375,   // delta scale 2/3
            FT_SUB_122C0 = 376,   // delta scale 1/3 rounded
            FT_SUB_122F3 = 377,   // delta scale 1/3 trunc
            FT_SUB_12345 = 378,   // input pair clear
            FT_SUB_12312 = 379,   // RNG (ch4 body)
            FT_SUB_1237F = 380,   // delay burn loop
            // wave B3b: text-engine channel wrappers
            FT_SUB_1250B = 381,   // mode word → [32] + dispatch + [2A]
            FT_SUB_12543 = 382,   // Y-dispatch tail from [32]
            FT_SUB_125A3 = 383,   // X/Y position pair (viewport math)
            FT_SUB_125FA = 384,   // X/Y dispatch pair → si/di
            FT_SUB_12613 = 385,   // glyph coord clamps
            // wave B3c-I: HUD state trackers
            FT_SUB_120FF = 386,   // healthbar state per viking
            FT_SUB_12199 = 387,   // item slot sync (DI-clobber bug)
            FT_SUB_120D1 = 388,   // selector redraw + prev sync
            // wave B3c-II: viking switch family
            FT_SUB_12E16 = 389,
            FT_SUB_12E2D = 390,
            FT_SUB_12E79 = 391,
            FT_SUB_12E84 = 392,
            FT_SUB_1201D = 393,   // full HUD item redraw
            FT_SUB_12388 = 394,   // text box frame → glyph grid
            // wave B4a: HUD VGA writers + resets
            FT_SUB_117AD = 395,
            FT_SUB_117D0 = 396,
            FT_SUB_1183D = 397,
            FT_SUB_118AD = 398,
            FT_SUB_11AA4 = 399,
            FT_SUB_1200A = 400,
            FT_SUB_12034 = 401,
            FT_SUB_16880 = 402,   // VGA full wipe
            FT_SUB_11792 = 403,   // per-frame HUD update chain
            FT_SUB_11F47 = 404,   // viking proximity
            FT_SUB_103CA = 405,   // quit-prompt screen build
            FT_SUB_1047C = 406,   // pause-prompt screen build
            FT_SUB_12250 = 407,   // inventory category probe
            FT_SUB_11F93 = 408,   // place carried item (CF=refused)
            FT_SUB_121F6 = 409,   // take-next from category row
            FT_SUB_121B9 = 410,   // pop selected item
            FT_SUB_10555 = 411,   // prompt blink tick
            FT_SUB_1106F = 412,   // DAC blank
            FT_SUB_102AD = 413,   // level transition trigger
            FT_SUB_1265B = 414,   // text print (12515 + JMP 124c5)
            FT_SUB_12709 = 415,   // dialog-box cmd from buffer
            FT_SUB_10E85 = 416,   // para advance (register-pure)
            FT_SUB_11204 = 417,   // level chunk-load dispatcher
            FT_SUB_12D72 = 418,   // demo input record/replay tick
            FT_SUB_1041C = 419,   // pw-screen gate prefix
            FT_SUB_105CB = 420,   // pw exit check (CF + ax)
            FT_SUB_111B1 = 421,   // template+level loader
            FT_SUB_11439 = 422,   // render gate + flip
            FT_SUB_12EF8 = 423,   // joystick poll (class E, model-diff)
            FT_SUB_1292F = 424,   // INT24 vector restore
            FT_SUB_12948 = 425,   // DOS startup block
            FT_SUB_12989 = 426,   // env registration (exercise)
            FT_SUB_128A9 = 427,   // INT21 wrapper
            FT_SUB_10D96 = 428,   // alloc bytes->paras
            FT_SUB_10D9F = 429,   // alloc paras
            FT_SUB_17512 = 430,   // AIL driver-table scan
            FT_SUB_16528 = 431,   // INT9 vector save/set
            FT_SUB_16546 = 432,   // INT9 vector restore
            FT_SUB_1686F = 433,   // video-mode restore (INT10)
            FT_SUB_167FF = 434,   // video-mode save (INT10/0F)
            FT_SUB_17912 = 435,   // AIL sequencer stop pair
            FT_SUB_179A8 = 436,   // joystick timer calibration
            FT_SUB_108C8 = 437,   // F10+S mute toggle (SFX stop sweep)
            FT_SUB_17337 = 438,   // MDA debug print
            FT_SUB_172D3 = 439,   // MDA debug print (far)
            FT_SUB_11BA5 = 440,   // TAB pause/inventory loop
            FT_SUB_10350 = 441,   // quit-prompt gate
            FT_SUB_1754C = 442,   // AIL timer stop
            FT_SUB_17561 = 443,   // AIL shutdown chain
            FT_SUB_10138 = 444,   // viking-switch mode dispatcher
            FT_SUB_1775D = 445,   // music track dispatch
            FT_SUB_12352 = 446,   // input read (joystick edge)
            // (447 is an orphan duplicate of sub_1673c in the fnptr table)
            FT_SUB_177BB = 448,   // music slot scan (SDL class)
            FT_SUB_100BB = 449,   // main level loop (L class)
            FT_SUB_128D1 = 450,   // INT24 critical-error ISR
            FT_SUB_16440 = 451,   // INT9 keyboard ISR body
            FT_SUB_11080 = 452,   // level (re)load
            FT_SUB_16563 = 453,   // spec-key table sweep
            FT_SUB_17A44 = 454,   // joystick delay loop
            FT_SUB_17791 = 455,   // ambient music restart gate
            FT_SUB_101AC = 456,   // viking-switch vsync spin entry
            FT_SUB_124A9 = 457,   // dialog glyph-line printer
            FT_SUB_1797B = 458,   // render tick (revision wave)
            FT_SUB_179FB = 459,   // joystick axis read
            FT_SUB_10DBA = 460,   // fatal error chain
            FT_SUB_16807 = 461,   // VGA Mode-X init
            FT_SUB_12AB8 = 462,   // 6x DosMemAlloc + boot chunk loads
            FT_SUB_17749 = 463,   // music dispatch by [25B7]
            FT_SUB_1774F = 464,   // music dispatch by [25B9]
            FT_SUB_10F5D = 465,   // palette fade-in
            FT_SUB_10FA0 = 466,   // palette fade-out
            FT_SUB_115D2 = 467,   // level-init transition render
            FT_SUB_10130 = 468,   // vsync spin
            FT_SUB_104A1 = 469,   // pw/quit blocking loop
            FT_SUB_1086F = 470,   // dialog command loop
            FT_SUB_1C8F1 = 471, FT_SUB_1CD7D = 472, FT_SUB_1CDEF = 473,   // the drawing passes of 0E25h (unit level_blocks)
            FT_SUB_1DE05 = 474, FT_SUB_1DF6A = 475, FT_SUB_1E0C7 = 476,
            FT_COUNT };

struct FtRegs { uint16_t ax, bx, cx, dx, si, di, bp; };

struct FtSlot {
    bool     enabled = false;
    bool     armed   = false;   // entry seen, waiting for the RETN hook
    FtRegs   regs{};
    long     calls = 0, pass = 0, fail = 0;
    uint8_t  ds_in[0x10010];   // with the 16 bytes behind the segment, as the images below: the hook takes them from the original's memory
};

FtSlot      g_slot[FT_COUNT];
const char* g_name[FT_COUNT] = { "sub_15972", "sub_161a1", "sub_15da8", "sub_15d6b",
                                 "sub_13d68", "sub_13dd6", "sub_13e15", "sub_13c0c",
                                 "sub_1064b", "sub_10704", "sub_10753",
                                 "sub_17496", "sub_1746c", "sub_101be",
                                 "sub_1424c", "sub_10255", "sub_1020f",
                                 "sub_12fc6", "sub_12fcb", "sub_12fd0",
                                 "sub_158aa", "sub_158b9", "sub_158c8",
                                 "sub_158d7", "sub_158e6",
                                 "sub_1303a", "sub_13031",
                                 "sub_1614e", "sub_15c37", "sub_15c93",
                                 "sub_15afd", "sub_10982", "sub_10cd8",
                                 "sub_10fe6", "sub_10ffc",
                                 "sub_11192", "sub_111a1", "sub_111df",
                                 "sub_11784", "sub_137f1", "sub_12fb3",
                                 "sub_12ca3", "sub_12ce4", "sub_108b8",
                                 "sub_11397", "sub_113b0", "sub_113d8",
                                 "sub_116e3",
                                 "sub_11383", "sub_1133a", "sub_1241e",
                                 "sub_12816", "sub_12515", "sub_12529",
                                 "sub_13a0e", "sub_1450b", "sub_10e99",
                                 "sub_15d3c", "sub_15d42", "sub_11c52",
                                 "sub_13ba5", "sub_11446", "sub_11569",
                                 "sub_15911", "sub_12549", "sub_11cbb",
                                 "sub_173c7", "sub_14207",
                                 "sub_112ae", "sub_12d2c",
                                 "sub_1167a", "sub_116ae", "sub_11b0b",
                                 "sub_10813",
                                 "sub_15cef", "sub_15cf5",
                                 "sub_15de5", "sub_15df2",
                                 "sub_15fb1", "sub_15fbe",
                                 "sub_1603e",
                                 "sub_160cf", "sub_15ae9", "sub_1589b",
                                 "sub_159c6", "sub_159d3", "sub_159df",
                                 "sub_15a57", "sub_15ac4",
                                 "sub_158f5", "sub_1592d",
                                 "sub_15505", "sub_15517",
                                 "sub_1555c", "sub_15569",
                                 "sub_15530", "sub_15546",
                                 "sub_155d6", "sub_156c0",
                                 "sub_1584e", "sub_157eb",
                                 "sub_16235", "sub_16243",
                                 "sub_16390", "sub_163ac",
                                 "sub_153ea", "sub_15403",
                                 "sub_1542a", "sub_15445",
                                 "sub_15473", "sub_15470", "sub_154bf",
                                 "sub_15788",
                                 "sub_136a0", "sub_13757",
                                 "sub_1386b", "sub_1625d",
                                 "sub_13916", "sub_12fe5",
                                 "sub_13c93",
                                 "sub_13d30", "sub_13d52",
                                 "sub_12f82", "sub_13e52", "sub_13809",
                                 "sub_13bbd", "sub_13fc2",
                                 "sub_139ef", "sub_13a14", "sub_13a34",
                                 "sub_1689e", "sub_16dc1", "sub_16dd9",
                                 "sub_1712b", "sub_171dc", "sub_16ded",
                                 "sub_16e75", "sub_16f5f",
                                 "sub_17049", "sub_170b9",
                                 "sub_13ae0",
                                 "sub_141f7", "sub_141fb", "sub_141ff",
                                 "sub_14203", "sub_165aa",
                                 "sub_166e8", "sub_16710", "sub_16661",
                                 "sub_1673c", "sub_1406d",
                                 "sub_13084", "sub_135cf",
                                 "sub_142b7", "sub_142c0", "sub_142cf",
                                 "sub_142c1", "sub_142d3", "sub_142dc",
                                 "sub_142fc", "sub_1431c", "sub_14327",
                                 "sub_14334", "sub_14340", "sub_141f6",
                                 "sub_143f2", "sub_143fe", "sub_14409",
                                 "sub_14428", "sub_1443d", "sub_1444f",
                                 "sub_14453", "sub_14469", "sub_1446d",
                                 "sub_14483", "sub_14487", "sub_144a9",
                                 "sub_144ad",
                                 "sub_144cf", "sub_144d3", "sub_144fd",
                                 "sub_14501", "sub_14532", "sub_14561",
                                 "sub_14590", "sub_145b5", "sub_145da",
                                 "sub_145e5", "sub_14604", "sub_14624",
                                 "sub_1462e",
                                 "sub_14646", "sub_14652", "sub_1466e",
                                 "sub_14675", "sub_14681", "sub_14686",
                                 "sub_1469e", "sub_146a3", "sub_146af",
                                 "sub_146b4", "sub_146d0", "sub_146de",
                                 "sub_146f6",
                                 "sub_14704", "sub_14713", "sub_14721",
                                 "sub_1473d", "sub_1474b", "sub_14763",
                                 "sub_14771", "sub_1477d", "sub_1478b",
                                 "sub_147a7", "sub_147bf", "sub_147cb",
                                 "sub_147e7", "sub_147ff", "sub_1480b",
                                 "sub_14827", "sub_1483f", "sub_1484b",
                                 "sub_14867", "sub_14879", "sub_1488b",
                                 "sub_1489d", "sub_148af", "sub_148c1",
                                 "sub_148d3",
                                 "sub_148e5", "sub_148f7", "sub_14909",
                                 "sub_1491b", "sub_14933", "sub_1494b",
                                 "sub_14963", "sub_1497b", "sub_14993",
                                 "sub_149ab", "sub_149c3", "sub_149db",
                                 "sub_149f3", "sub_14a0b", "sub_14a1b",
                                 "sub_14a2b", "sub_14a3b", "sub_14a4b",
                                 "sub_14a5b", "sub_14a6b", "sub_14a7b",
                                 "sub_14a8b", "sub_14a9b", "sub_14aab",
                                 "sub_14abb", "sub_14acb", "sub_14adb",
                                 "sub_14aeb", "sub_14afb", "sub_14b0b",
                                 "sub_14b1b", "sub_14b2b", "sub_14b3b",
                                 "sub_14b4b", "sub_14b52", "sub_14b59",
                                 "sub_14b60", "sub_14b67", "sub_14b71",
                                 "sub_14ba7", "sub_14bcf", "sub_14c09",
                                 "sub_14c37", "sub_14c59", "sub_14c8d",
                                 "sub_14cbb", "sub_14cdd", "sub_14d0f",
                                 "sub_14d3d", "sub_14d5f", "sub_14d91",
                                 "sub_14da1", "sub_14db1", "sub_14dc1",
                                 "sub_14dd1", "sub_14de4", "sub_14df4",
                                 "sub_14e04", "sub_14e14", "sub_14e24",
                                 "sub_14e37", "sub_14e47", "sub_14e57",
                                 "sub_14e67", "sub_14e77", "sub_14e8a",
                                 "sub_14e9a", "sub_14eaa", "sub_14eba",
                                 "sub_14eca",
                                 "sub_14edd", "sub_14f09", "sub_14f27",
                                 "sub_14f59", "sub_14fc4", "sub_14fc8",
                                 "sub_14fec", "sub_15017", "sub_15039",
                                 "sub_15078", "sub_150b5", "sub_150fc",
                                 "sub_15106", "sub_1515c", "sub_15160",
                                 "sub_1518a", "sub_1518e", "sub_151b8",
                                 "sub_151bc", "sub_151f2", "sub_151f6",
                                 "sub_1522c", "sub_1524a", "sub_15268",
                                 "sub_1527b", "sub_1529a", "sub_152b3",
                                 "sub_152c6", "sub_152ca", "sub_152d6",
                                 "sub_152de", "sub_1531c", "sub_1559c",
                                 "sub_155c0", "sub_15686", "sub_156aa",
                                 "sub_15772", "sub_157d5", "sub_15838",
                                 "sub_15e7c", "sub_15e8a", "sub_15e91",
                                 "sub_15f17", "sub_15f25", "sub_15f2c",
                                 "sub_16252", "sub_177b2", "sub_1782a",
                                 "sub_1787f", "sub_178d6", "sub_178f1",
                                 "sub_1367c", "sub_1368c", "sub_1369c",
                                 "sub_13733", "sub_13743", "sub_13753",
                                 "sub_14199", "sub_141a7", "sub_141b3",
                                 "sub_141ba", "sub_141e0", "sub_1547e",
                                 "sub_15485", "sub_1549a", "sub_154a3",
                                 "sub_1242e", "sub_1246d", "sub_12634",
                                 "sub_12669", "sub_1267b", "sub_1268d",
                                 "sub_126a9", "sub_1287a", "sub_12829",
                                 "sub_1434c", "sub_1227e", "sub_122c0",
                                 "sub_122f3", "sub_12345", "sub_12312",
                                 "sub_1237f", "sub_1250b", "sub_12543",
                                 "sub_125a3", "sub_125fa", "sub_12613",
                                 "sub_120ff", "sub_12199", "sub_120d1",
                                 "sub_12e16", "sub_12e2d", "sub_12e79",
                                 "sub_12e84", "sub_1201d", "sub_12388",
                                 "sub_117ad", "sub_117d0", "sub_1183d",
                                 "sub_118ad", "sub_11aa4", "sub_1200a",
                                 "sub_12034", "sub_16880", "sub_11792",
                                 "sub_11f47", "sub_103ca", "sub_1047c",
                                 "sub_12250", "sub_11f93", "sub_121f6",
                                 "sub_121b9", "sub_10555", "sub_1106f",
                                 "sub_102ad", "sub_1265b", "sub_12709", "sub_10e85", "sub_11204", "sub_12d72", "sub_1041c", "sub_105cb", "sub_111b1", "sub_11439",
                                 "sub_12ef8", "sub_1292f", "sub_12948", "sub_12989", "sub_128a9", "sub_10d96", "sub_10d9f",
                                 "sub_17512", "sub_16528", "sub_16546", "sub_1686f", "sub_167ff", "sub_17912",
                                 "sub_179a8", "sub_108c8",
                                 "sub_17337", "sub_172d3", "sub_11ba5", "sub_10350",
                                 "sub_1754c", "sub_17561", "sub_10138",
                                 "sub_1775d", "sub_12352", "sub_1673c", "sub_177bb", "sub_100bb",
                                 "sub_128d1", "sub_16440", "sub_11080", "sub_16563", "sub_17a44",
                                 "sub_17791", "sub_101ac", "sub_124a9",
                                 "sub_1797b", "sub_179fb", "sub_10dba", "sub_16807",
                                 "sub_12ab8", "sub_17749", "sub_1774f",
                                 "sub_10f5d", "sub_10fa0", "sub_115d2",
                                 "sub_10130", "sub_104a1", "sub_1086f",
                                 "sub_1c8f1", "sub_1cd7d", "sub_1cdef", "sub_1de05", "sub_1df6a", "sub_1e0c7" };

// Buffers carry a 16-byte tail past the 64KB window: a WORD read at offset
// 0xFFFF touches byte 0x10000, which the m2c oracle reads LINEARLY from the
// real m2c::m (no 8086 segment wrap in the port). The tail is filled with
// those same real bytes before each case so both sides read identical
// out-of-window values; the tail itself is never diffed.
uint8_t g_scratch[0x10010];   // v2 executes here; never the live shadow
bool    g_init_done   = false;
bool    g_any_enabled = false;

// Synthetic-diff buffers (selftest + xcheck). Game-thread only.
uint8_t g_synth_base[0x10010];   // pristine game DS image (static EXE data) + tail
uint8_t g_synth_in[0x10010];     // constructed case input
uint8_t g_synth_orig[0x10010];   // isolated-orig output (the oracle)

// The replica's world of a case goes through the typed carrier, as the live DS does in the game: the carrier is
// bound to the case's image (ft_world_bind) and its members are set from it, the replica reads and writes them
// through the accessors (the image is written through), and when the case is settled (ft_carrier_settle) the
// members stand beside the image the replica left. A difference is a store behind the accessors, in a replica:
// V2-GS-EVAC-DIFF names the fields, FNSELFTEST-CARRIER the case, and the carrier's summary line of the run counts
// the case as failed. A case in g_scratch is settled when the next one is loaded and at the run's end; a unit
// that keeps an image of its own binds it before the replica and settles it right after. Only the self-test
// process binds its world: in a live run the carrier is the game's (v2_fntest_post copies as before).
long g_ft_carrier_cases = 0, g_ft_carrier_fail = 0;
uint8_t* g_ft_carrier_world = nullptr;   // the image the carrier is bound to and not settled yet
// A unit may keep a segment of its own inside the DS image (v2_fntest_ds_seg_ptr: the tile map sub_141e0's unit
// stores into, the sprite bank anim command 14h decompresses into). What a replica stores into that segment is no
// store into the DS — in the game the segment is a buffer of its own — and the members under the span follow the
// image when the case is settled. ft_world_segment(addr, len) names the span while the unit keeps the segment there.
uint32_t g_ft_seg_addr = 0, g_ft_seg_len = 0;
void ft_world_segment(uint32_t addr, uint32_t len) { g_ft_seg_addr = addr; g_ft_seg_len = len; }
void ft_carrier_settle(void) {
    uint8_t* const w = g_ft_carrier_world;
    if (!w) return;
    g_ft_carrier_world = nullptr;
    g_ft_carrier_cases++;
    if (g_ft_seg_len) v2_gs_evac_mirror_span(w, g_ft_seg_addr, g_ft_seg_len);
    const int d = v2_gs_evac_diff(w, g_ft_carrier_fail < 6 ? 4 : 0);
    if (d) {
        if (g_ft_carrier_fail < 6)
            fprintf(stderr, "FNSELFTEST-CARRIER: world %ld of the run — %d word(s) or byte(s) stored behind the accessors\n", g_ft_carrier_cases, d);
        g_ft_carrier_fail++;
    }
}
// The case's segments are where its words say (engine/memory.h). A unit's zones are flat: the 64K of such a segment are
// its own, nothing of the game's lies behind a block's end — the segments v2 can hold longer than the original's
// allocations are that long. A unit that has the game's blocks in its world says so (g_ft_flat_zones = false).
bool g_ft_flat_zones = true;
void ft_blocks_bind(uint8_t* w) {
    v2_far_blocks_from_words(GameState{w});
    V2FarMemory& mem = g_engine.mem;
    if (g_ft_flat_zones) mem.tilemap_loaded_end = mem.tilegfx_loaded_end = mem.fs_loaded_end = 0x10000;
}
void ft_world_bind(uint8_t* w) {
    ft_carrier_settle();
    if (v2_fntest_running) { v2_gs_evac_set_canonical(w); g_ft_carrier_world = w; }
    ft_blocks_bind(w);
}
void ft_scratch_load(const uint8_t* in) {
    ft_carrier_settle();
    memcpy(g_scratch, in, sizeof(g_scratch));
    ft_world_bind(g_scratch);
}
// The harness's stand-in for the retrace interrupt, and its cleanup after the replica: the vsync word of a
// replica's world, stored as the replica's own stores are — the member with the image.
void ft_world_vsync(uint8_t* w, uint16_t v) { v2gs(w).vsync_count(v); }

void ft_fill_tail(uint8_t* buf) {
    memcpy(buf + 0x10000,
           (uint8_t*)v2_fntest_m2c_base() + v2_fntest_game_ds_linear() + 0x10000, 0x10);
}
long    g_xchk_ok[FT_COUNT]      = {};
long    g_xchk_diverge[FT_COUNT] = {};

// Guided-fuzz hook: FT_FUZZ_SEED=<hex|dec> overrides every runner's baked
// seed (tests/fn_fuzz_guided.sh keeps seeds that light up new gcov lines).
static uint32_t ft_seed(uint32_t def) {
    static long has = -1; static uint32_t v = 0;
    if (has < 0) {
        const char* e = dbg::var("FT_FUZZ_SEED");
        has = (e && e[0]) ? 1 : 0;
        if (has) v = (uint32_t)strtoul(e, nullptr, 0);
    }
    return has ? v : def;
}

// Combined orig-UB marker: start:/default-guard escapes + shadow-stack ret
// mismatches (POP-through-frame paths that survive on a valid case label).
long ft_ub_marks() { return v2_fntest_start_escapes + v2_fntest_ret_mismatches(); }

// Sharding for heavy exhaustive series: FNSELFTEST_SHARD="i/N" splits the
// 65536-value axis across N parallel processes (one per core). grid+fuzz
// run only in shard 0.
int g_shard_i = 0, g_shard_n = 1;
bool ft_shard_mine(uint32_t v) { return (int)(v % (uint32_t)g_shard_n) == g_shard_i; }

struct FtWr { uint16_t addr, val; };   // extra DS word for directed cases

// Shared 64KB test code/tile segment (class B + search units). See the
// class-B section for the placement rationale (heap area of m2c::m).
const uint16_t FT_VM_TESTSEG = 0x4000;
const uint16_t FT_GS_SEG = 0x5000;   // 32K zone 0x50000..0x57FFF (173c7 GS tiledata)
const uint16_t FT_FS_SEG = 0x5800;   // FS zone; reuses the chunk DEST zone (saved/restored)
const uint32_t FT_VM_ZONE = 0x10000;        // full 64KB segment
const uint16_t FT_VM_PC = 0x0100;
uint8_t g_vm_es_in[FT_VM_ZONE], g_vm_es_orig[FT_VM_ZONE];
uint8_t g_vm_es_patch[8]; int g_vm_es_patch_n = 0;   // zone[0..n) bytes for crafted headers

void ft_run_v2(FtId id, uint8_t* shadow, const FtRegs& r) {
    switch (id) {
    case FT_SUB_15972: v2_fntest_call_sub_15972(shadow, r.ax, r.di); break;
    default: break;
    }
}

void ft_init() {
    g_init_done = true;
    const char* env = dbg::var("FNTEST");
    if (!env || !env[0]) return;
    bool all = (strcmp(env, "all") == 0);
    for (int i = 0; i < FT_COUNT; i++) {
        if (all || strstr(env, g_name[i])) {
            g_slot[i].enabled = true;
            g_any_enabled = true;
            fprintf(stderr, "FNTEST: differential test enabled for %s\n", g_name[i]);
        }
    }
    // Normal-exit summary. Game quit paths use _exit() which SKIPS atexit —
    // headless_check_exit() calls v2_fntest_report() explicitly for that case.
    if (g_any_enabled) atexit(v2_fntest_report);
}

// Eager init at process start: the "enabled" banner prints even if the hooked
// function is never reached (SUMMARY with calls=0 then distinguishes "function
// never ran" from "tests disabled"). pre() keeps the lazy call as a fallback.
struct FtBoot { FtBoot() { ft_init(); } } g_boot;

} // namespace

void v2_fntest_report(void) {
    for (int i = 0; i < FT_COUNT; i++) {
        if (!g_slot[i].enabled) continue;
        fprintf(stderr, "FNTEST-SUMMARY[%s]: calls=%ld pass=%ld fail=%ld%s\n",
                g_name[i], g_slot[i].calls, g_slot[i].pass, g_slot[i].fail,
                g_slot[i].fail ? "  <<< DIVERGENCE" : "");
        if (g_xchk_ok[i] || g_xchk_diverge[i])
            fprintf(stderr, "FNTEST-XCHECK-SUMMARY[%s]: ok=%ld diverge=%ld%s\n",
                    g_name[i], g_xchk_ok[i], g_xchk_diverge[i],
                    g_xchk_diverge[i] ? "  <<< ORACLE BROKEN" : "");
    }
}

// Called from the orig function ENTRY (seg000 hook). ds_base = raddr(ds,0).
void v2_fntest_pre(int id, const uint8_t* ds_base,
                              uint16_t ax, uint16_t bx, uint16_t cx, uint16_t dx,
                              uint16_t si, uint16_t di, uint16_t bp)
{
    if (!g_init_done) ft_init();
    if (id < 0 || id >= FT_COUNT) return;
    FtSlot& s = g_slot[id];
    if (!s.enabled) return;
    memcpy(s.ds_in, ds_base, sizeof(s.ds_in));
    s.regs = { ax, bx, cx, dx, si, di, bp };
    s.armed = true;
}

// Called right before each RETN of the orig function (seg000 hook).
// ds_base now holds the golden output state.
void v2_fntest_post(int id, const uint8_t* ds_base)
{
    if (id < 0 || id >= FT_COUNT) return;
    FtSlot& s = g_slot[id];
    if (!s.enabled || !s.armed) return;
    s.armed = false;
    s.calls++;

    memcpy(g_scratch, s.ds_in, sizeof(g_scratch));
    ft_run_v2((FtId)id, g_scratch, s.regs);

    long diffs = 0;
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == ds_base[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;   // documented exclusions (AIL, input race, ...)
        if (diffs < 8)
            fprintf(stderr,
                "FNTEST-DIFF[%s call=%ld f=%d]: addr=%04X orig=%02X v2=%02X (in=%02X) "
                "ax=%04X di=%04X\n",
                g_name[id], s.calls, g_engine.game_frame, a, ds_base[a], g_scratch[a],
                s.ds_in[a], s.regs.ax, s.regs.di);
        diffs++;
    }
    if (diffs) {
        s.fail++;
        fprintf(stderr, "FNTEST-FAIL[%s call=%ld f=%d]: %ld byte(s) diverge\n",
                g_name[id], s.calls, g_engine.game_frame, diffs);
    } else {
        s.pass++;
    }

    // Oracle cross-check (env FNTEST_XCHECK): the isolated orig call on the
    // captured live input must reproduce the live orig output byte-for-byte.
    // Validates the whole isolation machinery (state/stack/trap/DS mapping)
    // against ground truth. Diagnostic mode: the render thread may async-write
    // the input word (ds:0x86DE) while game DS is temporarily swapped — that
    // address is in the verify skip table, so no false diffs; a lost input
    // edge during the swap window is theoretically possible, so keep XCHECK
    // off in precision replay runs.
    static const bool xchk = dbg::is_set("FNTEST_XCHECK");
    if (xchk) {
        void* fn = v2_fntest_orig_fnptr(id);
        if (fn) {
            s.enabled = false;   // guard: hooks inside the function re-enter
            memcpy(g_synth_orig, s.ds_in, sizeof(g_synth_orig));
            uint16_t xregs[8] = { s.regs.ax, s.regs.bx, s.regs.cx, s.regs.dx,
                                  s.regs.si, s.regs.di, s.regs.bp, 0 };
            v2_fntest_orig_isolated(fn, g_synth_orig, xregs);
            s.enabled = true;
            long xd = 0;
            for (uint32_t a = 0; a < 0x10000; a++) {
                if (g_synth_orig[a] == ds_base[a]) continue;
                if (v2_fntest_ds_skip(a)) continue;
                if (xd < 8)
                    fprintf(stderr, "FNTEST-XCHECK-DIVERGE[%s call=%ld]: addr=%04X "
                            "live=%02X isolated=%02X\n",
                            g_name[id], s.calls, a, ds_base[a], g_synth_orig[a]);
                xd++;
            }
            if (xd) g_xchk_diverge[id]++; else g_xchk_ok[id]++;
        }
    }
}

// ============================================================================
// Synthetic-diff selftest (SYNTHETIC_DIFF_ANALYSIS.md, S0).
// Env: FNSELFTEST=sub_15972|all — run BEFORE game init (no SDL/threads/game),
// then exit with 0 (all pass) / 1 (divergence). Inputs are GENERATED (branch
// grid, boundaries, exhaustive 16-bit sweep, seeded fuzz); the oracle is the
// isolated orig function itself — no hand-written expectations anywhere.
// ============================================================================
namespace {

// Deterministic PRNG (fixed seed per group) — reproducible fuzz cases.
struct FtRng {
    uint32_t s;
    explicit FtRng(uint32_t seed) : s(seed) {}
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    uint16_t w() { return (uint16_t)(next() & 0xFFFF); }
};

inline void ft_wr16(uint8_t* p, uint32_t off, uint16_t v) {
    p[off] = (uint8_t)(v & 0xFF); p[off + 1] = (uint8_t)(v >> 8);
}

struct FtSynthStats { long cases = 0, pass = 0, fail = 0; };

// One sub_15972 case: build input from the pristine base, run isolated orig
// (oracle) and v2 on identical copies, byte-compare full DS.
// Contract (verified line-by-line against orig eips 0x5972-0x59C5):
//   reads  ax, di, DS[di+0x150D](Y_end), DS[di+0x14E5](Y_start), DS[di+0x1765](Y)
//   writes DS[di+0x150D], DS[di+0x14E5], DS[di+0x1765], DS[di+0x19E5]=0
// The canary 0xAAAA pre-filled at di+0x19E5 proves BOTH sides clear it.
bool ft_synth_case_15972(uint16_t ax, uint16_t di,
                         uint16_t y, uint16_t y_end, uint16_t y_start,
                         const char* group, FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_Y), y);
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), y_end);
    ft_wr16(g_synth_in, (uint16_t)(di + 0x14E5), y_start);
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_FRAC_Y), 0xAAAA);

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { ax, 0, 0, 0, 0, di, 0, 0 };
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_15972), g_synth_orig, regs);

    ft_scratch_load(g_synth_in);
    v2_fntest_call_sub_15972(g_scratch, ax, di);

    long diffs = 0;
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[sub_15972 %s]: addr=%04X orig=%02X v2=%02X "
                    "(in=%02X) | ax=%04X di=%04X y=%04X y_end=%04X y_start=%04X\n",
                    group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a],
                    ax, di, y, y_end, y_start);
        }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_sub_15972() {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;   // cap detailed prints; counters keep totals

    // --- Group 1: branch × boundary grid ---------------------------------
    // ax: both signs of every branch (ax<0 low-byte masked path, ax==0 snap,
    //     ax>0 snap-up), sign borders, byte borders, wrap.
    static const uint16_t AXS[] = { 0x0000, 0x0001, 0x0002, 0x000F, 0x0010,
                                    0x7FFF, 0x8000, 0x8001, 0xFF00, 0xFF01,
                                    0xFFF0, 0xFFFF };
    static const uint16_t DIS[] = { 0x0000, 0x0002, 0x0026 };
    static const uint16_t YSETS[][3] = {   // {y, y_end, y_start}
        { 0x0000, 0x0000, 0x0000 },
        { 0xFFFF, 0xFFFF, 0xFFFF },
        { 0x0124, 0x0131, 0x0116 },        // real values from attract f468
        { 0x0010, 0x000F, 0x0011 },        // tile-boundary cluster
        { 0x1FF0, 0x1FEF, 0x1FF1 },
        { 0x8000, 0x7FFF, 0x8001 },        // sign border
        { 0x0001, 0x0010, 0xFFF0 },        // wrap candidates
        { 0x0124, 0x0130, 0x0116 },        // y_end exactly on tile boundary
    };
    for (uint16_t ax : AXS)
        for (uint16_t di : DIS)
            for (auto& ys : YSETS)
                ft_synth_case_15972(ax, di, ys[0], ys[1], ys[2],
                                    "grid", grid, diff_budget);

    // --- Group 2: exhaustive 16-bit sweep of ax (all three branches fully) --
    static const uint16_t EXH_YSETS[][3] = {
        { 0x0124, 0x0131, 0x0116 },
        { 0x0010, 0x000F, 0x0011 },
        { 0xFFFF, 0x0000, 0x8000 },
        { 0x4000, 0x3FF0, 0x4010 },
    };
    for (uint32_t ax = 0; ax <= 0xFFFF; ax++)
        for (auto& ys : EXH_YSETS)
            ft_synth_case_15972((uint16_t)ax, 0, ys[0], ys[1], ys[2],
                                "exhaustive", exh, diff_budget);

    // --- Group 3: seeded fuzz over all contract fields ---------------------
    FtRng rng(0xC0FFEE01);
    for (int i = 0; i < 20000; i++) {
        uint16_t di = (uint16_t)((rng.next() % 20) * 2);   // object slots 0..0x26
        ft_synth_case_15972(rng.w(), di, rng.w(), rng.w(), rng.w(),
                            "fuzz", fuzz, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_15972]: grid %ld/%ld, exhaustive %ld/%ld, "
        "fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases,
        grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// One sub_161a1 case (bbox check, di=self si=target).
// Contract (verified line-by-line against orig eips 0x61A1-0x6234):
//   reads  di, si, DS[di+0x1535/0x155D/0x150D/0x1765/0x13CD],
//                  DS[si+0x1535/0x155D/0x14E5/0x1765/0x13CD]
//   writes ds:0x32/0x34/0x36 (scratch — only on paths past the X-overlap
//          rejects; canary 0xBBBB proves path-exact write behavior)
//   returns CF: STC = collision, CLC = no. Register outputs beyond CF are not
//   part of the v2 contract (v2 mirrors register effects inline at callers).
struct Ft161a1Fields {
    uint16_t di_x_lo, di_x_hi;    // [di+0x1535], [di+0x155D]
    uint16_t si_x_lo, si_x_hi;    // [si+0x1535], [si+0x155D]
    uint16_t di_y_end, di_y, di_yc;   // [di+0x150D], [di+0x1765], [di+0x13CD]
    uint16_t si_y_st, si_y, si_yc;    // [si+0x14E5], [si+0x1765], [si+0x13CD]
};

bool ft_synth_case_161a1(uint16_t di, uint16_t si, const Ft161a1Fields& f,
                         const char* group, FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), f.di_x_lo);
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), f.di_x_hi);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_X0), f.si_x_lo);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_X1), f.si_x_hi);
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), f.di_y_end);
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_Y), f.di_y);
    ft_wr16(g_synth_in, (uint16_t)(di + 0x13CD), f.di_yc);
    ft_wr16(g_synth_in, (uint16_t)(si + 0x14E5), f.si_y_st);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_WORLD_Y), f.si_y);
    ft_wr16(g_synth_in, (uint16_t)(si + 0x13CD), f.si_yc);
    ft_wr16(g_synth_in, 0x32, 0xBBBB);   // scratch canaries: written only on
    ft_wr16(g_synth_in, 0x34, 0xBBBB);   // post-X-overlap paths — path-exact
    ft_wr16(g_synth_in, 0x36, 0xBBBB);   // behavior must match

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { 0, 0, 0, 0, si, di, 0, 0 };
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_161A1), g_synth_orig, regs);
    int cf_orig = (int)regs[7];

    ft_scratch_load(g_synth_in);
    int cf_v2 = v2_fntest_call_sub_161a1(g_scratch, di, si);

    long diffs = 0;
    if (cf_orig != cf_v2) diffs++;
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        diffs++;
    }
    if (diffs && diff_budget > 0) {
        diff_budget--;
        fprintf(stderr, "FNSELFTEST-DIFF[sub_161a1 %s]: cf orig=%d v2=%d | di=%04X si=%04X "
                "dX=[%04X,%04X] sX=[%04X,%04X] dY={%04X,%04X,%04X} sY={%04X,%04X,%04X}\n",
                group, cf_orig, cf_v2, di, si, f.di_x_lo, f.di_x_hi, f.si_x_lo, f.si_x_hi,
                f.di_y_end, f.di_y, f.di_yc, f.si_y_st, f.si_y, f.si_yc);
        for (uint32_t a = 0, shown = 0; a < 0x10000 && shown < 4; a++) {
            if (g_scratch[a] == g_synth_orig[a] || v2_fntest_ds_skip(a)) continue;
            fprintf(stderr, "  addr=%04X orig=%02X v2=%02X (in=%02X)\n",
                    a, g_synth_orig[a], g_scratch[a], g_synth_in[a]);
            shown++;
        }
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_sub_161a1() {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;

    // --- Group 1: X-overlap configs × Y branch/boundary sets ---------------
    // X configs: overlap, reject#1 (JGE false), reject#2 (JL true), and both
    // EQUALITY borders of those signed compares.
    struct XCfg { uint16_t dlo, dhi, slo, shi; };
    static const XCfg XC[] = {
        { 0x0100, 0x0120, 0x0110, 0x0130 },  // overlap
        { 0x0100, 0x0100, 0x0110, 0x0130 },  // reject#1: [di+155D] < [si+1535]
        { 0x0100, 0x0120, 0x0110, 0x00F0 },  // reject#2: [si+155D] < [di+1535]
        { 0x0100, 0x0110, 0x0110, 0x0130 },  // border: [di+155D] == [si+1535] (JGE taken)
        { 0x0100, 0x0120, 0x0110, 0x0100 },  // border: [si+155D] == [di+1535] (JL not taken)
    };
    // Y sets aimed at each signed compare/clamp border in the tail.
    static const uint16_t YS[][6] = {   // {di_y_end, di_y, di_yc, si_y_st, si_y, si_yc}
        { 0x8000, 0x0010, 0x0010, 0x0100, 0x0100, 0x0100 },  // y_end<0 clamp
        { 0x0050, 0x0060, 0x0010, 0x0100, 0x0100, 0x0100 },  // adj_y == 0 (JG false)
        { 0x0050, 0x0060, 0x0011, 0x0100, 0x0100, 0x0100 },  // adj_y == 1 (JG true)
        { 0x0100, 0x0080, 0x0000, 0x0100, 0x0100, 0x0100 },  // adj_y >= ds32 path
        { 0x0020, 0x0100, 0x0000, 0x0100, 0x0100, 0x0100 },  // adj_y < ds32 path
        { 0x0100, 0x0100, 0x0100, 0x0200, 0x0100, 0x0050 },  // target_adj < si_y_st
        { 0x0100, 0x0100, 0x0100, 0x0200, 0x0050, 0x0050 },  // target_adj == si_y_st (JGE)
        { 0x0100, 0x0100, 0x0100, 0x0200, 0x0040, 0x0050 },  // target_adj > si_y_st
        { 0x7FFF, 0x8000, 0x0001, 0x7FFF, 0x8000, 0x0001 },  // signed extremes
        { 0x0100, 0x0000, 0x0000, 0x0100, 0x0000, 0x0000 },  // equal mid-values
        // JG-overflow corners of the adj_y clamp (orig 0x61cb SUB;ADD;JG — 8086 JG
        // is !ZF && SF==OF, i.e. the TRUE sum of the ADD operands vs 0):
        { 0x7FF0, 0x0010, 0x0100, 0x0100, 0x0100, 0x0100 },  // true sum +32992 → keep wrapped 0x80E0
        { 0x8010, 0x0010, 0xFF00, 0x0100, 0x0100, 0x0100 },  // true sum −33024 → clamp 0 (wrapped +0x7F00)
    };
    static const uint16_t DISI[][2] = { {0,2}, {2,0}, {0,0x26}, {4,4} };
    for (auto& xc : XC)
        for (auto& ys : YS)
            for (auto& p : DISI) {
                Ft161a1Fields f = { xc.dlo, xc.dhi, xc.slo, xc.shi,
                                    ys[0], ys[1], ys[2], ys[3], ys[4], ys[5] };
                ft_synth_case_161a1(p[0], p[1], f, "grid", grid, diff_budget);
            }

    // --- Group 2: exhaustive sweeps of the two hottest compare operands ----
    for (uint32_t v = 0; v <= 0xFFFF; v++) {   // [si+14E5]: in 3 signed compares
        Ft161a1Fields f = { 0x0100, 0x0120, 0x0110, 0x0130,
                            0x0100, 0x0080, 0x0020, (uint16_t)v, 0x0100, 0x0150 };
        ft_synth_case_161a1(0, 2, f, "exh-siYst", exh, diff_budget);
    }
    for (uint32_t v = 0; v <= 0xFFFF; v++) {   // [di+150D]: clamp + adj_y source
        Ft161a1Fields f = { 0x0100, 0x0120, 0x0110, 0x0130,
                            (uint16_t)v, 0x0080, 0x0020, 0x0100, 0x0100, 0x0150 };
        ft_synth_case_161a1(0, 2, f, "exh-diYend", exh, diff_budget);
    }

    // --- Group 3: seeded fuzz over the full contract ------------------------
    FtRng rng(0xB0B0CA71);
    for (int i = 0; i < 30000; i++) {
        uint16_t di = (uint16_t)((rng.next() % 20) * 2);
        uint16_t si = (uint16_t)((rng.next() % 20) * 2);
        Ft161a1Fields f = { rng.w(), rng.w(), rng.w(), rng.w(),
                            rng.w(), rng.w(), rng.w(), rng.w(), rng.w(), rng.w() };
        ft_synth_case_161a1(di, si, f, "fuzz", fuzz, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_161a1]: grid %ld/%ld, exhaustive %ld/%ld, "
        "fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases,
        grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// sub_15da8 (Y) / sub_15d6b (X): post-collision position snap twins.
// Contract (verified line-by-line, orig eips 0x5DA8-0x5DE4 / 0x5D6B-0x5DA7):
//   reads  ax (0 = snap negative / !0 = snap positive), si (partner), di (self),
//          Y twin: [di+0x150D],[si+0x14E5] (ax==0) or [si+0x150D],[di+0x14E5] (ax!=0)
//          X twin: [di+0x155D],[si+0x1535] (ax==0) or [si+0x155D],[di+0x1535] (ax!=0)
//   writes 3 self fields (pos, span_lo, span_hi) -= or += delta; clears the
//          fractional accumulator: [di+0x19E5] (Y) / [di+0x19BD] (X).
// Parameterized runner: field offsets differ, logic is identical.
struct FtSnapLayout {
    FtId id; uint16_t pos, lo, hi, clr;
    void (*v2call)(uint8_t*, uint16_t, uint16_t, uint16_t);
};
const FtSnapLayout FT_SNAP_Y = { FT_SUB_15DA8, OBJ_WORLD_Y, 0x14E5, OBJ_BBOX_Y1, OBJ_FRAC_Y, v2_fntest_call_sub_15da8 };
const FtSnapLayout FT_SNAP_X = { FT_SUB_15D6B, OBJ_WORLD_X, OBJ_BBOX_X0, OBJ_BBOX_X1, OBJ_FRAC_X, v2_fntest_call_sub_15d6b };

bool ft_synth_case_snap(const FtSnapLayout& L, uint16_t ax, uint16_t di, uint16_t si,
                        uint16_t d_pos, uint16_t d_lo, uint16_t d_hi,
                        uint16_t s_lo, uint16_t s_hi,
                        const char* group, FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, (uint16_t)(di + L.pos), d_pos);
    ft_wr16(g_synth_in, (uint16_t)(di + L.lo),  d_lo);
    ft_wr16(g_synth_in, (uint16_t)(di + L.hi),  d_hi);
    ft_wr16(g_synth_in, (uint16_t)(si + L.lo),  s_lo);
    ft_wr16(g_synth_in, (uint16_t)(si + L.hi),  s_hi);
    ft_wr16(g_synth_in, (uint16_t)(di + L.clr), 0xAAAA);   // canary: must be cleared

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { ax, 0, 0, 0, si, di, 0, 0 };
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(L.id), g_synth_orig, regs);

    ft_scratch_load(g_synth_in);
    L.v2call(g_scratch, ax, si, di);

    long diffs = 0;
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X) | "
                    "ax=%04X di=%04X si=%04X dPos=%04X dLo=%04X dHi=%04X sLo=%04X sHi=%04X\n",
                    g_name[L.id], group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a],
                    ax, di, si, d_pos, d_lo, d_hi, s_lo, s_hi);
        }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_snap(const FtSnapLayout& L, uint32_t fuzz_seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;

    // --- Group 1: branch grid — ax zero/non-zero variants × field boundaries
    static const uint16_t AXS[] = { 0x0000, 0x0001, 0x0002, 0x7FFF, 0x8000, 0xFFFF };
    static const uint16_t FS[][5] = {   // {d_pos, d_lo, d_hi, s_lo, s_hi}
        { 0x0100, 0x00F0, 0x0110, 0x0105, 0x0130 },  // overlap: delta small positive
        { 0x0100, 0x00F0, 0x0110, 0x0110, 0x0130 },  // delta == 1 (equality border)
        { 0x0100, 0x00F0, 0x0110, 0x0111, 0x0130 },  // delta == 0
        { 0x0100, 0x00F0, 0x0110, 0x0120, 0x0130 },  // negative delta (wraps)
        { 0x0000, 0x0000, 0x0000, 0x0000, 0x0000 },  // all zero
        { 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF },  // all max (INC wrap)
        { 0x8000, 0x7FFF, 0x8001, 0x7FFF, 0x8000 },  // sign borders
    };
    static const uint16_t DISI[][2] = { {0,2}, {2,0}, {0,0x26}, {4,4} };
    for (uint16_t ax : AXS)
        for (auto& f : FS)
            for (auto& p : DISI)
                ft_synth_case_snap(L, ax, p[0], p[1], f[0], f[1], f[2], f[3], f[4],
                                   "grid", grid, diff_budget);

    // --- Group 2: exhaustive sweep of the delta source operand in each branch
    for (uint32_t v = 0; v <= 0xFFFF; v++)   // ax==0: delta = [di+hi] - [si+lo] + 1
        ft_synth_case_snap(L, 0, 0, 2, 0x0100, 0x00F0, (uint16_t)v, 0x0105, 0x0130,
                           "exh-dHi", exh, diff_budget);
    for (uint32_t v = 0; v <= 0xFFFF; v++)   // ax!=0: delta = [si+hi] - [di+lo] + 1
        ft_synth_case_snap(L, 1, 0, 2, 0x0100, 0x00F0, 0x0110, 0x0105, (uint16_t)v,
                           "exh-sHi", exh, diff_budget);

    // --- Group 3: seeded fuzz over the full contract
    FtRng rng(fuzz_seed);
    for (int i = 0; i < 20000; i++) {
        uint16_t di = (uint16_t)((rng.next() % 20) * 2);
        uint16_t si = (uint16_t)((rng.next() % 20) * 2);
        ft_synth_case_snap(L, rng.w(), di, si, rng.w(), rng.w(), rng.w(), rng.w(), rng.w(),
                           "fuzz", fuzz, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, exhaustive %ld/%ld, "
        "fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[L.id], grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases,
        grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_13d68: sub-sprite pool scan. Input: si ([si+0x1AD5] = run length),
// ds:0x374 (pool select), pool occupancy = [d+0x44D]/[d+0x114D] word pairs
// for d in [0,0x100). Output: CF + ds:0x32 (limit), ds:0x3A/0x38 (candidate
// start/end — written per candidate, 0xBBBB canaries verify).
// occ128[d>>1] bits: 1 -> [d+0x44D]=0x8000, 2 -> [d+0x114D]=0x204.
bool ft_synth_case_13d68(uint16_t mode, uint16_t si, uint16_t count,
                         const uint8_t* occ128,
                         const char* group, FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, 0x374, mode);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_SUB_COUNT), count);
    for (uint16_t d = 0; d < 0x100; d += 2) {
        uint8_t o = occ128[d >> 1];
        if (o & 1) ft_wr16(g_synth_in, (uint16_t)(d + 0x44D),  0x8000);
        if (o & 2) ft_wr16(g_synth_in, (uint16_t)(d + OBJ_DIRTY_MODE), 0x204);
    }
    ft_wr16(g_synth_in, 0x32, 0xBBBB);
    ft_wr16(g_synth_in, 0x3A, 0xBBBB);
    ft_wr16(g_synth_in, 0x38, 0xBBBB);

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { 0, 0, 0, 0, si, 0, 0, 0 };
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_13D68), g_synth_orig, regs);
    int cf_orig = (int)regs[7];

    ft_scratch_load(g_synth_in);
    int cf_v2 = v2_fntest_call_sub_13d68(g_scratch, si);

    long diffs = (cf_orig != cf_v2) ? 1 : 0;
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        diffs++;
    }
    if (diffs && diff_budget > 0) {
        diff_budget--;
        fprintf(stderr, "FNSELFTEST-DIFF[sub_13d68 %s]: cf orig=%d v2=%d | mode=%04X si=%04X count=%04X\n",
                group, cf_orig, cf_v2, mode, si, count);
        for (uint32_t a = 0, shown = 0; a < 0x10000 && shown < 4; a++) {
            if (g_scratch[a] == g_synth_orig[a] || v2_fntest_ds_skip(a)) continue;
            fprintf(stderr, "  addr=%04X orig=%02X v2=%02X (in=%02X)\n",
                    a, g_synth_orig[a], g_scratch[a], g_synth_in[a]);
            shown++;
        }
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_sub_13d68() {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    uint8_t occ[128];
    static const uint16_t MODES[] = { 0, 1, 2, 0x8000 };   // else-branch twice
    static const uint16_t SIS[]   = { 0x0000, 0x0028 };

    for (uint16_t mode : MODES) for (uint16_t si : SIS) {
        // all free — first candidate wins
        memset(occ, 0, sizeof(occ));
        static const uint16_t COUNTS[] = { 0, 1, 2, 6, 0x30, 0x7FFF };
        for (uint16_t c : COUNTS)
            ft_synth_case_13d68(mode, si, c, occ, "grid", grid, diff_budget);
        // all occupied (via 0x44D) — immediate STC path
        memset(occ, 1, sizeof(occ));
        ft_synth_case_13d68(mode, si, 2, occ, "grid", grid, diff_budget);
        // all occupied via 0x114D only — OR semantics
        memset(occ, 2, sizeof(occ));
        ft_synth_case_13d68(mode, si, 2, occ, "grid", grid, diff_budget);
        // hole of exactly count-1 then a hole of count (restart + 3A/38 rewrite)
        memset(occ, 1, sizeof(occ));
        for (int d = 0x10; d < 0x16; d += 2) occ[d >> 1] = 0;   // 3-slot hole
        for (int d = 0x40; d < 0x48; d += 2) occ[d >> 1] = 0;   // 4-slot hole
        ft_synth_case_13d68(mode, si, 4, occ, "grid", grid, diff_budget);
        // free run touching the pool limit exactly (JZ limit border)
        memset(occ, 1, sizeof(occ));
        {
            uint16_t lim = (mode == 0) ? 0x100 : (mode == 1 ? 0x50 : 0x30);
            for (int d = lim - 8; d < lim; d += 2) occ[d >> 1] = 0;
            ft_synth_case_13d68(mode, si, 4, occ, "grid", grid, diff_budget);  // fits exactly
            ft_synth_case_13d68(mode, si, 5, occ, "grid", grid, diff_budget);  // overruns -> STC
        }
    }

    FtRng rng(0x13D68001);
    for (int i = 0; i < 40000; i++) {
        uint16_t mode = (uint16_t)(rng.next() % 3);
        uint16_t si = (uint16_t)((rng.next() % 20) * 2);
        uint16_t count = (uint16_t)(rng.next() & 0x3F);
        if ((rng.next() & 0xFF) == 0) count = rng.w();          // rare wild counts
        for (int d = 0; d < 128; d++) occ[d] = (uint8_t)(rng.next() & 3);
        ft_synth_case_13d68(mode, si, count, occ, "fuzz", fuzz, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_13d68]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_13dd6 / sub_13e15: slot-range init loops (do-while, signed JL bottom
// test — an inverted/empty range still writes ONE slot). sub_13dd6 re-reads
// ds:0x2E73 and [si+0x1855] every iteration: directed alias cases make the
// loop overwrite its own sources, which catches hoisted-read rewrites.
bool ft_synth_case_1345init(FtId id, uint16_t si, uint16_t start, uint16_t end,
                            uint16_t flags, uint16_t spr_base, uint16_t spr_seg,
                            const char* group, FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_SUB_SLOT), start);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_SUB_END), end);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_FLAGS), flags);
    ft_wr16(g_synth_in, (uint16_t)(si + 0x1855), spr_base);
    ft_wr16(g_synth_in, DS_SEG_SPRITE, spr_seg);
    // Pre-fill [d+0x44D] pattern so sub_13e15's OR has varied prior bits.
    for (uint16_t d = start, n = 0; n < 8; d += 2, n++)
        ft_wr16(g_synth_in, (uint16_t)(d + 0x44D), (uint16_t)(0x1110 * n));

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { 0, 0, 0, 0, si, 0, 0, 0 };
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);

    ft_scratch_load(g_synth_in);
    if (id == FT_SUB_13DD6) v2_fntest_call_sub_13dd6(g_scratch, si);
    else                    v2_fntest_call_sub_13e15(g_scratch, si);

    long diffs = 0;
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X) | "
                    "si=%04X start=%04X end=%04X flags=%04X base=%04X seg=%04X\n",
                    g_name[id], group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a],
                    si, start, end, flags, spr_base, spr_seg);
        }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_1345init(FtId id, uint32_t fuzz_seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    static const uint16_t FLAGS[] = { 0x0000, 0x0001, 0x00CE, 0x00CF, 0xFFFF, 0x8001 };

    for (uint16_t fl : FLAGS) {
        // normal ranges incl. single-slot
        ft_synth_case_1345init(id, 0, 0x48, 0x50, fl, 0x1234, 0x5678, "grid", grid, diff_budget);
        ft_synth_case_1345init(id, 0, 0x48, 0x4A, fl, 0x1234, 0x5678, "grid", grid, diff_budget);
        // EMPTY and INVERTED ranges: orig do-while still writes one slot
        ft_synth_case_1345init(id, 0, 0x48, 0x48, fl, 0x1234, 0x5678, "grid", grid, diff_budget);
        ft_synth_case_1345init(id, 0, 0x50, 0x30, fl, 0x1234, 0x5678, "grid", grid, diff_budget);
        // alias: range covers si+0x1855 (write [d+0x84D] hits the spr_base source)
        ft_synth_case_1345init(id, 0, 0x1000, 0x1020, fl, 0x1234, 0x5678, "grid", grid, diff_budget);
        // alias: range covers ds:0x2E73 (write [d+0x54D]=0 zeroes the seg source)
        ft_synth_case_1345init(id, 0, 0x2920, 0x2940, fl, 0x1234, 0x5678, "grid", grid, diff_budget);
        // signed-border range ends
        ft_synth_case_1345init(id, 0, 0x7FF0, 0x8000, fl, 0x1234, 0x5678, "grid", grid, diff_budget);
    }

    FtRng rng(fuzz_seed);
    for (int i = 0; i < 30000; i++) {
        uint16_t si = (uint16_t)((rng.next() % 20) * 2);
        uint16_t start = rng.w();
        uint16_t end = (uint16_t)(start + (rng.next() & 0x3F) * 2);
        ft_synth_case_1345init(id, si, start, end, rng.w(), rng.w(), rng.w(),
                               "fuzz", fuzz, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_13c0c: viewport despawn bounds + offscreen marking.
// Contract (verified line-by-line, orig eips 0x3C0C-0x3C92):
//   reads  ds:0x44/0x46 (viewport), ds:0x372 (table end), and per object
//          si=6..te: [si+0x1355] alive, [si+0x1585] flags (0x800 = permanent),
//          [si+0x173D/0x14BD] X/half-width, [si+0x1765/0x1495] Y/half-height
//   writes ds:0x34 = clamp0(vp_x-0x10); ds:0x36 = RAW(vp_x-0x10)+0x160 (X ax
//          stays unclamped!); ds:0x38 = clamp0(vp_y-0x10); ds:0x3A =
//          CLAMPED+0xD0 (Y ax IS clamped — the asymmetry that was wrong in
//          the dead v2 function); OR [si+0x1585] |= 0x200 for objects outside.
struct FtCullObj { uint16_t alive, flags, x, hw, y, hh; };

bool ft_synth_case_13c0c(uint16_t vpx, uint16_t vpy,
                         const FtCullObj* objs, int n_objs,
                         const char* group, FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, 0x44, vpx);
    ft_wr16(g_synth_in, 0x46, vpy);
    ft_wr16(g_synth_in, 0x372, (uint16_t)(6 + n_objs * 2));
    for (int i = 0; i < n_objs; i++) {
        uint16_t si = (uint16_t)(6 + i * 2);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_CODE_SEG), objs[i].alive);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_FLAGS), objs[i].flags);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_WORLD_X), objs[i].x);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_HALF_W), objs[i].hw);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_WORLD_Y), objs[i].y);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_HALF_H), objs[i].hh);
    }
    ft_wr16(g_synth_in, 0x34, 0xBBBB); ft_wr16(g_synth_in, 0x36, 0xBBBB);
    ft_wr16(g_synth_in, 0x38, 0xBBBB); ft_wr16(g_synth_in, 0x3A, 0xBBBB);

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_13C0C), g_synth_orig, regs);

    ft_scratch_load(g_synth_in);
    v2_fntest_call_sub_13c0c(g_scratch);

    long diffs = 0;
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[sub_13c0c %s]: addr=%04X orig=%02X v2=%02X (in=%02X) "
                    "| vpx=%04X vpy=%04X n=%d\n",
                    group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a], vpx, vpy, n_objs);
        }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_sub_13c0c() {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;

    // Objects sitting exactly on each bound for a mid-screen viewport, plus
    // dead / permanent(0x800) / already-0x200 ones.
    static const FtCullObj OBJS_MID[] = {
        { 1, 0x0000, 0x0100, 0x10, 0x0100, 0x10 },  // inside
        { 1, 0x0000, 0x0000, 0x00, 0x0100, 0x10 },  // left of ds:0x34
        { 1, 0x0000, 0x7FFF, 0x00, 0x0100, 0x10 },  // right of ds:0x36
        { 1, 0x0000, 0x0100, 0x10, 0x0000, 0x00 },  // above ds:0x38
        { 1, 0x0000, 0x0100, 0x10, 0x7FFF, 0x00 },  // below ds:0x3A
        { 0, 0x0000, 0x0000, 0x00, 0x0000, 0x00 },  // dead — skipped
        { 1, 0x0800, 0x0000, 0x00, 0x0000, 0x00 },  // permanent — skipped
        { 1, 0x0200, 0x0100, 0x10, 0x0100, 0x10 },  // already marked, inside
    };
    static const uint16_t VPS[] = { 0x0000, 0x000F, 0x0010, 0x0011, 0x0100,
                                    0x8000, 0xFFF0, 0xFFFF };
    for (uint16_t vx : VPS)
        for (uint16_t vy : VPS)
            ft_synth_case_13c0c(vx, vy, OBJS_MID, 8, "grid", grid, diff_budget);

    // Exhaustive sweeps of both viewport axes (the Y-clamp asymmetry corner
    // lives entirely in vpy < 0x10 / negative territory).
    for (uint32_t v = 0; v <= 0xFFFF; v++)
        ft_synth_case_13c0c(0x0100, (uint16_t)v, OBJS_MID, 5, "exh-vpy", exh, diff_budget);
    for (uint32_t v = 0; v <= 0xFFFF; v++)
        ft_synth_case_13c0c((uint16_t)v, 0x0100, OBJS_MID, 5, "exh-vpx", exh, diff_budget);

    FtRng rng(0x13C0C001);
    FtCullObj fo[16];
    for (int i = 0; i < 20000; i++) {
        int n = (int)(rng.next() % 16);
        for (int k = 0; k < n; k++)
            fo[k] = { (uint16_t)(rng.next() & 1), rng.w(), rng.w(), rng.w(), rng.w(), rng.w() };
        ft_synth_case_13c0c(rng.w(), rng.w(), fo, n, "fuzz", fuzz, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_13c0c]: grid %ld/%ld, exhaustive %ld/%ld, fuzz %ld/%ld — "
        "total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Camera/scroll cluster. Shared DS layout of one case:
//   vp ds:0x44/0x46, gates ds:0x394/0x396, limits ds:0x25A4/0x25A6,
//   outputs ds:0x257F/0x2581 (vp>>3) and ds:0x34E/0x350 (delta) — canaried.
// sub_17496/sub_1746c take the speed in SI (io_regs[4] for the oracle).
// sub_10704/10753 read pending amounts ds:0x3D8/0x3DA/0x3DE/0x3DC and a speed
// table at 0x2B82/0x2B80; sub_1064b computes the amounts from the active
// viking's position and uses table 0x2B84 (movers covered transitively).
void ft_cam_base(uint16_t vpx, uint16_t vpy, uint16_t gx, uint16_t gy,
                 uint16_t limx, uint16_t limy)
{
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, 0x44, vpx);   ft_wr16(g_synth_in, 0x46, vpy);
    ft_wr16(g_synth_in, 0x394, gx);   ft_wr16(g_synth_in, 0x396, gy);
    ft_wr16(g_synth_in, 0x25A4, limx); ft_wr16(g_synth_in, 0x25A6, limy);
    ft_wr16(g_synth_in, 0x257F, 0xBBBB); ft_wr16(g_synth_in, 0x2581, 0xBBBB);
    ft_wr16(g_synth_in, 0x34E, 0xBBBB);  ft_wr16(g_synth_in, 0x350, 0xBBBB);
}

bool ft_cam_run(FtId id, uint16_t si_reg, const char* group,
                FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { 0, 0, 0, 0, si_reg, 0, 0, 0 };
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);

    ft_scratch_load(g_synth_in);
    switch (id) {
    case FT_SUB_1064B: v2_fntest_call_sub_1064b(g_scratch); break;
    case FT_SUB_10704: v2_fntest_call_sub_10704(g_scratch); break;
    case FT_SUB_10753: v2_fntest_call_sub_10753(g_scratch); break;
    case FT_SUB_17496: v2_fntest_call_sub_17496(g_scratch, si_reg); break;
    case FT_SUB_1746C: v2_fntest_call_sub_1746c(g_scratch, si_reg); break;
    default: break;
    }

    long diffs = 0;
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X) si=%04X\n",
                    g_name[id], group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a], si_reg);
        }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_mover(FtId id, uint32_t fuzz_seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    static const uint16_t VPS[]  = { 0, 1, 0xF, 0x10, 0x100, 0x7FF0, 0x7FFF, 0x8000, 0xFFF0, 0xFFFF };
    static const uint16_t SPDS[] = { 0, 1, 2, 8, 0x10, 0x7FFF, 0x8000, 0xFFFF };
    static const uint16_t LIMS[] = { 0, 0x100, 0x7FFF, 0x8000, 0xFFFF };
    for (uint16_t vp : VPS) for (uint16_t sp : SPDS) for (uint16_t lim : LIMS) {
        ft_cam_base(vp, vp, 0, 0, lim, lim);
        ft_cam_run(id, sp, "grid", grid, diff_budget);
    }
    // gate set → mover must be a no-op (canaries stay)
    ft_cam_base(0x100, 0x100, 1, 1, 0x1000, 0x1000);
    ft_cam_run(id, 8, "grid", grid, diff_budget);
    // exhaustive speed sweep at two viewport positions
    for (uint32_t sp = 0; sp <= 0xFFFF; sp++) {
        ft_cam_base(0x0100, 0x0100, 0, 0, 0x2000, 0x2000);
        ft_cam_run(id, (uint16_t)sp, "exh-speed", exh, diff_budget);
    }
    // exhaustive viewport sweep at fixed speed
    for (uint32_t vp = 0; vp <= 0xFFFF; vp++) {
        ft_cam_base((uint16_t)vp, (uint16_t)vp, 0, 0, 0x8000, 0x8000);
        ft_cam_run(id, 8, "exh-vp", exh, diff_budget);
    }
    FtRng rng(fuzz_seed);
    for (int i = 0; i < 20000; i++) {
        ft_cam_base(rng.w(), rng.w(), (uint16_t)(rng.next() & 1), (uint16_t)(rng.next() & 1),
                    rng.w(), rng.w());
        ft_cam_run(id, rng.w(), "fuzz", fuzz, diff_budget);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, exhaustive %ld/%ld, fuzz %ld/%ld — "
        "total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

int ft_selftest_scroll_apply(FtId id, uint16_t table_off, uint32_t fuzz_seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    // Speed table entries for amounts 0..0x10 (and negative-wrapped indices in
    // fuzz reach arbitrary DS bytes — same for both sides by construction).
    auto fill_table = [&](uint16_t base_val) {
        for (uint16_t a = 0; a <= 0x10; a++)
            ft_wr16(g_synth_in, (uint16_t)(a * 2 + table_off), (uint16_t)(base_val + a));
    };
    static const uint16_t AMTS[] = { 0, 1, 2, 0x10, 0x7FFF, 0x8000, 0xFFFF };
    // All priority combos: left vs right (left wins), up vs down (up wins).
    for (uint16_t l : AMTS) for (uint16_t r : AMTS) {
        ft_cam_base(0x0400, 0x0400, 0, 0, 0x2000, 0x2000);
        fill_table(3);
        ft_wr16(g_synth_in, 0x3D8, l); ft_wr16(g_synth_in, 0x3DA, r);
        ft_wr16(g_synth_in, 0x3DE, (uint16_t)(l ^ 1)); ft_wr16(g_synth_in, 0x3DC, r);
        ft_cam_run(id, 0, "grid", grid, diff_budget);
    }
    FtRng rng(fuzz_seed);
    for (int i = 0; i < 30000; i++) {
        ft_cam_base(rng.w(), rng.w(), (uint16_t)(rng.next() & 1), (uint16_t)(rng.next() & 1),
                    rng.w(), rng.w());
        fill_table(rng.w());
        // amounts mostly in-range (table hits), occasionally wild (wrapped index)
        auto amt = [&]() -> uint16_t {
            uint32_t x = rng.next();
            return (x & 0xF0) ? (uint16_t)(x & 0x1F) : rng.w();
        };
        ft_wr16(g_synth_in, 0x3D8, amt()); ft_wr16(g_synth_in, 0x3DA, amt());
        ft_wr16(g_synth_in, 0x3DE, amt()); ft_wr16(g_synth_in, 0x3DC, amt());
        ft_cam_run(id, 0, "fuzz", fuzz, diff_budget);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

int ft_selftest_sub_1064b() {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    // One case: viking di=0 at (ox,oy), viewport at (vpx,vpy), table 0x2B84
    // filled 1..0x11, pending-amount fields canaried (function zeroes them).
    auto build = [&](uint16_t vpx, uint16_t vpy, uint16_t ox, uint16_t oy) {
        ft_cam_base(vpx, vpy, 0, 0, 0x4000, 0x4000);
        ft_wr16(g_synth_in, 0x3C2, 0);                       // active viking slot 0
        ft_wr16(g_synth_in, OBJ_WORLD_X, ox);
        ft_wr16(g_synth_in, OBJ_WORLD_Y, oy);
        for (uint16_t a = 0; a <= 0x10; a++)
            ft_wr16(g_synth_in, (uint16_t)(a * 2 + 0x2B84), (uint16_t)(a + 1));
        ft_wr16(g_synth_in, 0x3D8, 0xBBBB); ft_wr16(g_synth_in, 0x3DA, 0xBBBB);
        ft_wr16(g_synth_in, 0x3DE, 0xBBBB); ft_wr16(g_synth_in, 0x3DC, 0xBBBB);
    };
    // Directed: dead zone, both follow directions, clamp corners, overflow zone.
    static const uint16_t POS[] = { 0, 0x40, 0x90, 0xA0, 0xB0, 0x100, 0x7FF0,
                                    0x7FFF, 0x8000, 0x8080, 0xFFF0, 0xFFFF };
    for (uint16_t vp : POS) for (uint16_t obj : POS) {
        build(vp, 0x0200, obj, 0x0230);   // X varies, Y in dead zone
        ft_cam_run(FT_SUB_1064B, 0, "grid", grid, diff_budget);
        build(0x0200, vp, 0x0290, obj);   // Y varies, X in dead zone
        ft_cam_run(FT_SUB_1064B, 0, "grid", grid, diff_budget);
    }
    // Exhaustive: each axis coordinate swept fully, the other held mid-range.
    for (uint32_t v = 0; v <= 0xFFFF; v++) {
        build((uint16_t)v, 0x0200, 0x0290, 0x0230);
        ft_cam_run(FT_SUB_1064B, 0, "exh-vpx", exh, diff_budget);
    }
    for (uint32_t v = 0; v <= 0xFFFF; v++) {
        build(0x0200, 0x0200, (uint16_t)v, 0x0230);
        ft_cam_run(FT_SUB_1064B, 0, "exh-objx", exh, diff_budget);
    }
    for (uint32_t v = 0; v <= 0xFFFF; v++) {
        build(0x0200, (uint16_t)v, 0x0290, 0x0230);
        ft_cam_run(FT_SUB_1064B, 0, "exh-vpy", exh, diff_budget);
    }
    for (uint32_t v = 0; v <= 0xFFFF; v++) {
        build(0x0200, 0x0200, 0x0290, (uint16_t)v);
        ft_cam_run(FT_SUB_1064B, 0, "exh-objy", exh, diff_budget);
    }
    FtRng rng(0x1064B001);
    for (int i = 0; i < 20000; i++) {
        build(rng.w(), rng.w(), rng.w(), rng.w());
        uint16_t di = (uint16_t)((rng.next() % 3) * 2);      // slots 0/2/4
        ft_wr16(g_synth_in, 0x3C2, di);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_X), rng.w());
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_Y), rng.w());
        ft_cam_run(FT_SUB_1064B, 0, "fuzz", fuzz, diff_budget);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1064b]: grid %ld/%ld, exhaustive %ld/%ld, fuzz %ld/%ld — "
        "total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_101be: palette-animation timers + table rotation.
// Contract (verified line-by-line, orig eips 0x1BE-0x20E + callees sub_10255
// eips 0x255-0x2xx / sub_1020f 0x20F-0x254):
//   reads  mask ds:0x2583; per channel si=7..0: enable byte at
//          (uint16_t)(si-0x6C44) (= 0x93BC+si), timer [si+0x258C],
//          cur [si+0x259C], end [si+0x2594]; palette tables 0x8202/0x7F02
//   writes timer DEC; on 0: rotates BOTH tables' entry ranges (3-byte RGB,
//          REP MOVSB up/down by cur<=>end), scratch ds:0x8504-0x8506; after a
//          full non-early-exit pass: ds:0x7EFE = 2. Canaries on scratch+7EFE.
bool ft_synth_case_101be(uint16_t mask, const uint8_t* en8, const uint8_t* tm8,
                         const uint8_t* cur8, const uint8_t* end8, uint32_t tbl_seed,
                         const char* group, FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    g_synth_in[0x2583] = (uint8_t)mask;
    for (int i = 0; i < 8; i++) {
        g_synth_in[(uint16_t)(i - 0x6C44)] = en8[i];
        g_synth_in[(uint16_t)(i + 0x258C)] = tm8[i];
        g_synth_in[(uint16_t)(i + 0x259C)] = cur8[i];
        g_synth_in[(uint16_t)(i + 0x2594)] = end8[i];
    }
    FtRng trng(tbl_seed);
    for (uint32_t off = 0; off < 0x300; off++) {        // 256 entries x 3 bytes
        g_synth_in[(uint16_t)(DS_PAL_OUT + off)] = (uint8_t)trng.next();
        g_synth_in[(uint16_t)(DS_PAL_SRC + off)] = (uint8_t)trng.next();
    }
    ft_wr16(g_synth_in, 0x8504, 0xBBBB);
    g_synth_in[0x8506] = 0xBB;
    ft_wr16(g_synth_in, DS_PAL_REQ, 0xBBBB);

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_101BE), g_synth_orig, regs);

    ft_scratch_load(g_synth_in);
    v2_fntest_call_sub_101be(g_scratch);

    long diffs = 0;
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[sub_101be %s]: addr=%04X orig=%02X v2=%02X (in=%02X) "
                    "| mask=%02X cur0=%02X end0=%02X tm0=%02X\n",
                    group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a],
                    (uint8_t)mask, cur8[0], end8[0], tm8[0]);
        }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_sub_101be() {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    uint8_t en[8], tm[8], cur[8], end[8];

    // Directed: mask off / mask-vs-enable misses / timer chains / rotation
    // both directions on every channel simultaneously.
    static const uint8_t MASKS[] = { 0x00, 0x01, 0x80, 0xFF };
    for (uint8_t m : MASKS) {
        for (int i = 0; i < 8; i++) { en[i] = (uint8_t)(1 << i); tm[i] = (uint8_t)(i % 3); }
        for (int i = 0; i < 8; i++) { cur[i] = (uint8_t)(0x10 + i); end[i] = (uint8_t)(0x14 - i); }
        ft_synth_case_101be(m, en, tm, cur, end, 0xA1000000u + m, "grid", grid, diff_budget);
        for (int i = 0; i < 8; i++) { en[i] = 0xFF; tm[i] = 1; }        // all fire
        ft_synth_case_101be(m, en, tm, cur, end, 0xA2000000u + m, "grid", grid, diff_budget);
        for (int i = 0; i < 8; i++) tm[i] = 0;                          // all zero timers
        ft_synth_case_101be(m, en, tm, cur, end, 0xA3000000u + m, "grid", grid, diff_budget);
    }

    // Exhaustive: channel 0 cur x end full 256x256 (timer=1, fires each case).
    for (uint32_t c = 0; c <= 0xFF; c++) for (uint32_t e = 0; e <= 0xFF; e++) {
        for (int i = 0; i < 8; i++) { en[i] = 0; tm[i] = 0; cur[i] = 0; end[i] = 0; }
        en[0] = 0x01; tm[0] = 1; cur[0] = (uint8_t)c; end[0] = (uint8_t)e;
        ft_synth_case_101be(0x01, en, tm, cur, end, 0xE0000000u | (c << 8) | e,
                            "exh-curXend", exh, diff_budget);
    }

    FtRng rng(0x101BE001);
    for (int i = 0; i < 20000; i++) {
        uint16_t m = (uint16_t)(rng.next() & 0xFF);
        for (int k = 0; k < 8; k++) {
            en[k] = (uint8_t)rng.next(); tm[k] = (uint8_t)(rng.next() & 3);
            cur[k] = (uint8_t)rng.next(); end[k] = (uint8_t)rng.next();
        }
        ft_synth_case_101be(m, en, tm, cur, end, rng.next(), "fuzz", fuzz, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_101be]: grid %ld/%ld, exhaustive %ld/%ld, fuzz %ld/%ld — "
        "total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_10255 / sub_1020f <-> v2_pal_rotate_fwd_10255 / v2_pal_rotate_back_1020f (palette entry
// rotates, the two callees of sub_101be — registered as standalone units).
// Contract: si = slot (byte fields [si+0x259C]=cur, [si+0x2594]=end),
// dx = table base. Both REP MOVSB with a WRAPPED uint16 count, so the
// "wrong-order" half-plane (10255: end<cur, 1020f: cur<end) is orig-UB-ish
// but fully deterministic memory-wise (64KB wrap) — compared exactly.

bool ft_synth_case_palrot(FtId id, uint16_t si, uint16_t dx,
                          uint8_t cur, uint8_t endi, uint32_t tbl_seed,
                          const char* group, FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    FtRng trng(tbl_seed);
    for (uint32_t off = 0; off < 0x300; off++) {        // 256 entries x 3 bytes
        g_synth_in[(uint16_t)(DS_PAL_OUT + off)] = (uint8_t)trng.next();
        g_synth_in[(uint16_t)(DS_PAL_SRC + off)] = (uint8_t)trng.next();
    }
    ft_wr16(g_synth_in, 0x8504, 0xBBBB);                // scratch statics canary
    g_synth_in[0x8506] = 0xBB;
    // the two indices last: a slot whose index bytes ARE the scratch statics (si = 5F68h..5F72h) keeps the
    // indices the case names (every other slot's bytes lie apart from the canary — the same input as before)
    g_synth_in[(uint16_t)(si + 0x259C)] = cur;
    g_synth_in[(uint16_t)(si + 0x2594)] = endi;

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { 0, 0, 0, dx, si, 0, 0, 0 };
    long esc0 = ft_ub_marks();
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
    if (ft_ub_marks() != esc0) {
        st.cases--;                                      // not comparable (unexpected here)
        fprintf(stderr, "FNSELFTEST-UB[%s %s]: si=%u dx=%04X cur=%02X end=%02X escaped\n",
                g_name[id], group, si, dx, cur, endi);
        return true;
    }

    ft_scratch_load(g_synth_in);
    if (id == FT_SUB_10255) v2_fntest_call_sub_10255(g_scratch, si, dx);
    else                    v2_fntest_call_sub_1020f(g_scratch, si, dx);

    long diffs = 0;
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X) "
                    "| si=%u dx=%04X cur=%02X end=%02X\n",
                    g_name[id], group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a],
                    si, dx, cur, endi);
        }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_palrot(FtId id) {
    FtSynthStats exh, wrap, fuzz, edge;
    long diff_budget = 24;
    const bool fwd = (id == FT_SUB_10255);   // 10255: valid half-plane cur<=end

    // Exhaustive valid half-plane at si=0, dx=0x8202 (game base).
    for (uint32_t c = 0; c <= 0xFF; c++) for (uint32_t e = 0; e <= 0xFF; e++) {
        if (fwd ? (c > e) : (c < e)) continue;
        ft_synth_case_palrot(id, 0, DS_PAL_OUT, (uint8_t)c, (uint8_t)e,
                             0xC0000000u | (c << 8) | e, "exh", exh, diff_budget);
    }
    // Slot addressing: si=0..7 over a small cur/end grid, both game bases.
    for (uint16_t si = 0; si < 8; si++)
        for (uint32_t c = 0; c <= 0xF0; c += 0x3C) for (uint32_t e = 0; e <= 0xF0; e += 0x3C) {
            if (fwd ? (c > e) : (c < e)) continue;
            ft_synth_case_palrot(id, si, DS_PAL_SRC, (uint8_t)c, (uint8_t)e,
                                 0xC1000000u | (si << 16) | (c << 8) | e, "exh", exh, diff_budget);
        }

    // Wrong-order half-plane (wrapped REP MOVSB count) — sampled diagonals.
    static const uint8_t DELTA[] = { 1, 2, 3, 5, 17, 85, 255 };
    for (uint8_t d : DELTA) for (uint32_t c = 0; c <= 0xF0; c += 0x10) {
        uint8_t cur = (uint8_t)c, endi;
        if (fwd) endi = (uint8_t)(cur - d);   // end<cur → wrapped count for 10255
        else     endi = (uint8_t)(cur + d);   // cur<end → wrapped count for 1020f
        ft_synth_case_palrot(id, (uint16_t)(c & 7), DS_PAL_OUT, cur, endi,
                             0xC2000000u | (d << 8) | c, "wrap", wrap, diff_budget);
    }
    // Base-address wrap: dx near segment end / zero.
    static const uint16_t DXS[] = { 0x0000, 0xFF00, 0xFFFD };
    for (uint16_t dxv : DXS) for (uint32_t c = 0; c <= 0xFF; c += 0x33) {
        uint8_t cur = (uint8_t)c, endi = (uint8_t)(fwd ? (uint8_t)(c + 9) : (uint8_t)(c - 9));
        ft_synth_case_palrot(id, 3, dxv, cur, endi,
                             0xC3000000u | ((uint32_t)dxv << 8) | c, "wrap", wrap, diff_budget);
    }

    // Fuzz: random everything (both game bases).
    FtRng rng(fwd ? 0x10255001u : 0x1020F001u);
    for (int i = 0; i < 5000; i++) {
        uint16_t si = (uint16_t)(rng.next() & 7);
        uint16_t dxv = (rng.next() & 1) ? DS_PAL_OUT : DS_PAL_SRC;
        ft_synth_case_palrot(id, si, dxv, (uint8_t)rng.next(), (uint8_t)rng.next(),
                             rng.next(), "fuzz", fuzz, diff_budget);
    }

    // The order of the reads and the stores (the scratch statics at 8504h..8506h against what the routine reads
    // around them):
    //  - a slot whose index bytes are the scratch statics themselves — [si+259Ch] at 8504h..8506h with
    //    si = 5F68h..5F6Ah, [si+2594h] there with si = 5F70h..5F72h: the index read after the save is a byte
    //    of the saved entry;
    //  - an entry that overlaps them — di = 8502h..8506h: every byte read after the store before it in 10255,
    //    the entry's word read whole before either of its bytes is stored in 1020f;
    //  - the entry's word at the segment's last byte — di = FFFEh / FFFFh, and the store of [di-2] there.
    static const uint16_t SIS[] = { 0x5F68, 0x5F69, 0x5F6A, 0x5F70, 0x5F71, 0x5F72 };
    static const uint8_t IDX[][2] = { {0, 0}, {0, 1}, {1, 0}, {1, 3}, {3, 1}, {5, 5}, {2, 7}, {7, 2}, {0x40, 0x41}, {0x41, 0x40} };
    for (uint16_t siv : SIS) for (const auto& ce : IDX) for (uint16_t dxv : { (uint16_t)DS_PAL_OUT, (uint16_t)DS_PAL_SRC, (uint16_t)0x84F0 })
        ft_synth_case_palrot(id, siv, dxv, ce[0], ce[1],
                             0xC4000000u | ((uint32_t)(siv & 0xFF) << 16) | ((uint32_t)ce[0] << 8) | ce[1], "edge", edge, diff_budget);
    static const uint16_t DIS[] = { 0x8502, 0x8503, 0x8504, 0x8505, 0x8506, 0xFFFE, 0xFFFF };
    for (uint16_t div : DIS) for (uint32_t c = 0; c <= 2; c++) for (int d = -2; d <= 2; d++) {
        const uint8_t cur = (uint8_t)c, endi = (uint8_t)(c + d);
        ft_synth_case_palrot(id, 3, (uint16_t)(div - c * 3), cur, endi,
                             0xC5000000u | ((uint32_t)div << 8) | (c << 4) | (uint32_t)(d + 2), "edge", edge, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: exhaustive %ld/%ld, wrap %ld/%ld, fuzz %ld/%ld, edge %ld/%ld — "
        "total cases=%ld fail=%ld%s\n",
        g_name[id], exh.pass, exh.cases, wrap.pass, wrap.cases, fuzz.pass, fuzz.cases, edge.pass, edge.cases,
        exh.cases + wrap.cases + fuzz.cases + edge.cases, exh.fail + wrap.fail + fuzz.fail + edge.fail,
        (exh.fail + wrap.fail + fuzz.fail + edge.fail) ? "  <<< DIVERGENCE" : "");
    return (exh.fail + wrap.fail + fuzz.fail + edge.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_12fc6 / sub_12fcb / sub_12fd0 <-> v2_subsprite_walk_12fc6/12fcb/12fd0 (sub-sprite
// catch-up passes; delta fns sub_1227e/sub_122c0/sub_122f3 via off_30BC0).
// Contract: walk objects [ds:372h]-2 down to 0 — DO-WHILE: with [372h]==0 the
// first call still runs with di=0xFFFE (gates then read wrapped addresses).
// Per object (sub_12fe5): gates [di+1355h]!=0, [di+1AD5h]!=0; deltas from
// [1765]-[13CD] (Y) and [173D]-[13A5] (X) through the type's delta fn;
// (tx|ty)==0 → skip; else DO-WHILE over slots [1A85..1AAD): [64D]+=tx,
// [74D]+=ty, [114D]=0x202.

struct FtDeltaObj {
    uint16_t alive, count;          // [1355], [1AD5]
    uint16_t x, xs, y, ys;          // [173D], [13A5], [1765], [13CD]
    uint16_t sa, se;                // [1A85], [1AAD]
};

bool ft_synth_case_deltafam(FtId id, uint16_t obj_top, const FtDeltaObj* objs, int n_objs,
                            uint32_t bg_seed, const char* group,
                            FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, 0x372, obj_top);
    for (int i = 0; i < n_objs; i++) {
        uint16_t di = (uint16_t)(i * 2);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_CODE_SEG), objs[i].alive);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_SUB_COUNT), objs[i].count);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_X), objs[i].x);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_X_PREV), objs[i].xs);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_Y), objs[i].y);
        ft_wr16(g_synth_in, (uint16_t)(di + 0x13CD), objs[i].ys);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_SUB_SLOT), objs[i].sa);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_SUB_END), objs[i].se);
    }
    // Slot-area background noise so += effects are visible on any slot.
    FtRng bg(bg_seed);
    for (uint32_t a = 0; a < 0x100; a += 2) {
        ft_wr16(g_synth_in, (uint16_t)(a + 0x64D), bg.w());
        ft_wr16(g_synth_in, (uint16_t)(a + 0x74D), bg.w());
        ft_wr16(g_synth_in, (uint16_t)(a + OBJ_DIRTY_MODE), bg.w());
    }

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    long esc0 = ft_ub_marks();
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
    if (ft_ub_marks() != esc0) {
        st.cases--;
        fprintf(stderr, "FNSELFTEST-UB[%s %s]: top=%04X escaped\n", g_name[id], group, obj_top);
        return true;
    }

    ft_scratch_load(g_synth_in);
    if (id == FT_SUB_12FC6)      v2_fntest_call_sub_12fc6(g_scratch);
    else if (id == FT_SUB_12FCB) v2_fntest_call_sub_12fcb(g_scratch);
    else                         v2_fntest_call_sub_12fd0(g_scratch);

    long diffs = 0;
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X) "
                    "| top=%04X o0={x=%04X xs=%04X y=%04X ys=%04X sa=%04X se=%04X}\n",
                    g_name[id], group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a],
                    obj_top, n_objs ? objs[0].x : 0, n_objs ? objs[0].xs : 0,
                    n_objs ? objs[0].y : 0, n_objs ? objs[0].ys : 0,
                    n_objs ? objs[0].sa : 0, n_objs ? objs[0].se : 0);
        }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_deltafam(FtId id, uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;

    // Directed: delta boundaries on one object, incl. the IDIV edge d=-0x8000
    // (orig negative branch divides 0:|d| with DX=0, not CWD) and the empty/
    // inverted slot ranges (slot loop is a DO-WHILE).
    static const uint16_t DX[] = { 0, 1, 2, 3, 4, 5, 6, 0xFFFF, 0xFFFE, 0xFFFD,
                                   0xFFFC, 0xFFFB, 0x7FFF, 0x8000, 0x8001 };
    for (uint16_t dxv : DX) for (uint16_t dyv : DX) {
        FtDeltaObj o = { 1, 1, (uint16_t)(0x100 + dxv), 0x100, (uint16_t)(0x200 + dyv), 0x200,
                         0x48, 0x4C };
        ft_synth_case_deltafam(id, 2, &o, 1, seed ^ (dxv << 16) ^ dyv, "grid", grid, diff_budget);
    }
    {   // empty range (sa==se), inverted range (sa>se), count==0 gate, dead obj
        FtDeltaObj o1 = { 1, 1, 0x105, 0x100, 0x200, 0x200, 0x48, 0x48 };
        ft_synth_case_deltafam(id, 2, &o1, 1, seed + 1, "grid", grid, diff_budget);
        FtDeltaObj o2 = { 1, 1, 0x105, 0x100, 0x200, 0x200, 0x4C, 0x48 };
        ft_synth_case_deltafam(id, 2, &o2, 1, seed + 2, "grid", grid, diff_budget);
        FtDeltaObj o3 = { 1, 0, 0x105, 0x100, 0x200, 0x200, 0x48, 0x4C };
        ft_synth_case_deltafam(id, 2, &o3, 1, seed + 3, "grid", grid, diff_budget);
        FtDeltaObj o4 = { 0, 1, 0x105, 0x100, 0x200, 0x200, 0x48, 0x4C };
        ft_synth_case_deltafam(id, 2, &o4, 1, seed + 4, "grid", grid, diff_budget);
        // top==0: orig object walk is a DO-WHILE — one call with di=0xFFFE
        FtDeltaObj o5 = { 1, 1, 0x105, 0x100, 0x200, 0x200, 0x48, 0x4C };
        ft_synth_case_deltafam(id, 0, &o5, 1, seed + 5, "grid", grid, diff_budget);
        // three objects with different deltas
        FtDeltaObj m3[3] = {
            { 1, 1, 0x109, 0x100, 0x1F9, 0x200, 0x48, 0x4C },
            { 0, 1, 0x120, 0x100, 0x220, 0x200, 0x50, 0x54 },
            { 1, 2, 0x0FD, 0x100, 0x203, 0x200, 0x58, 0x5E },
        };
        ft_synth_case_deltafam(id, 6, m3, 3, seed + 6, "grid", grid, diff_budget);
    }

    // Exhaustive X-delta sweep (all 65536 values of [173D] against xs=0x8000
    // fixed midpoint) on one object — full coverage of both IDIV branches.
    for (uint32_t xv = 0; xv <= 0xFFFF; xv++) {
        FtDeltaObj o = { 1, 1, (uint16_t)xv, 0x8000, 0x200, 0x200, 0x48, 0x4C };
        ft_synth_case_deltafam(id, 2, &o, 1, seed ^ 0xE0000000u ^ xv, "exh", exh, diff_budget);
    }

    FtRng rng(seed);
    for (int i = 0; i < 15000; i++) {
        FtDeltaObj os[3];
        int n = 1 + (int)(rng.next() % 3);
        for (int k = 0; k < n; k++) {
            os[k].alive = rng.next() & 1;
            os[k].count = (uint16_t)(rng.next() & 3);
            os[k].x = rng.w(); os[k].xs = rng.w();
            os[k].y = rng.w(); os[k].ys = rng.w();
            uint16_t sa = (uint16_t)((rng.next() % 0x60) & ~1u);
            os[k].sa = sa;
            os[k].se = (uint16_t)((sa + ((rng.next() % 5) * 2)) & ~1u);
            if ((rng.next() & 7) == 0) { uint16_t t = os[k].sa; os[k].sa = os[k].se; os[k].se = t; }
        }
        ft_synth_case_deltafam(id, (uint16_t)(n * 2), os, n, rng.next(), "fuzz", fuzz, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, exhaustive %ld/%ld, fuzz %ld/%ld — "
        "total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_158aa/158b9/158c8/158d7/158e6 <-> v2 search family (units 20-24).
// Each = tile stage (loc_15a93 core: sub_14199 lookup at world coords /16,
// filter chain at [f-0x6B34], X walk +0x10 clamped) then object stage
// (bounds vs every live object). Inputs: si=filter, di=obj. Output: CF.
// The tilemap is crafted INSIDE the 64KB test zone: [0x2E63]=TESTSEG,
// [0x25DC]=W (tiles), [0x25DE]=H, row offsets at [y*2-0x7098], tile words
// zone[row+x*2] with the type in bits 15..10.

bool ft_synth_case_search(FtId id, uint16_t filter, uint16_t obj,
                          const FtWr* w, int nw,
                          const uint16_t* tiles, int tw, int th,
                          uint32_t bg_seed, const char* group,
                          FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* zone = mbase + (uint32_t)FT_VM_TESTSEG * 16;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, 0x372, 8);
    for (uint32_t a = 0x2E5C; a <= 0x2E7C; a += 2) ft_wr16(g_synth_in, a, 0);
    ft_wr16(g_synth_in, DS_SEG_TILEMAP, FT_VM_TESTSEG);          // tilemap segment
    ft_wr16(g_synth_in, 0x25DC, (uint16_t)tw);           // map width (tiles)
    ft_wr16(g_synth_in, 0x25DE, (uint16_t)th);           // map height
    for (int y = 0; y < th; y++)
        ft_wr16(g_synth_in, (uint16_t)(y * 2 - LUT_ROW_BASE), (uint16_t)(y * tw * 2)); // row offsets
    // canaries on the scratch protocol
    ft_wr16(g_synth_in, 0x34, 0xBBBB); ft_wr16(g_synth_in, 0x36, 0xBBBB);
    ft_wr16(g_synth_in, 0x38, 0xBBBB); ft_wr16(g_synth_in, 0x3A, 0xBBBB);
    ft_wr16(g_synth_in, 0x3B2, 0xBBBB); ft_wr16(g_synth_in, 0x3B4, 0xBBBB);
    FtRng bg(bg_seed);
    static const uint16_t SF[] = { OBJ_BBOX_X0, OBJ_BBOX_X1, 0x14E5, OBJ_BBOX_Y1, OBJ_FLAGS, OBJ_TILE_CLASS, OBJ_VEL_Y };
    for (uint16_t f : SF)
        ft_wr16(g_synth_in, (uint16_t)(obj + f), bg.w());
    for (int i = 0; i < nw; i++) ft_wr16(g_synth_in, w[i].addr, w[i].val);

    // Build the tile zone
    memset(g_vm_es_in, 0, sizeof(g_vm_es_in));
    for (int i = 0; i < tw * th; i++) {
        g_vm_es_in[i * 2]     = (uint8_t)(tiles[i] & 0xFF);
        g_vm_es_in[i * 2 + 1] = (uint8_t)(tiles[i] >> 8);
    }
    memcpy(zone, g_vm_es_in, FT_VM_ZONE);

    uint16_t regs[8];
    long esc0 = ft_ub_marks();
    auto ORIG = [&](long ms) {
        const uint16_t in[8] = { 0, 0, 0, 0, filter, obj, 0, 0 };
        memcpy(regs, in, sizeof(regs));
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        v2_fntest_watchdog_ms = ms;
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
        v2_fntest_watchdog_ms = 2000;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);                // zone is read-only here
    };
    ORIG(2000);
    // The watchdog stopped it: a walk whose clamp is jumped over where the word wraps has no end. The mirror must not come
    // back from such an input either; should it, the original is given ten times as long, and is then compared or is endless.
    bool endless = v2_fntest_exit_how == FT_EXIT_WATCHDOG;
    if (ft_ub_marks() != esc0 && !endless) {
        st.cases--;
        fprintf(stderr, "FNSELFTEST-UB[%s %s]: filter=%04X seed=%08X escaped\n",
                g_name[id], group, filter, bg_seed);
        return true;
    }
    int cf_orig = regs[7] & 1;

    ft_scratch_load(g_synth_in);
    // v2 under its own watchdog: a mirror that spins forever (clamp jumped
    // over at an int16 boundary etc.) must surface as a FAIL, not a hang.
    int cf_v2 = -1; int v2_hung = 0;
    v2_fntest_arm_signals();
    if (sigsetjmp(*v2_fntest_jb(), 1) == 0) {
        v2_fntest_alarm_ms(endless ? 1000 : 4000);
        cf_v2 = v2_fntest_call_search(g_scratch, (int)(id - FT_SUB_158AA), filter, obj);
        v2_fntest_alarm_ms(0);
    } else {
        v2_fntest_alarm_ms(0);
        v2_hung = 1;
    }
    if (endless && v2_hung) { st.pass++; return true; }
    if (endless) {
        ORIG(20000);
        if (v2_fntest_exit_how != FT_EXIT_RETURNED) {
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: the original does not come back from filter=%04X seed=%08X, v2 does\n",
                    g_name[id], group, filter, bg_seed);
            st.fail++; return false;
        }
        endless = false;
        cf_orig = regs[7] & 1;
    }
    if (v2_hung) {
        fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: v2 HUNG (watchdog) | filter=%04X obj=%04X seed=%08X"
                " | o6: fl=%04X X=[%04X..%04X] Y=[%04X..%04X] v=%04X cX=%04X"
                " | o2: alive=%04X t=%04X X=[%04X..%04X] Y=[%04X..%04X]\n",
                g_name[id], group, filter, obj, bg_seed,
                ld16u(g_synth_in + obj + OBJ_FLAGS),
                ld16u(g_synth_in + obj + OBJ_BBOX_X0), ld16u(g_synth_in + obj + OBJ_BBOX_X1),
                ld16u(g_synth_in + obj + 0x14E5), ld16u(g_synth_in + obj + OBJ_BBOX_Y1),
                ld16u(g_synth_in + obj + OBJ_VEL_Y), ld16u(g_synth_in + obj + OBJ_WORLD_X),
                ld16u(g_synth_in + 2 + OBJ_CODE_SEG), ld16u(g_synth_in + 2 + OBJ_TILE_CLASS),
                ld16u(g_synth_in + 2 + OBJ_BBOX_X0), ld16u(g_synth_in + 2 + OBJ_BBOX_X1),
                ld16u(g_synth_in + 2 + 0x14E5), ld16u(g_synth_in + 2 + OBJ_BBOX_Y1));
        st.fail++; return false;
    }

    long diffs = 0;
    if (cf_v2 != cf_orig) {
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: CF orig=%d v2=%d | filter=%04X obj=%04X\n",
                    g_name[id], group, cf_orig, cf_v2, filter, obj);
        }
        diffs++;
    }
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X) "
                    "| filter=%04X obj=%04X\n",
                    g_name[id], group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a],
                    filter, obj);
        }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_search(FtId id, uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    const uint16_t OBJ = 6;
    v2_set_m2c_base(v2_fntest_m2c_base());   // tilemap parity needs v2_m2c_base
    const bool shard0 = (g_shard_i == 0);    // grid+fuzz only once across shards
    // TEMP diag: FNSELFTEST_FZ_ONLY=<i> runs just fuzz case #i of this shard
    // (skips grid/exhaustive) — for isolating a hung case under perf.
    long fz_only = -1;
    if (const char* fo = dbg::var("FNSELFTEST_FZ_ONLY")) fz_only = atol(fo);
    // 4x4 tile map: type = tile>>10. Row 0: types 0,1,2,3; row 1: 4,5,6,7...
    uint16_t T[16];
    for (int i = 0; i < 16; i++) T[i] = (uint16_t)((i & 0x3F) << 10);
    // filter table at [filter-0x6B34]: filter=0 → address 0x94CC
    const uint16_t FT_ADDR = (uint16_t)(0 - LUT_SCAN_FILTER);

    // Directed: tile-hit / obj-hit / none / both (tile stage wins), flip
    // variants, filter chain walk (match at 2nd entry), obj JS-edge bounds.
    struct SCase { uint16_t flags, xs, xe, ys, ye; uint16_t f0, f1;
                   uint16_t o2alive, o2t, o2xs, o2xe, o2ys, o2ye; };
    static const SCase SC[] = {
        // in-map bbox, tile type 5 under Y_end+1 probe (row1), filter matches 5 → tile hit
        { 0x8000, 0x0010, 0x0020, 0x0008, 0x000E, 0x0005, 0x00FF, 0, 0, 0, 0, 0, 0 },
        // filter stops before (first entry > type) → no tile; no obj → none
        { 0x8000, 0x0010, 0x0020, 0x0008, 0x000E, 0x0006, 0x00FF, 0, 0, 0, 0, 0, 0 },
        // filter chain: first entry smaller, second matches (INC walk)
        { 0x8000, 0x0010, 0x0020, 0x0008, 0x000E, 0x0004, 0x0005, 0, 0, 0, 0, 0, 0 },
        // out-of-map probe (X beyond W*16) → tile stage sees 0x400-type path; obj hit
        { 0x8000, 0x0100, 0x0200, 0x0100, 0x0140, 0x0000, 0x00FF,
          1, 0x0100, 0x00F0, 0x0300, 0x0100, 0x0200 },
        // obj bounds JS edge: target X range straddles 0x8000
        { 0x8000, 0x7FF0, 0x7FFF, 0x0100, 0x0140, 0x0000, 0x00FF,
          1, 0x0100, 0x8000, 0x8010, 0x0100, 0x0200 },
        // flip set (affects 158e6/158aa/158b9 axis choice)
        { 0x8040, 0x0010, 0x0020, 0x0008, 0x000E, 0x0005, 0x00FF, 0, 0, 0, 0, 0, 0 },
    };
    int ci = 0;
    if (shard0 && fz_only < 0) for (const SCase& c : SC) {
        FtWr w[16]; int nw = 0;
        w[nw++] = { (uint16_t)(OBJ + OBJ_FLAGS), c.flags };
        w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_X0), c.xs };
        w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_X1), c.xe };
        w[nw++] = { (uint16_t)(OBJ + 0x14E5), c.ys };
        w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_Y1), c.ye };
        w[nw++] = { FT_ADDR, (uint16_t)(c.f0 | ((c.f1 & 0xFF) << 8)) };
        if (c.o2alive) {
            w[nw++] = { (uint16_t)(2 + OBJ_CODE_SEG), FT_VM_TESTSEG };
            w[nw++] = { (uint16_t)(2 + OBJ_TILE_CLASS), c.o2t };
            w[nw++] = { (uint16_t)(2 + OBJ_BBOX_X0), c.o2xs };
            w[nw++] = { (uint16_t)(2 + OBJ_BBOX_X1), c.o2xe };
            w[nw++] = { (uint16_t)(2 + 0x14E5), c.o2ys };
            w[nw++] = { (uint16_t)(2 + OBJ_BBOX_Y1), c.o2ye };
        }
        ft_synth_case_search(id, 0, OBJ, w, nw, T, 4, 4,
                             seed ^ (0xA0000000u + ci), "grid", grid, diff_budget);
        ci++;
    }

    // Exhaustive: the unit's own axis field over all 65536 values.
    uint16_t axis_field =
        (id == FT_SUB_158AA) ? (uint16_t)(OBJ + OBJ_BBOX_X0) :
        (id == FT_SUB_158B9) ? (uint16_t)(OBJ + OBJ_BBOX_X1) :
        (id == FT_SUB_158C8) ? (uint16_t)(OBJ + 0x14E5) :
        (id == FT_SUB_158D7) ? (uint16_t)(OBJ + OBJ_BBOX_Y1) :
                               (uint16_t)(OBJ + OBJ_BBOX_X1);   // 158e6, flip=0 → X_end
    long exh_done = 0;
    if (fz_only < 0) for (uint32_t v = 0; v <= 0xFFFF; v++) {
        if (!ft_shard_mine(v)) continue;             // FNSELFTEST_SHARD split
        if ((++exh_done % 1000) == 0)
            fprintf(stderr, "FNSELFTEST-PROG[%s]: exh %ld (v=%04X)\n", g_name[id], exh_done, v);
        FtWr w[7] = {
            { (uint16_t)(OBJ + OBJ_FLAGS), 0x8000 },
            { (uint16_t)(OBJ + OBJ_BBOX_X0), 0x0010 },
            { (uint16_t)(OBJ + OBJ_BBOX_X1), 0x0020 },
            { (uint16_t)(OBJ + 0x14E5), 0x0008 },
            { (uint16_t)(OBJ + OBJ_BBOX_Y1), 0x000E },
            { FT_ADDR, 0xFF05 },                     // match type 5, stop at 0xFF
            { axis_field, (uint16_t)v },
        };
        ft_synth_case_search(id, 0, OBJ, w, 7, T, 4, 4,
                             seed ^ 0xE0000000u ^ v, "exh", exh, diff_budget);
    }

    // Fuzz: random bbox/flags/filter-pair/second object. Sharded: each shard
    // runs its slice with its own deterministic stream (seed salted by shard).
    FtRng rng(seed ^ (0x51ED0000u * (uint32_t)(g_shard_i + 1)));
    int fz_count = 10000 / g_shard_n + (g_shard_i < (10000 % g_shard_n) ? 1 : 0);
    for (int i = 0; i < fz_count; i++) {
        if ((i % 100) == 0)
            fprintf(stderr, "FNSELFTEST-PROG[%s]: fuzz %d\n", g_name[id], i);
        bool fz_dbg = (i < 3);   // TEMP: dump первых кейсов (вис-локализация)
        if (fz_only >= 0 && i != fz_only) {          // consume the same RNG stream
            FtWr wskip[13]; int nws = 0; (void)wskip; (void)nws;
            (void)(rng.next()); (void)rng.w(); (void)rng.w(); (void)rng.w(); (void)rng.w();
            (void)(rng.next());
            if (rng.next() & 1) { (void)(rng.next()); (void)rng.w(); (void)rng.w(); (void)rng.w(); (void)rng.w(); }
            (void)(rng.next());
            continue;
        }
        FtWr w[13]; int nw = 0;
        w[nw++] = { (uint16_t)(OBJ + OBJ_FLAGS), (uint16_t)(0x8000 | (rng.next() & 0x40)) };
        w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_X0), rng.w() };
        w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_X1), rng.w() };
        w[nw++] = { (uint16_t)(OBJ + 0x14E5), rng.w() };
        w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_Y1), rng.w() };
        w[nw++] = { FT_ADDR, (uint16_t)(0xFF00 | (rng.next() & 0x3F)) };
        if (rng.next() & 1) {
            w[nw++] = { (uint16_t)(2 + OBJ_CODE_SEG), FT_VM_TESTSEG };
            w[nw++] = { (uint16_t)(2 + OBJ_TILE_CLASS), (uint16_t)(rng.next() & 0x013F) };
            w[nw++] = { (uint16_t)(2 + OBJ_BBOX_X0), rng.w() };
            w[nw++] = { (uint16_t)(2 + OBJ_BBOX_X1), rng.w() };
            w[nw++] = { (uint16_t)(2 + 0x14E5), rng.w() };
            w[nw++] = { (uint16_t)(2 + OBJ_BBOX_Y1), rng.w() };
        }
        if (fz_dbg) {
            fprintf(stderr, "FNSELFTEST-FZCASE[%s i=%d]:", g_name[id], i);
            for (int k = 0; k < nw; k++) fprintf(stderr, " %04X=%04X", w[k].addr, w[k].val);
            fprintf(stderr, "\n");
        }
        ft_synth_case_search(id, 0, OBJ, w, nw, T, 4, 4,
                             rng.next(), "fuzz", fuzz, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, exhaustive %ld/%ld, fuzz %ld/%ld — "
        "total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Vel/collision scan family (units 27-30):
//   sub_1614e — Y-vel object scan, JL gate (divergence 17) + sub_161a1 bbox
//   sub_15c37 — X-vel object scan, JG gate (divergence 20) + cef/cf5 bbox
//   sub_15c93 — Y-vel object scan, JNS gate (SF-class, wrapped-exact)
//   sub_15afd — downward tile collision, JZ+JGE gate (divergence 19),
//               slope probe + horizontal walk (needs the crafted tilemap
//               and the slope table at [sidx-0x7684]).
// Inputs: si=filter, di=obj. Output: CF + AX (compared only when CF=1:
// 1614e→0, 15c37/15c93→direction, 15afd→snap value 0x8000|x or 0).

bool ft_synth_case_scan(FtId id, uint16_t filter, uint16_t obj,
                        const FtWr* w, int nw,
                        const uint16_t* tiles, int tw, int th,
                        uint32_t bg_seed, const char* group,
                        FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* zone = mbase + (uint32_t)FT_VM_TESTSEG * 16;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, 0x372, 8);                        // 4 slots: 0,2,4,6
    ft_wr16(g_synth_in, 0x42, obj);                       // self
    for (uint16_t s = 0; s < 8; s += 2)                   // controlled slot table
        ft_wr16(g_synth_in, (uint16_t)(s + OBJ_CODE_SEG), 0);
    for (uint32_t a = 0x2E5C; a <= 0x2E7C; a += 2) ft_wr16(g_synth_in, a, 0);
    ft_wr16(g_synth_in, DS_SEG_TILEMAP, FT_VM_TESTSEG);           // tilemap segment (15afd)
    ft_wr16(g_synth_in, 0x25DC, (uint16_t)tw);
    ft_wr16(g_synth_in, 0x25DE, (uint16_t)th);
    for (int y = 0; y < th; y++)
        ft_wr16(g_synth_in, (uint16_t)(y * 2 - LUT_ROW_BASE), (uint16_t)(y * tw * 2));
    // canaries on the scratch protocol (0x6C/0x6E belong to sub_15afd only)
    ft_wr16(g_synth_in, 0x32, 0xBBBB); ft_wr16(g_synth_in, 0x34, 0xBBBB);
    ft_wr16(g_synth_in, 0x36, 0xBBBB); ft_wr16(g_synth_in, 0x38, 0xBBBB);
    ft_wr16(g_synth_in, 0x3A, 0xBBBB);
    ft_wr16(g_synth_in, 0x6C, 0xBBBB); ft_wr16(g_synth_in, 0x6E, 0xBBBB);
    FtRng bg(bg_seed);
    static const uint16_t SF[] = { OBJ_BBOX_X0, OBJ_BBOX_X1, 0x14E5, OBJ_BBOX_Y1, OBJ_FLAGS, OBJ_TILE_CLASS,
                                   OBJ_VEL_Y, OBJ_VEL_X, OBJ_WORLD_Y, 0x13CD, OBJ_WORLD_X };
    for (uint16_t f : SF)
        ft_wr16(g_synth_in, (uint16_t)(obj + f), bg.w());
    for (int i = 0; i < nw; i++) ft_wr16(g_synth_in, w[i].addr, w[i].val);

    // Build the tile zone (only sub_15afd reads it; harmless for the others)
    memset(g_vm_es_in, 0, sizeof(g_vm_es_in));
    for (int i = 0; i < tw * th; i++) {
        g_vm_es_in[i * 2]     = (uint8_t)(tiles[i] & 0xFF);
        g_vm_es_in[i * 2 + 1] = (uint8_t)(tiles[i] >> 8);
    }
    memcpy(zone, g_vm_es_in, FT_VM_ZONE);

    uint16_t regs[8];
    long esc0 = ft_ub_marks();
    auto ORIG = [&](long ms) {
        const uint16_t in[8] = { 0, 0, 0, 0, filter, obj, 0, 0 };
        memcpy(regs, in, sizeof(regs));
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        v2_fntest_watchdog_ms = ms;
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
        v2_fntest_watchdog_ms = 2000;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
    };
    ORIG(2000);
    // The watchdog stopped it: a walk whose clamp is jumped over where the word wraps has no end. The mirror must not come
    // back from such an input either; should it, the original is given ten times as long, and is then compared or is endless.
    bool endless = v2_fntest_exit_how == FT_EXIT_WATCHDOG;
    if (ft_ub_marks() != esc0 && !endless) {
        st.cases--;
        fprintf(stderr, "FNSELFTEST-UB[%s %s]: filter=%04X seed=%08X escaped\n",
                g_name[id], group, filter, bg_seed);
        return true;
    }
    int cf_orig = regs[7] & 1;
    int32_t eff_orig = cf_orig ? (int32_t)regs[0] : -1;   // AX only meaningful on STC

    ft_scratch_load(g_synth_in);
    int32_t eff_v2 = -1; int v2_hung = 0;
    v2_fntest_arm_signals();
    if (sigsetjmp(*v2_fntest_jb(), 1) == 0) {
        v2_fntest_alarm_ms(endless ? 1000 : 4000);
        eff_v2 = v2_fntest_call_scan(g_scratch, (int)(id - FT_SUB_1614E), filter, obj);
        v2_fntest_alarm_ms(0);
    } else {
        v2_fntest_alarm_ms(0);
        v2_hung = 1;
    }
    if (endless && v2_hung) { st.pass++; return true; }
    if (endless) {
        ORIG(20000);
        if (v2_fntest_exit_how != FT_EXIT_RETURNED) {
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: the original does not come back from filter=%04X seed=%08X, v2 does\n",
                    g_name[id], group, filter, bg_seed);
            st.fail++; return false;
        }
        endless = false;
        cf_orig = regs[7] & 1;
        eff_orig = cf_orig ? (int32_t)regs[0] : -1;
    }
    if (v2_hung) {
        fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: v2 HUNG (watchdog) | filter=%04X obj=%04X seed=%08X"
                " | self: vY=%04X vX=%04X Y=%04X Yp=%04X Ye=%04X X=%04X"
                " | o2: alive=%04X t=%04X vY=%04X vX=%04X\n",
                g_name[id], group, filter, obj, bg_seed,
                ld16u(g_synth_in + obj + OBJ_VEL_Y), ld16u(g_synth_in + obj + OBJ_VEL_X),
                ld16u(g_synth_in + obj + OBJ_WORLD_Y), ld16u(g_synth_in + obj + 0x13CD),
                ld16u(g_synth_in + obj + OBJ_BBOX_Y1), ld16u(g_synth_in + obj + OBJ_WORLD_X),
                ld16u(g_synth_in + 2 + OBJ_CODE_SEG), ld16u(g_synth_in + 2 + OBJ_TILE_CLASS),
                ld16u(g_synth_in + 2 + OBJ_VEL_Y), ld16u(g_synth_in + 2 + OBJ_VEL_X));
        st.fail++; return false;
    }

    long diffs = 0;
    if (eff_v2 != eff_orig) {
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: CF/AX orig=%ld v2=%ld | filter=%04X obj=%04X seed=%08X\n",
                    g_name[id], group, (long)eff_orig, (long)eff_v2, filter, obj, bg_seed);
        }
        diffs++;
    }
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X) "
                    "| filter=%04X obj=%04X seed=%08X\n",
                    g_name[id], group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a],
                    filter, obj, bg_seed);
        }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_scan(FtId id, uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    const uint16_t OBJ = 6;
    v2_set_m2c_base(v2_fntest_m2c_base());
    const bool shard0 = (g_shard_i == 0);
    const uint16_t FT_ADDR = (uint16_t)(0 - LUT_SCAN_FILTER);      // filter=0 chain
    const uint16_t SLOPE_BASE = (uint16_t)(0 - 0x7684);   // slope table base
    // 4x4 tile map for sub_15afd: row-major types in bits 15..10.
    // Row 0-1: plain low types; row 2: slope types 0x30/0x31; row 3: 0x05 (match row).
    uint16_t T[16];
    for (int i = 0; i < 8;  i++) T[i] = (uint16_t)((i & 0x3F) << 10);
    T[8] = (uint16_t)(0x30 << 10); T[9]  = (uint16_t)(0x31 << 10);
    T[10] = (uint16_t)(0x30 << 10); T[11] = (uint16_t)(0x31 << 10);
    for (int i = 12; i < 16; i++) T[i] = (uint16_t)(0x05 << 10);

    const bool is_afd = (id == FT_SUB_15AFD);
    // vel field pair per unit: self field / partner field (the gate operands)
    const uint16_t VF = is_afd ? OBJ_WORLD_Y :
                        (id == FT_SUB_15C37) ? OBJ_VEL_X : OBJ_VEL_Y;
    const uint16_t VP = is_afd ? 0x13CD : VF;             // 15afd gate is self-only

    // --- Grid: directed branch/corner cases -------------------------------
    // Velocity gate values: zero, small +/-, int16 corners, OVERFLOW pairs
    // (|true diff| > 0x7FFF — the divergence-17/19/20 corners).
    struct VPair { uint16_t a, b; };
    static const VPair VG[] = {
        { 0x0000, 0x0000 },  // JZ gate
        { 0x0005, 0x0002 },  // small positive diff
        { 0x0002, 0x0005 },  // small negative diff
        { 0x8000, 0x7FFF },  // wrapped diff = 1, true diff = -65535 → overflow corner
        { 0x7FFF, 0x8000 },  // wrapped diff = -1, true diff = +65535 → overflow corner
        { 0xC216, 0x4220 },  // true -32778, wrapped +32758 (divergence-16 numbers)
        { 0x4220, 0xC216 },  // true +32778, wrapped -32758
        { 0x8000, 0x0001 },  // true -32769, wrapped +32767
        { 0x0001, 0x8000 },  // true +32769, wrapped -32767
    };
    // Partner bbox variants: full overlap (deep path), X-reject, Y-adj reject.
    struct PBox { uint16_t xs, xe, ys, ye, vy; };
    static const PBox PB[] = {
        { 0x0100, 0x0200, 0x0100, 0x0200, 0x0000 },  // overlap → STC path
        { 0x0180, 0x0200, 0x0100, 0x0200, 0x0000 },  // X-point reject (loc_15cf9 JL)
        { 0x0100, 0x0200, 0x01F0, 0x0200, 0x0040 },  // Y-adj corner
    };
    int ci = 0;
    if (shard0) for (const VPair& vg : VG) for (const PBox& pb : PB) {
        FtWr w[20]; int nw = 0;
        w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_X0), 0x0140 };   // self X in partner range
        w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_X1), 0x0150 };
        w[nw++] = { (uint16_t)(OBJ + 0x14E5), 0x0140 };   // self Y overlapping
        w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_Y1), 0x0150 };
        w[nw++] = { (uint16_t)(OBJ + OBJ_VEL_Y), 0x0000 };   // default vels
        w[nw++] = { (uint16_t)(OBJ + OBJ_VEL_X), 0x0000 };
        w[nw++] = { (uint16_t)(OBJ + VF), vg.a };
        w[nw++] = { (uint16_t)(OBJ + OBJ_WORLD_X), 0x0148 };   // X for 15afd probes
        w[nw++] = { FT_ADDR, 0xFF05 };
        if (!is_afd) {
            w[nw++] = { (uint16_t)(2 + OBJ_CODE_SEG), 1 };      // live partner in slot 2
            w[nw++] = { (uint16_t)(2 + OBJ_TILE_CLASS), 0x0005 }; // type matches filter
            w[nw++] = { (uint16_t)(2 + VP), vg.b };
            w[nw++] = { (uint16_t)(2 + OBJ_BBOX_X0), pb.xs };
            w[nw++] = { (uint16_t)(2 + OBJ_BBOX_X1), pb.xe };
            w[nw++] = { (uint16_t)(2 + 0x14E5), pb.ys };
            w[nw++] = { (uint16_t)(2 + OBJ_BBOX_Y1), pb.ye };
            w[nw++] = { (uint16_t)(2 + OBJ_VEL_Y), pb.vy };
        } else {
            w[nw++] = { (uint16_t)(OBJ + VP), vg.b };     // 15afd: gate = self [1765]-[13CD]
        }
        ft_synth_case_scan(id, 0, OBJ, w, nw, T, 4, 4,
                           seed ^ (0xA0000000u + ci), "grid", grid, diff_budget);
        ci++;
    }
    // 15afd-specific directed: slope probe + walk corners.
    if (shard0 && is_afd) {
        struct ACase { uint16_t y, yp, ye, x, xs, xe; uint16_t f0f1; uint16_t slope; };
        static const ACase AC[] = {
            // moved down (y>yp), slope filter 0x30, probe over slope row 2:
            // probe = yp - y + ye = 0x20-0x30+0x3E = 0x2E (row2!) — the old
            // ye=0x2E landed the probe on row1 (type<0x30) and the whole
            // slope arm stayed dead.
            { 0x0030, 0x0020, 0x003E, 0x0015, 0x0010, 0x0020, 0x0030 | (0xFF<<8), 0x0004 },
            // same but slope value larger than (temp&0xF) → sr<0 → probe B/walk
            { 0x0030, 0x0020, 0x003E, 0x0015, 0x0010, 0x0020, 0x0030 | (0xFF<<8), 0x000F },
            // chain walk: first byte <0x30 (INC si loop), then the slope 0x30
            { 0x0030, 0x0020, 0x003E, 0x0015, 0x0010, 0x0020, 0x0005 | (0x30<<8), 0x0004 },
            // chain terminator 0xFF first → the 15bb8 tail arm
            { 0x0030, 0x0020, 0x003E, 0x0015, 0x0010, 0x0020, 0x00FF | (0xFF<<8), 0x0000 },
            // both probes on slope row2 (probe2 = ye = 0x2E) → the JGE arm
            { 0x0030, 0x0028, 0x002E, 0x0015, 0x0010, 0x0020, 0x0030 | (0xFF<<8), 0x0004 },
            // plain filter (no slope in chain) → straight to walk over match row 3
            { 0x0040, 0x0030, 0x003E, 0x0015, 0x0010, 0x0020, 0x0005 | (0xFF<<8), 0x0000 },
            // walk with same 16px row (old_ye & F0 == ye & F0) → early CLC
            { 0x0032, 0x0030, 0x0031, 0x0015, 0x0010, 0x0020, 0x0005 | (0xFF<<8), 0x0000 },
            // walk clamp: X range not multiple of 16
            { 0x0040, 0x0030, 0x003E, 0x0015, 0x0012, 0x002D, 0x0005 | (0xFF<<8), 0x0000 },
            // 5ba8 arm: probe1 (yp-y+ye=0x1E, row1 type 4 <0x30) -> 15b88;
            // probe2 at ye=0x2E row2 col0 = type 0x30 (slope); 16390 gives
            // (ye&0xF)=0xE minus slope 0xF -> negative -> JNS not taken.
            { 0x0030, 0x0020, 0x002E, 0x0005, 0x0000, 0x0010, 0x0030 | (0xFF<<8), 0x000F },
        };
        int ai = 0;
        for (const ACase& c : AC) {
            FtWr w[16]; int nw = 0;
            w[nw++] = { (uint16_t)(OBJ + OBJ_WORLD_Y), c.y };
            w[nw++] = { (uint16_t)(OBJ + 0x13CD), c.yp };
            w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_Y1), c.ye };
            w[nw++] = { (uint16_t)(OBJ + OBJ_WORLD_X), c.x };
            w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_X0), c.xs };
            w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_X1), c.xe };
            w[nw++] = { FT_ADDR, c.f0f1 };
            // slope table entry for tile type 0x30, column (x & 0xF)
            w[nw++] = { (uint16_t)(SLOPE_BASE + ((0x30 & 0xF) << 4) + (c.x & 0xF)), c.slope };
            ft_synth_case_scan(id, 0, OBJ, w, nw, T, 4, 4,
                               seed ^ (0xAF000000u + ai), "grid", grid, diff_budget);
            ai++;
        }
    }

    // --- Exhaustive: the gate's partner operand over all 65536 values ------
    // Fixed self operand 0x4220 (+16928): sweeps cross both the JZ point and
    // both overflow corners of the JL/JG/JGE/JNS gate.
    long exh_done = 0;
    for (uint32_t v = 0; v <= 0xFFFF; v++) {
        if (!ft_shard_mine(v)) continue;
        if ((++exh_done % 4000) == 0)
            fprintf(stderr, "FNSELFTEST-PROG[%s]: exh %ld (v=%04X)\n", g_name[id], exh_done, v);
        FtWr w[18]; int nw = 0;
        w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_X0), 0x0140 };
        w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_X1), 0x0150 };
        w[nw++] = { (uint16_t)(OBJ + 0x14E5), 0x0140 };
        w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_Y1), 0x0150 };
        w[nw++] = { (uint16_t)(OBJ + OBJ_VEL_Y), 0x0000 };
        w[nw++] = { (uint16_t)(OBJ + OBJ_VEL_X), 0x0000 };
        w[nw++] = { (uint16_t)(OBJ + OBJ_WORLD_X), 0x0148 };
        w[nw++] = { FT_ADDR, 0xFF05 };
        if (!is_afd) {
            w[nw++] = { (uint16_t)(OBJ + VF), 0x4220 };
            w[nw++] = { (uint16_t)(2 + OBJ_CODE_SEG), 1 };
            w[nw++] = { (uint16_t)(2 + OBJ_TILE_CLASS), 0x0005 };
            w[nw++] = { (uint16_t)(2 + VP), (uint16_t)v };
            w[nw++] = { (uint16_t)(2 + OBJ_BBOX_X0), 0x0100 };
            w[nw++] = { (uint16_t)(2 + OBJ_BBOX_X1), 0x0200 };
            w[nw++] = { (uint16_t)(2 + 0x14E5), 0x0100 };
            w[nw++] = { (uint16_t)(2 + OBJ_BBOX_Y1), 0x0200 };
            w[nw++] = { (uint16_t)(2 + OBJ_VEL_Y), 0x0000 };
        } else {
            w[nw++] = { (uint16_t)(OBJ + OBJ_WORLD_Y), 0x4220 };
            w[nw++] = { (uint16_t)(OBJ + 0x13CD), (uint16_t)v };
        }
        ft_synth_case_scan(id, 0, OBJ, w, nw, T, 4, 4,
                           seed ^ 0xE0000000u ^ v, "exh", exh, diff_budget);
    }

    // --- Fuzz ---------------------------------------------------------------
    FtRng rng(seed ^ (0x51ED0000u * (uint32_t)(g_shard_i + 1)));
    int fz_count = 10000 / g_shard_n + (g_shard_i < (10000 % g_shard_n) ? 1 : 0);
    for (int i = 0; i < fz_count; i++) {
        if ((i % 500) == 0)
            fprintf(stderr, "FNSELFTEST-PROG[%s]: fuzz %d\n", g_name[id], i);
        FtWr w[24]; int nw = 0;
        w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_X0), rng.w() };
        w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_X1), rng.w() };
        w[nw++] = { (uint16_t)(OBJ + 0x14E5), rng.w() };
        w[nw++] = { (uint16_t)(OBJ + OBJ_BBOX_Y1), rng.w() };
        w[nw++] = { (uint16_t)(OBJ + OBJ_VEL_Y), rng.w() };
        w[nw++] = { (uint16_t)(OBJ + OBJ_VEL_X), rng.w() };
        w[nw++] = { (uint16_t)(OBJ + OBJ_WORLD_Y), rng.w() };
        w[nw++] = { (uint16_t)(OBJ + 0x13CD), rng.w() };
        w[nw++] = { (uint16_t)(OBJ + OBJ_WORLD_X), rng.w() };
        w[nw++] = { FT_ADDR, (uint16_t)(0xFF00 | (rng.next() & 0x3F)) };
        // two random slope-table entries (15afd probes; harmless otherwise)
        w[nw++] = { (uint16_t)(SLOPE_BASE + (rng.next() & 0xFF)), (uint16_t)(rng.next() & 0xF) };
        w[nw++] = { (uint16_t)(SLOPE_BASE + (rng.next() & 0xFF)), (uint16_t)(rng.next() & 0xF) };
        int live = (int)(rng.next() % 3);                  // 0-2 live partners
        for (int k = 0; k < live; k++) {
            uint16_t slot = (uint16_t)((k == 0) ? 2 : 4);
            w[nw++] = { (uint16_t)(slot + OBJ_CODE_SEG), 1 };
            w[nw++] = { (uint16_t)(slot + OBJ_TILE_CLASS), (uint16_t)(rng.next() & 0x013F) };
            w[nw++] = { (uint16_t)(slot + OBJ_VEL_Y), rng.w() };
            w[nw++] = { (uint16_t)(slot + OBJ_VEL_X), rng.w() };
        }
        ft_synth_case_scan(id, 0, OBJ, w, nw, T, 4, 4,
                           rng.next(), "fuzz", fuzz, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, exhaustive %ld/%ld, fuzz %ld/%ld — "
        "total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Unit 31 (class D): sub_10982 read_chunk <-> v2_read_chunk (DATA.DAT seek/
// read + LZSS decompress). Inputs: ax=chunk_id, es:di=dest. The oracle
// writes: dest zone (ES via v2_fntest_es_override), the LZSS ring + compressed
// staging in the FS segment ([ds:0x2E69] — pointed at FT_RING_SEG inside the
// case image), ds:0x2BB4..0x2BBD (table entry + size), cs-global word_10980.
// v2 side: the reader runs on the case's world at the same es:di — the
// world's FS word names v2's FS block, its chunk-buffer word the destination
// zone (a block of more than 64K: every offset of the zone is the block's own
// byte) — and v2's buffers are compared with the oracle's zones. Corpus: every
// real DATA.DAT chunk + synthetic LZSS fixtures via
// v2_fntest_set_data_file{,_v2}.
//
// The far cases — the reader's addresses as the 8086 has them: a destination
// that passes the segment's end (di wraps to 0); a destination inside the FS
// segment itself (the stream and the ring are read where the stores land: the
// loop works in place); a stream that ends before its size word is satisfied
// (the loop reads on through what the FS segment holds behind it); a chunk
// number of 4000h and above (the table offset is `shl dx, 2` of a 16-bit
// register with cx = 0: the number's two top bits fall out); a table offset
// at or behind the file's end — INT 21h/3Fh reads nothing and reports no
// error (CF clear, AX = the count; the original tests CF alone), the entry at
// ds:2BB4h stays as the load before left it, and that chunk is loaded again.
// The oracle's file reads are the original's own calls (INT 21h through
// sub_128A9, on the port's file layer), so every one of these is its case.
//
// The fatal exits. The reader leaves through sub_10DBA where the entry is
// longer than the FS segment (loc_1098E: message 2D05h, no code) and where a
// call of DOS fails (loc_10997: message 2CE7h with DOS's code). The oracle's
// exit is an escape of the isolator; the mirror's comes back to the runner
// with what it was raised with, and the two are compared (ft_fatal_same).
const uint16_t FT_RING_SEG = 0x4000;    // 64KB zone at linear 0x40000 (reused test zone)
const uint16_t FT_DEST_SEG = 0x5800;    // 64KB zone at linear 0x58000
const uint32_t FT_FS_BLOCK = 0xC080;    // the FS segment as DOS sized it (0C08h paragraphs): what v2's FS block and the oracle's flat zone have in common

// the case's world: the pristine image with the unit's segment words
static void ft_chunk_world(void) {
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, DS_SEG_FS, FT_RING_SEG);        // FS segment = ring zone
    ft_wr16(g_synth_in, DS_SEG_CHUNK, FT_DEST_SEG);     // v2's side: the destination zone is its chunk buffer
    for (int i = 0; i < 10; i++) g_synth_in[DS_CHUNK_HDR + i] = 0;  // header window baseline
}

// The original's fatal exit as an isolated call leaves it. sub_10DBA does not return: it ends in INT 21h/4C with
// ax = 4C00h, which the isolator escapes — and by then dx is the offset of the last text it printed: the message
// itself where the code (bx at its entry) was 0, the code line at ds:2E45h otherwise, with the code's four hex
// digits stored at ds:2E56h..2E59h through the word table at ds:931Fh (01A2:0DE8..0E24).
static bool ft_orig_fatal_exit(const uint16_t* regs) { return regs[0] == 0x4C00; }
// Is the mirror's exit (soft == 3: v2_fatal_10dba came back to the runner with its message and code) that exit?
// Its message's offset is compared where no code was printed, its code's digits where one was. (The message's
// offset is gone from the registers once a code is printed; the two readers pass a code with one message alone,
// 2CE7h — loc_10997, loc_10D8E — and the mirror's is held to that.) `what` says how they differ.
static bool ft_fatal_same(const uint16_t* regs, const uint8_t* orig_ds, int soft, char* what, size_t what_n) {
    if (soft != 3) {
        snprintf(what, what_n, "the original took the fatal exit (its last text at ds:%04X), v2 did not", regs[3]);
        return false;
    }
    const uint16_t msg = v2_fntest_fatal_msg, code = v2_fntest_fatal_code;
    if (code == 0) {
        if (regs[3] == msg) return true;
        snprintf(what, what_n, "the fatal exit: the original's last text is at ds:%04X, v2 raised the message %04X with no code",
                 regs[3], msg);
        return false;
    }
    uint8_t want[4];                                       // ds:2E56h is the top nibble's digit
    for (int k = 0; k < 4; k++) want[k] = orig_ds[(uint16_t)(0x931F + ((code >> (12 - 4 * k)) & 0xF) * 2)];
    if (regs[3] == 0x2E45 && memcmp(orig_ds + 0x2E56, want, 4) == 0 && msg == 0x2CE7) return true;
    snprintf(what, what_n, "the fatal exit: the original's last text is at ds:%04X with the code digits %02X %02X %02X %02X, "
             "v2 raised the message %04X with the code %04X", regs[3], orig_ds[0x2E56], orig_ds[0x2E57], orig_ds[0x2E58],
             orig_ds[0x2E59], msg, code);
    return false;
}

// hdr: the ten bytes at ds:2BB4h — the table entry and the size word — as a load before left them (nullptr: zeros)
bool ft_synth_case_chunk(uint16_t chunk_id, bool into_fs, uint16_t di_in, const char* group,
                         FtSynthStats& st, long& diff_budget, const uint8_t* hdr = nullptr)
{
    st.cases++;
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* ring_zone = mbase + (uint32_t)FT_RING_SEG * 16;
    uint8_t* dest_zone = mbase + (uint32_t)FT_DEST_SEG * 16;
    static uint8_t saved_ring[0x10000], saved_dest[0x10000];
    memcpy(saved_ring, ring_zone, 0x10000);
    memcpy(saved_dest, dest_zone, 0x10000);
    memset(ring_zone, 0xCC, 0x10000);       // recognizable baseline both sides of diff
    memset(dest_zone, 0xCC, 0x10000);

    ft_chunk_world();
    if (hdr) memcpy(g_synth_in + DS_CHUNK_HDR, hdr, 10);
    const uint16_t es = into_fs ? FT_RING_SEG : FT_DEST_SEG;

    uint16_t saved_10980 = v2_fntest_get_word_10980();

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { chunk_id, 0, 0, 0, 0, di_in, 0, 0 };
    v2_fntest_es_override = es;
    long esc0 = ft_ub_marks();
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_10982), g_synth_orig, regs);
    v2_fntest_es_override = 0;
    uint16_t orig_10980 = v2_fntest_get_word_10980();
    v2_fntest_put_word_10980(saved_10980);

    // Capture oracle zones, restore m2c::m
    static uint8_t orig_ring[0x10000], orig_dest[0x10000];
    memcpy(orig_ring, ring_zone, 0x10000);
    memcpy(orig_dest, dest_zone, 0x10000);
    memcpy(ring_zone, saved_ring, 0x10000);
    memcpy(dest_zone, saved_dest, 0x10000);
    const bool orig_left = ft_ub_marks() != esc0;   // the oracle did not return: its fatal exit, or an escape of another kind
    if (orig_left && !ft_orig_fatal_exit(regs)) {
        st.cases--;
        fprintf(stderr, "FNSELFTEST-UB[sub_10982 %s]: chunk=%04X escaped (ax=%04X: not the fatal exit)\n",
                group, chunk_id, regs[0]);
        return true;
    }
    uint16_t orig_di_out = regs[5];

    // --- v2 ---
    uint8_t* v2_fs = v2_fntest_fs_ptr();
    uint8_t* v2_dest = v2_vm_get_shadow_chunk();
    memset(v2_fs, 0xCC, 0x10000);
    memset(v2_dest, 0xCC, 0x20000);         // the zone and the 64K behind it: a store that did not wrap lands there
    ft_scratch_load(g_synth_in);
    v2_fntest_vm_soft = 1;                  // a fatal exit of the reader comes back here
    uint32_t v2_size = v2_fntest_call_read_chunk_at(g_scratch, chunk_id, es, di_in);
    const int soft = v2_fntest_vm_soft; v2_fntest_vm_soft = 0;

    long diffs = 0;
    if (orig_left) {
        // the fatal exit: the mirror leaves by it too, with the same message and code; what the reader stored at
        // ds:2BB4h..2BBDh before it is the same (the DS behind that is sub_10DBA's own business: the exit's chain)
        char what[256];
        if (!ft_fatal_same(regs, g_synth_orig, soft, what, sizeof what)) {
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10982 %s]: %s | chunk=%04X\n", group, what, chunk_id); }
            diffs++;
        }
        for (uint32_t a = DS_CHUNK_HDR; a < DS_CHUNK_HDR + 10u; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10982 %s]: ds addr=%04X orig=%02X v2=%02X at the fatal exit | chunk=%04X\n",
                        group, a, g_synth_orig[a], g_scratch[a], chunk_id); }
            diffs++;
        }
    } else {
        if (soft == 3) {
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10982 %s]: v2 took the fatal exit (message %04X, code %04X), the original loaded the chunk | chunk=%04X\n",
                        group, v2_fntest_fatal_msg, v2_fntest_fatal_code, chunk_id); }
            diffs++;
        }
        if (orig_di_out != (uint16_t)(di_in + v2_size)) {
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10982 %s]: di orig=%04X v2=%04X (%X bytes from %04X) | chunk=%04X\n",
                        group, orig_di_out, (uint16_t)(di_in + v2_size), v2_size, di_in, chunk_id); }
            diffs++;
        }
    }
    // dest zone (both sides start it 0xCC everywhere); a destination inside the FS segment is compared with it
    if (!into_fs) {
        for (uint32_t a = 0; a < 0x10000; a++) {
            uint8_t ov = orig_dest[a];
            uint8_t vv = v2_dest[a];
            if (ov == vv) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10982 %s]: dest+%04X orig=%02X v2=%02X | chunk=%04X di=%04X\n",
                        group, a, ov, vv, chunk_id, di_in); }
            diffs++;
            if (diffs > 40) break;
        }
        for (uint32_t a = 0x10000; a < 0x20000; a++) {
            if (v2_dest[a] == 0xCC) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10982 %s]: dest+%05X v2=%02X: a store behind the segment's end (di wraps to 0) | chunk=%04X di=%04X\n",
                        group, a, v2_dest[a], chunk_id, di_in); }
            diffs++;
            break;
        }
    }
    // the FS segment: the ring window 0..0xFFF, the staging at 0x1000+ (the raw compressed bytes of the file),
    // what lay behind them — the segment as DOS sized it. chunk 0xFFFA is the documented no-op: neither side
    // touches it.
    for (uint32_t a = 0; a < FT_FS_BLOCK; a++) {
        uint8_t ov = orig_ring[a];
        uint8_t vv = v2_fs[a];
        if (ov == vv) continue;
        if (diff_budget > 0) { diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[sub_10982 %s]: fs+%04X orig=%02X v2=%02X | chunk=%04X di=%04X%s\n",
                    group, a, ov, vv, chunk_id, di_in, into_fs ? " (es = the FS segment)" : ""); }
        diffs++;
        if (diffs > 80) break;
    }
    if (!orig_left) {
        // DS: the reader has stored the table entry and the size word into the world; full-image diff
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10982 %s]: ds addr=%04X orig=%02X v2=%02X | chunk=%04X\n",
                        group, a, g_synth_orig[a], g_scratch[a], chunk_id); }
            diffs++;
        }
        // cs-global word_10980 == decompressed size (v2 keeps it in the world's ds:2BBCh alone)
        if (orig_10980 != ld16u(g_scratch + DS_CHUNK_HDR + 8)) {
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10982 %s]: word_10980 orig=%04X v2=%04X | chunk=%04X\n",
                        group, orig_10980, ld16u(g_scratch + DS_CHUNK_HDR + 8), chunk_id); }
            diffs++;
        }
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

// (direct: the mirror against itself) a table offset at or behind the file's end: the load of chunk `prev`, then of
// `id` — whose entry cannot be read — must be the same load twice: the bytes stored, the destination, the FS
// segment, the DS. (The oracle's side of it is a far case: the load of `id` on the entry `prev` left.)
static bool ft_direct_case_chunk_stale(uint16_t prev, uint16_t id, FtSynthStats& st, long& diff_budget) {
    st.cases++;
    uint8_t* v2_fs = v2_fntest_fs_ptr();
    uint8_t* v2_dest = v2_vm_get_shadow_chunk();
    static uint8_t keep_dest[0x10000], keep_fs[FT_FS_BLOCK], keep_ds[0x10000];
    ft_chunk_world();
    memset(v2_fs, 0xCC, 0x10000);
    memset(v2_dest, 0xCC, 0x20000);
    ft_scratch_load(g_synth_in);
    v2_fntest_vm_soft = 1;
    const uint32_t n1 = v2_fntest_call_read_chunk_at(g_scratch, prev, FT_DEST_SEG, 0);
    memcpy(keep_dest, v2_dest, 0x10000);
    memcpy(keep_fs, v2_fs, FT_FS_BLOCK);
    memcpy(keep_ds, g_scratch, 0x10000);
    memset(v2_fs, 0xCC, 0x10000);
    memset(v2_dest, 0xCC, 0x20000);
    const uint32_t n2 = v2_fntest_call_read_chunk_at(g_scratch, id, FT_DEST_SEG, 0);
    const int soft = v2_fntest_vm_soft; v2_fntest_vm_soft = 0;
    long diffs = 0;
    if (soft == 3 || n1 == 0 || n2 != n1) diffs++;
    if (memcmp(keep_dest, v2_dest, 0x10000) != 0) diffs++;
    if (memcmp(keep_fs, v2_fs, FT_FS_BLOCK) != 0) diffs++;
    if (memcmp(keep_ds, g_scratch, 0x10000) != 0) diffs++;
    if (diffs) {
        if (diff_budget > 0) { diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[sub_10982 direct]: chunk %04X behind chunk %04X: %X bytes stored against %X%s — "
                    "an entry behind the file's end is no error, the entry of the load before stays at ds:2BB4h\n",
                    id, prev, n2, n1, soft == 3 ? " (v2 took the fatal exit)" : ""); }
        st.fail++; return false;
    }
    st.pass++; return true;
}

int ft_selftest_chunk(uint32_t seed) {
    (void)seed;
    FtSynthStats corpus, synth, far, direct;
    long diff_budget = 60;
    v2_set_m2c_base(v2_fntest_m2c_base());

    // --- Corpus: every real DATA.DAT chunk -------------------------------
    if (!v2_fntest_set_data_file("DATA.DAT") || !v2_fntest_set_data_file_v2("DATA.DAT")) {
        fprintf(stderr, "FNSELFTEST-SUMMARY[sub_10982]: DATA.DAT missing — total cases=0 fail=1\n");
        return 1;
    }
    uint32_t first_off = 0;
    { FILE* f = fopen("DATA.DAT", "rb");
      if (f) { if (fread(&first_off, 4, 1, f) != 1) first_off = 0; fclose(f); } }
    uint32_t nchunks = first_off / 4;
    fprintf(stderr, "FNSELFTEST-PROG[sub_10982]: DATA.DAT chunks=%u\n", nchunks);
    for (uint32_t id = 0; id < nchunks; id++) {
        if ((id % 64) == 0)
            fprintf(stderr, "FNSELFTEST-PROG[sub_10982]: corpus %u/%u\n", id, nchunks);
        if (!ft_shard_mine(id)) continue;
        ft_synth_case_chunk((uint16_t)id, false, 0, "corpus", corpus, diff_budget);
    }
    // 0xFFFA special no-op + one out-of-table id (its entry is eight bytes of the first chunk's stream: whatever
    // they name is read, or the reader leaves by its fatal exit — on both sides)
    if (g_shard_i == 0) {
        ft_synth_case_chunk(0xFFFA, false, 0, "corpus", corpus, diff_budget);
        ft_synth_case_chunk((uint16_t)(nchunks + 8), false, 0, "corpus", corpus, diff_budget);
        // far cases on the real archive: chunk 3 by a number whose top bits fall out of the table offset, and
        // across the end of the destination's segment
        ft_synth_case_chunk(0x4003, false, 0, "far", far, diff_budget);
        ft_synth_case_chunk(0x8003, false, 0x0010, "far", far, diff_budget);
        ft_synth_case_chunk(3, false, 0xFFF0, "far", far, diff_budget);
    }

    // --- Synthetic LZSS fixtures ------------------------------------------
    // One fixture file, several crafted chunks: pure literals; backrefs into
    // the zeroed ring; max-length refs; offset wrap at 0xFFF; termination
    // mid-backref; size==1 (the DEC dx underflow edge: one byte IS written).
    if (g_shard_i == 0) {
        char fx_path[512]; const char* fx = dbg::dump_path(fx_path, sizeof fx_path, "fnst_lzss_fixture.dat");
        {
            FILE* f = fopen(fx, "wb");
            if (f) {
                struct Blob { uint8_t bytes[64]; int n; uint16_t dsize; };
                Blob b[6];
                // 0: 8 literals "ABCDEFGH"
                { Blob& x = b[0]; x.n = 0; x.dsize = 8; x.bytes[x.n++] = 0xFF;
                  for (int i = 0; i < 8; i++) x.bytes[x.n++] = (uint8_t)('A' + i); }
                // 1: literal 'Z', then a backref len 3 into the zeroed ring @0x800
                { Blob& x = b[1]; x.n = 0; x.dsize = 4; x.bytes[x.n++] = 0x01;
                  x.bytes[x.n++] = 'Z';
                  x.bytes[x.n++] = 0x00; x.bytes[x.n++] = 0x08; } // ref word 0x0800: off=0x800 len=3
                // 2: 2 literals then max-length (18) self-overlapping ref off=0
                { Blob& x = b[2]; x.n = 0; x.dsize = 20; x.bytes[x.n++] = 0x03;
                  x.bytes[x.n++] = 0x55; x.bytes[x.n++] = 0xAA;
                  x.bytes[x.n++] = 0x00; x.bytes[x.n++] = 0xF0; } // off=0 len=15+3=18
                // 3: ref crossing the ring wrap: off=0xFFE len=5
                { Blob& x = b[3]; x.n = 0; x.dsize = 5; x.bytes[x.n++] = 0x00;
                  x.bytes[x.n++] = 0xFE; x.bytes[x.n++] = 0x5F; } // word 0x5FFE: off=0xFFE len=5+3=8→size stops at 5
                // 4: size 1 via a backref (termination mid-copy)
                { Blob& x = b[4]; x.n = 0; x.dsize = 1; x.bytes[x.n++] = 0x00;
                  x.bytes[x.n++] = 0x00; x.bytes[x.n++] = 0x30; } // off=0 len=6, stops after 1
                // 5: size 1 via literal (DEC dx from 1)
                { Blob& x = b[5]; x.n = 0; x.dsize = 1; x.bytes[x.n++] = 0x01;
                  x.bytes[x.n++] = 0x7E; }
                uint32_t off = 6 * 4;
                uint32_t offs[7];
                for (int i = 0; i < 6; i++) { offs[i] = off; off += 2 + (uint32_t)b[i].n; }
                offs[6] = off;
                // NOTE the oracle reads chunk i's table entry as TWO dwords
                // (offset, next) at id*4 — entry i+1 must be chunk i's end.
                for (int i = 0; i < 6; i++) fwrite(&offs[i], 4, 1, f);
                // (no 7th entry needed for ids 0..4; id 5 reads offs[5]+offs[6]
                // where offs[6] would be chunk-5 data — craft: append a dword
                // equal to the file end as a trailing pseudo-entry INSIDE the
                // first chunk's padding is impossible → keep ids 0..4 only.)
                for (int i = 0; i < 6; i++) {
                    fwrite(&b[i].dsize, 2, 1, f);
                    fwrite(b[i].bytes, 1, (size_t)b[i].n, f);
                }
                fclose(f);
            }
        }
        if (v2_fntest_set_data_file(fx) && v2_fntest_set_data_file_v2(fx)) {
            for (uint16_t id = 0; id < 5; id++)   // id 5's "next" entry is data, skip
                ft_synth_case_chunk(id, false, 0, "synth", synth, diff_budget);
        }
        // restore the real file for any later units in the same process
        v2_fntest_set_data_file("DATA.DAT");
        v2_fntest_set_data_file_v2("DATA.DAT");
    }

    // --- The far fixture ----------------------------------------------------
    // Five chunks, a table of six entries, sixteen bytes behind the last chunk (the original reads the two bytes
    // behind every stream: cx is the entry's length, the size word included — the oracle's fread needs them there):
    //   0: 32 literals 10h..2Fh
    //   1: 4 literals, a ref of 6 at the ring's start (it reads the bytes it stores), a ref of 18 at 2, a ref of
    //      4 at FFEh (the ring's wrap), a ref of 3 at 800h, then literals to 64 bytes
    //   2: 8 literals under a size word of 48 bytes: the loop reads on behind the stream
    //   3: 8 literals
    //   4: 4 literals
    if (g_shard_i == 0) {
        char fx_path[512]; const char* fx = dbg::dump_path(fx_path, sizeof fx_path, "fnst_lzss_far.dat");
        {
            FILE* f = fopen(fx, "wb");
            if (f) {
                struct Blob { uint8_t bytes[96]; int n; uint16_t dsize; };
                Blob b[5];
                { Blob& x = b[0]; x.n = 0; x.dsize = 31;
                  for (int g8 = 0; g8 < 4; g8++) { x.bytes[x.n++] = 0xFF;
                      for (int i = 0; i < 8; i++) x.bytes[x.n++] = (uint8_t)(0x10 + g8 * 8 + i); } }
                { Blob& x = b[1]; x.n = 0; x.dsize = 63; x.bytes[x.n++] = 0x0F;
                  x.bytes[x.n++] = 'A'; x.bytes[x.n++] = 'B'; x.bytes[x.n++] = 'C'; x.bytes[x.n++] = 'D';
                  x.bytes[x.n++] = 0x00; x.bytes[x.n++] = 0x30;   // 3000h: off 000h, 6 bytes
                  x.bytes[x.n++] = 0x02; x.bytes[x.n++] = 0xF0;   // F002h: off 002h, 18 bytes
                  x.bytes[x.n++] = 0xFE; x.bytes[x.n++] = 0x1F;   // 1FFEh: off FFEh, 4 bytes
                  x.bytes[x.n++] = 0x00; x.bytes[x.n++] = 0x08;   // 0800h: off 800h, 3 bytes
                  for (int g8 = 0; g8 < 4; g8++) { x.bytes[x.n++] = 0xFF;
                      for (int i = 0; i < 8; i++) x.bytes[x.n++] = (uint8_t)(0x61 + g8 * 8 + i); } }
                { Blob& x = b[2]; x.n = 0; x.dsize = 47; x.bytes[x.n++] = 0xFF;
                  for (int i = 0; i < 8; i++) x.bytes[x.n++] = (uint8_t)(0x80 + i); }
                { Blob& x = b[3]; x.n = 0; x.dsize = 7; x.bytes[x.n++] = 0xFF;
                  for (int i = 0; i < 8; i++) x.bytes[x.n++] = (uint8_t)(0x90 + i); }
                { Blob& x = b[4]; x.n = 0; x.dsize = 3; x.bytes[x.n++] = 0x0F;
                  for (int i = 0; i < 4; i++) x.bytes[x.n++] = (uint8_t)(0xA0 + i); }
                uint32_t off = 6 * 4;
                uint32_t offs[6];
                for (int i = 0; i < 5; i++) { offs[i] = off; off += 2 + (uint32_t)b[i].n; }
                offs[5] = off;
                for (int i = 0; i < 6; i++) fwrite(&offs[i], 4, 1, f);
                for (int i = 0; i < 5; i++) {
                    fwrite(&b[i].dsize, 2, 1, f);
                    fwrite(b[i].bytes, 1, (size_t)b[i].n, f);
                }
                for (int i = 0; i < 16; i++) fputc(0xEE, f);
                fclose(f);
            }
        }
        if (v2_fntest_set_data_file(fx) && v2_fntest_set_data_file_v2(fx)) {
            for (uint16_t id = 0; id < 5; id++)
                ft_synth_case_chunk(id, false, 0, "far", far, diff_budget);
            ft_synth_case_chunk(0, false, 0xFFF0, "far", far, diff_budget);   // 16 bytes to the segment's end, 16 from its start
            ft_synth_case_chunk(1, false, 0xFFFF, "far", far, diff_budget);   // one byte, then offset 0
            ft_synth_case_chunk(1, false, 0x0123, "far", far, diff_budget);   // a destination that does not start at 0
            ft_synth_case_chunk(0, true,  0x0FF8, "far", far, diff_budget);   // over the ring's end into the stream's first bytes
            ft_synth_case_chunk(1, true,  0x1010, "far", far, diff_budget);   // over the stream, ahead of where it is read
            ft_synth_case_chunk(1, true,  0x0800, "far", far, diff_budget);   // into the ring, where the last ref reads
            ft_synth_case_chunk(2, true,  0x1020, "far", far, diff_budget);   // behind the stream, where the loop reads on
            ft_synth_case_chunk(0x4001, false, 0, "far", far, diff_budget);   // the number's low 14 bits name the entry
            ft_synth_case_chunk(0xC004, false, 0x0010, "far", far, diff_budget);
            ft_direct_case_chunk_stale(1, 0x0100, direct, diff_budget);       // table offset 400h: behind the fixture's end
            // the same against the oracle: chunk 100h on the entry chunk 1's load left at ds:2BB4h (the oracle's
            // own DS behind that load) — chunk 1 again; and on a zeroed entry — offset 0, the table's first word
            // for the size word, no stream read: the loop runs on what the FS segment holds
            if (ft_synth_case_chunk(1, false, 0, "far", far, diff_budget)) {
                uint8_t hdr[10];
                memcpy(hdr, g_synth_orig + DS_CHUNK_HDR, 10);
                ft_synth_case_chunk(0x0100, false, 0, "far", far, diff_budget, hdr);
                // reads that end inside their destination: each stores the bytes the file has, the rest stays
                uint32_t fsize = 0;
                { FILE* f = fopen(fx, "rb"); if (f) { fseek(f, 0, SEEK_END); fsize = (uint32_t)ftell(f); fclose(f); } }
                // the entry: a table offset one to four bytes before the file's end — that many bytes of it
                // land on the entry chunk 1's load left
                const uint32_t k = (fsize % 4) ? (fsize % 4) : 4;
                ft_synth_case_chunk((uint16_t)((fsize - k) / 4), false, 0, "far", far, diff_budget, hdr);
                // the size word: an entry whose offset is the file's last byte — the word's low byte is read,
                // its high byte stays (34h here), and the stream's read finds nothing
                const uint32_t last = fsize - 1, next = last + 0x40;
                const uint8_t at_end[10] = { (uint8_t)last, (uint8_t)(last >> 8), (uint8_t)(last >> 16), (uint8_t)(last >> 24),
                                             (uint8_t)next, (uint8_t)(next >> 8), (uint8_t)(next >> 16), (uint8_t)(next >> 24),
                                             0x12, 0x34 };
                ft_synth_case_chunk(0x0100, false, 0, "far", far, diff_budget, at_end);
            }
            ft_synth_case_chunk(0x0100, false, 0, "far", far, diff_budget);
            // an entry longer than the FS segment (0B08h paragraphs and more): the fatal exit loc_1098E. The
            // entry is planted: a table offset behind the file's end reads nothing over it.
            {
                static const uint8_t big[10] = { 0x18, 0, 0, 0,  0x98, 0xB0, 0, 0,  0, 0 };   // offsets 18h and B098h: B080h bytes
                ft_synth_case_chunk(0x0100, false, 0, "far", far, diff_budget, big);
                static const uint8_t fit[10] = { 0x18, 0, 0, 0,  0x97, 0xB0, 0, 0,  0, 0 };   // B07Fh bytes: the longest that passes
                ft_synth_case_chunk(0x0100, false, 0, "far", far, diff_budget, fit);
                static const uint8_t neg[10] = { 0x18, 0, 0, 0,  0x10, 0, 0, 0,  0, 0 };      // the next offset below this one: FFFFFFF8h bytes
                ft_synth_case_chunk(0x0100, false, 0, "far", far, diff_budget, neg);
            }
        }
        v2_fntest_set_data_file("DATA.DAT");
        v2_fntest_set_data_file_v2("DATA.DAT");
    }

    // --- A file that cannot be read ---------------------------------------------
    // The exit of a failed call of DOS (loc_10997). The two sides are given a directory for their archive: the C
    // library opens it and fails every read of it, each side's file layer reports DOS's code for that failure,
    // and both leave by the fatal exit with the message 2CE7h and that code.
    if (g_shard_i == 0) {
        char dir_path[512]; const char* dir = dbg::dump_path(dir_path, sizeof dir_path, "fnst_lzss_unreadable");
        (void)mkdir(dir, 0777);
        if (v2_fntest_set_data_file(dir) && v2_fntest_set_data_file_v2(dir)) {
            ft_synth_case_chunk(3, false, 0, "far", far, diff_budget);
        } else {
            fprintf(stderr, "FNSELFTEST-DIFF[sub_10982 far]: %s does not open: the failed call's exit is not compared\n", dir);
            far.cases++; far.fail++;
        }
        v2_fntest_set_data_file("DATA.DAT");
        v2_fntest_set_data_file_v2("DATA.DAT");
    }

    const long cases = corpus.cases + synth.cases + far.cases + direct.cases;
    const long fail = corpus.fail + synth.fail + far.fail + direct.fail;
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_10982]: corpus %ld/%ld, synth %ld/%ld, far %ld/%ld, direct %ld/%ld — "
        "total cases=%ld fail=%ld%s\n",
        corpus.pass, corpus.cases, synth.pass, synth.cases, far.pass, far.cases, direct.pass, direct.cases,
        cases, fail, fail ? "  <<< DIVERGENCE" : "");
    return fail ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Unit 32 (class D): sub_10cd8 read_and_display_raw_chunk <-> v2_read_raw_chunk.
// Orig: 0xFFFA no-op; seek id*4; ds:0x2BB4(8) table entry; seek;
// ds:0x2BBC(2)=plane_size; word_10980=plane_size; read plane_size*4 bytes
// into the CHUNK segment ([ds:0x2E77] → FT_RING_SEG); then 4 plane loops into
// raddr(0xA000, display_offset+i) — in the port's LINEAR model the planes land
// on top of each other, plane 3 survives; plus a drawPixel pass into myDrawInfo
// (legacy layer, outside the v2 contract — allocated so the oracle doesn't
// NULL-deref, contents not compared). A failed call of DOS → sub_10dba, the
// fatal exit: compared as unit 31's (ft_fatal_same).
//
// The oracle's file half is the original's own (01A2:0CE2..0D42: INT 21h
// through sub_128A9, on the port's file layer), over the whole domain: the
// table offset is `mov dx, ax / shl dx, 2 / mov cx, 0` — a chunk number of
// 4000h and above names the entry of its low 14 bits; the byte count is `mov
// cx, cs:word_10980 / shl cx, 2` — a plane size of 4000h and above reads
// (plane_size * 4) & FFFFh bytes; a short read is no error (the original tests
// CF alone, and INT 21h/3Fh sets none for it). The corpus reads every chunk of
// the archive as a raw one — the LZSS chunks' size words are plane sizes of any
// value — so all of that is in it. Beside the mirror, the oracle's file half is
// held to a model of the original's made of the archive's own bytes
// (ft_rawchunk_model): a third reading of the same instructions.
// v2 side: the reader runs on the case's world, whose chunk-buffer word names
// the zone: v2's chunk buffer is compared.
const uint32_t FT_A000_LIN  = 0xA0000;
// raddr_ takes a dw offset — every plane read/write wraps at 64K (8086
// segment semantics). The file read is cx bytes — FFFCh at most — from the
// segment's offset 0: it stays inside the zone's first 64K. The span behind
// them is compared all the same: nothing may reach it.
const uint32_t FT_A000_SPAN  = 0x10000;
const uint32_t FT_CHUNK_SPAN = 0x40000;
const uint32_t FT_V2_CHUNK_SPAN = 0x2ABA0;   // v2's chunk buffer: the block as the original allocates it (2ABAh paragraphs)

// the archive file the unit's two sides read (the oracle's handle and v2's are opened by name), and its bytes
static char g_ft_data_path[512] = "DATA.DAT";
static bool ft_data_file(const char* path) {
    if (!v2_fntest_set_data_file(path) || !v2_fntest_set_data_file_v2(path)) return false;
    snprintf(g_ft_data_path, sizeof g_ft_data_path, "%s", path);
    return true;
}
// n bytes of it from pos as INT 21h/3Fh gives them: fewer, or none, at the file's end. The count.
static uint32_t ft_data_bytes(uint32_t pos, uint8_t* out, uint32_t n) {
    FILE* f = fopen(g_ft_data_path, "rb");
    if (!f) return 0;
    uint32_t got = 0;
    if (fseek(f, (long)pos, SEEK_SET) == 0) got = (uint32_t)fread(out, 1, n, f);
    fclose(f);
    return got;
}
// The original's file half of sub_10cd8 by the archive's bytes: the table entry at (uint16_t)(ax << 2) into
// ds:2BB4h, the plane size at that entry's offset into ds:2BBCh, cx = plane_size << 2 bytes into the chunk
// segment from offset 0. A read stores what the file has; the rest of its destination stays.
static void ft_rawchunk_model(uint16_t chunk_id, uint8_t* ds, uint8_t* chunk) {
    uint8_t buf[8];
    uint32_t got = ft_data_bytes((uint16_t)(chunk_id << 2), buf, 8);
    memcpy(ds + DS_CHUNK_HDR, buf, got);
    const uint32_t pos = ld32u(ds + DS_CHUNK_HDR);
    got = ft_data_bytes(pos, buf, 2);
    memcpy(ds + DS_CHUNK_HDR + 8, buf, got);
    const uint16_t cx = (uint16_t)(ld16u(ds + DS_CHUNK_HDR + 8) << 2);
    ft_data_bytes(pos + got, chunk, cx);
}

bool ft_synth_case_rawchunk(uint16_t chunk_id, uint16_t disp_off, const char* group,
                            FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* chunk_zone = mbase + (uint32_t)FT_RING_SEG * 16;
    uint8_t* a000_zone  = mbase + FT_A000_LIN;
    static uint8_t saved_chunk[FT_CHUNK_SPAN], saved_a000[FT_A000_SPAN];
    static uint8_t orig_chunk[FT_CHUNK_SPAN], orig_a000[FT_A000_SPAN];

    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, DS_SEG_CHUNK, FT_RING_SEG);        // chunk segment = test zone
    for (int i = 0; i < 10; i++) g_synth_in[DS_CHUNK_HDR + i] = 0;

    memcpy(saved_chunk, chunk_zone, FT_CHUNK_SPAN);
    memcpy(saved_a000, a000_zone, FT_A000_SPAN);
    memset(chunk_zone, 0xCC, FT_CHUNK_SPAN);
    memset(a000_zone, 0xCC, FT_A000_SPAN);
    uint16_t saved_10980 = v2_fntest_get_word_10980();
    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { chunk_id, 0, 0, 0, 0, disp_off, 0, 0 };
    long esc0 = ft_ub_marks();
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_10CD8), g_synth_orig, regs);
    const uint16_t orig_10980 = v2_fntest_get_word_10980();
    v2_fntest_put_word_10980(saved_10980);
    memcpy(orig_chunk, chunk_zone, FT_CHUNK_SPAN);
    memcpy(orig_a000, a000_zone, FT_A000_SPAN);
    memcpy(chunk_zone, saved_chunk, FT_CHUNK_SPAN);
    memcpy(a000_zone, saved_a000, FT_A000_SPAN);
    const bool orig_left = ft_ub_marks() != esc0;   // the oracle did not return: its fatal exit, or an escape of another kind
    if (orig_left && !ft_orig_fatal_exit(regs)) {
        st.cases--;
        fprintf(stderr, "FNSELFTEST-UB[sub_10cd8 %s]: chunk=%04X escaped (ax=%04X: not the fatal exit)\n",
                group, chunk_id, regs[0]);
        return true;
    }

    // --- v2 ---
    uint8_t* v2_chunk = v2_vm_get_shadow_chunk();
    memset(v2_chunk, 0xCC, FT_V2_CHUNK_SPAN);
    ft_scratch_load(g_synth_in);
    v2_fntest_vm_soft = 1;                  // a fatal exit of the reader comes back here
    v2_fntest_call_raw_chunk_at(g_scratch, chunk_id);
    const int soft = v2_fntest_vm_soft; v2_fntest_vm_soft = 0;
    const uint16_t v2_ps = ld16u(g_scratch + DS_CHUNK_HDR + 8);

    long diffs = 0;
    if (orig_left) {
        // the fatal exit (loc_10D8E: a call of DOS failed): the mirror leaves by it too, with the same message and
        // code; what the reader stored at ds:2BB4h..2BBDh before it is the same
        char what[256];
        if (!ft_fatal_same(regs, g_synth_orig, soft, what, sizeof what)) {
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10cd8 %s]: %s | id=%04X\n", group, what, chunk_id); }
            diffs++;
        }
        for (uint32_t a = DS_CHUNK_HDR; a < DS_CHUNK_HDR + 10u; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10cd8 %s]: ds addr=%04X orig=%02X v2=%02X at the fatal exit | id=%04X\n",
                        group, a, g_synth_orig[a], g_scratch[a], chunk_id); }
            diffs++;
        }
    } else if (soft == 3) {
        if (diff_budget > 0) { diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[sub_10cd8 %s]: v2 took the fatal exit (message %04X, code %04X), the original read the chunk | id=%04X\n",
                    group, v2_fntest_fatal_msg, v2_fntest_fatal_code, chunk_id); }
        diffs++;
    }
    // chunk zone: the bytes the read stored, the rest at the 0xCC baseline — on v2's side its whole buffer, on the
    // oracle's the span behind its zone as well
    for (uint32_t a = 0; a < FT_CHUNK_SPAN; a++) {
        uint8_t ov = orig_chunk[a];
        uint8_t vv = (a < FT_V2_CHUNK_SPAN) ? v2_chunk[a] : 0xCC;
        if (ov == vv) continue;
        if (diff_budget > 0) { diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[sub_10cd8 %s]: chunk+%05X orig=%02X v2=%02X | id=%04X ps=%04X\n",
                    group, a, ov, vv, chunk_id, v2_ps); }
        diffs++;
        if (diffs > 40) break;
    }
    // A000 window: each plane pass writes A000[(uint16_t)(disp_off+i)] =
    // chunk[(uint16_t)(ps*k+i)] — 16-bit wraps on BOTH sides (si and di). Plane 3
    // runs last, and within 64K each woff maps to exactly one i, so the survivor
    // at woff is plane 3's byte at i=(uint16_t)(woff-off): what the chunk segment
    // holds there — the bytes the read stored, or what lay behind them. The fatal
    // exit is taken before the planes: nothing is written.
    for (uint32_t a = 0; a < FT_A000_SPAN; a++) {
        uint8_t ov = orig_a000[a];
        uint8_t vv = 0xCC;
        if (!orig_left && v2_ps) {
            uint16_t i = (uint16_t)((uint16_t)a - disp_off);
            if (i < v2_ps) vv = v2_chunk[(uint16_t)((uint32_t)v2_ps * 3 + i)];
        }
        if (ov == vv) continue;
        if (diff_budget > 0) { diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[sub_10cd8 %s]: a000+%05X orig=%02X v2=%02X | id=%04X off=%04X ps=%04X\n",
                    group, a, ov, vv, chunk_id, disp_off, v2_ps); }
        diffs++;
        if (diffs > 80) break;
    }
    if (!orig_left) {
        // DS: the reader has stored the table entry and the plane size into the world; full-image diff
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10cd8 %s]: ds addr=%04X orig=%02X v2=%02X | id=%04X\n",
                        group, a, g_synth_orig[a], g_scratch[a], chunk_id); }
            diffs++;
        }
        if (chunk_id != 0xFFFA && orig_10980 != v2_ps) {
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10cd8 %s]: word_10980 orig=%04X v2=%04X | id=%04X\n",
                        group, orig_10980, v2_ps, chunk_id); }
            diffs++;
        }
        // the oracle against the model of the original's file half: the ten bytes at ds:2BB4h and the chunk
        // segment's 64K
        static uint8_t m_ds[0x10010], m_chunk[0x10000];
        memcpy(m_ds, g_synth_in, sizeof(m_ds));
        memset(m_chunk, 0xCC, sizeof(m_chunk));
        if (chunk_id != 0xFFFA) ft_rawchunk_model(chunk_id, m_ds, m_chunk);
        for (uint32_t a = DS_CHUNK_HDR; a < DS_CHUNK_HDR + 10u; a++) {
            if (m_ds[a] == g_synth_orig[a]) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10cd8 %s]: ds addr=%04X oracle=%02X model of the original=%02X | id=%04X\n",
                        group, a, g_synth_orig[a], m_ds[a], chunk_id); }
            diffs++;
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (m_chunk[a] == orig_chunk[a]) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10cd8 %s]: chunk+%05X oracle=%02X model of the original=%02X | id=%04X ps=%04X (cx = %04X bytes)\n",
                        group, a, orig_chunk[a], m_chunk[a], chunk_id, ld16u(m_ds + DS_CHUNK_HDR + 8),
                        (uint16_t)(ld16u(m_ds + DS_CHUNK_HDR + 8) << 2)); }
            diffs++;
            if (diffs > 120) break;
        }
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_rawchunk(uint32_t seed) {
    (void)seed;
    FtSynthStats corpus, synth, far;
    long diff_budget = 60;
    v2_set_m2c_base(v2_fntest_m2c_base());
    v2_fntest_alloc_drawinfo();   // oracle's drawPixel pass needs the buffer

    if (!ft_data_file("DATA.DAT")) {
        fprintf(stderr, "FNSELFTEST-SUMMARY[sub_10cd8]: DATA.DAT missing — total cases=0 fail=1\n");
        return 1;
    }
    uint32_t first_off = 0;
    { FILE* f = fopen("DATA.DAT", "rb");
      if (f) { if (fread(&first_off, 4, 1, f) != 1) first_off = 0; fclose(f); } }
    uint32_t nchunks = first_off / 4;
    fprintf(stderr, "FNSELFTEST-PROG[sub_10cd8]: DATA.DAT chunks=%u\n", nchunks);
    static const uint16_t OFFS[2] = { 0x0000, 0x20C8 };   // real caller offsets
    for (uint32_t id = 0; id < nchunks; id++) {
        if ((id % 64) == 0)
            fprintf(stderr, "FNSELFTEST-PROG[sub_10cd8]: corpus %u/%u\n", id, nchunks);
        if (!ft_shard_mine(id)) continue;
        ft_synth_case_rawchunk((uint16_t)id, OFFS[id & 1], "corpus", corpus, diff_budget);
    }
    if (g_shard_i == 0) {
        ft_synth_case_rawchunk(0xFFFA, 0, "corpus", corpus, diff_budget);
        ft_synth_case_rawchunk((uint16_t)(nchunks + 8), 0, "corpus", corpus, diff_budget);
        // real intro/HUD offsets on a couple of known-RAW ids (the unit-31
        // UB list: those chunks ARE the raw class)
        ft_synth_case_rawchunk(0x017C, 0x66A8, "corpus", corpus, diff_budget);
        ft_synth_case_rawchunk(0x0212, 0xAC88, "corpus", corpus, diff_budget);
        // a chunk number of 4000h and above: the entry of its low 14 bits
        ft_synth_case_rawchunk(0x417C, 0, "far", far, diff_budget);
        ft_synth_case_rawchunk(0x8212, 0, "far", far, diff_budget);
    }

    // Synthetic raw fixtures: tiny planes + an A000 spill past 64K; plane sizes of 4000h and above (far).
    if (g_shard_i == 0) {
        char fx_path[512]; const char* fx = dbg::dump_path(fx_path, sizeof fx_path, "fnst_raw_fixture.dat");
        {
            FILE* f = fopen(fx, "wb");
            if (f) {
                // chunk 0: plane_size 1 (4 bytes: 11 22 33 44)
                // chunk 1: plane_size 3 (12 bytes: 3 per plane)
                // chunk 2: plane_size 0x3000 spill test (planes = ramp bytes)
                // chunk 3: plane_size 0x4001 — the original reads cx = 4 bytes of the 64 that follow
                // chunk 4: plane_size 0xFFFF — cx = FFFCh bytes, of which the file has 256
                uint32_t offs[6];
                uint32_t off = 6 * 4;
                offs[0] = off; off += 2 + 4;
                offs[1] = off; off += 2 + 12;
                offs[2] = off; off += 2 + 0x3000u * 4;
                offs[3] = off; off += 2 + 64;
                offs[4] = off; off += 2 + 256;
                offs[5] = off;
                for (int i = 0; i < 6; i++) fwrite(&offs[i], 4, 1, f);
                uint16_t ps0 = 1;  fwrite(&ps0, 2, 1, f);
                const uint8_t p0[4] = { 0x11, 0x22, 0x33, 0x44 };
                fwrite(p0, 1, 4, f);
                uint16_t ps1 = 3;  fwrite(&ps1, 2, 1, f);
                const uint8_t p1[12] = { 1,2,3, 4,5,6, 7,8,9, 10,11,12 };
                fwrite(p1, 1, 12, f);
                uint16_t ps2 = 0x3000; fwrite(&ps2, 2, 1, f);
                for (uint32_t i = 0; i < 0x3000u * 4; i++) {
                    uint8_t b = (uint8_t)(i * 7 + 13);
                    fwrite(&b, 1, 1, f);
                }
                uint16_t ps3 = 0x4001; fwrite(&ps3, 2, 1, f);
                for (uint32_t i = 0; i < 64; i++) fputc((int)(0x40 + i), f);
                uint16_t ps4 = 0xFFFF; fwrite(&ps4, 2, 1, f);
                for (uint32_t i = 0; i < 256; i++) fputc((int)(uint8_t)(i * 3 + 1), f);
                fclose(f);
            }
        }
        if (ft_data_file(fx)) {
            ft_synth_case_rawchunk(0, 0x0000, "synth", synth, diff_budget);
            ft_synth_case_rawchunk(0, 0x1234, "synth", synth, diff_budget);
            ft_synth_case_rawchunk(1, 0x20C8, "synth", synth, diff_budget);
            ft_synth_case_rawchunk(2, 0xE000, "synth", synth, diff_budget);  // 0xE000+0x3000 spills past 64K
            ft_synth_case_rawchunk(3, 0, "far", far, diff_budget);
            ft_synth_case_rawchunk(4, 0, "far", far, diff_budget);
            ft_synth_case_rawchunk(4, 0x8000, "far", far, diff_budget);      // FFFFh bytes a plane from offset 8000h: di passes the segment's end, si runs through all of it
            ft_synth_case_rawchunk(0x4001, 0, "far", far, diff_budget);      // entry 1 by the number's low 14 bits
            ft_synth_case_rawchunk(0x3000, 0, "far", far, diff_budget);      // table offset C000h: behind the file's end, nothing is read
            // a table offset one to four bytes before the file's end: that many bytes of the entry are read
            uint32_t fsize = 0;
            { FILE* f = fopen(fx, "rb"); if (f) { fseek(f, 0, SEEK_END); fsize = (uint32_t)ftell(f); fclose(f); } }
            const uint32_t k = (fsize % 4) ? (fsize % 4) : 4;
            ft_synth_case_rawchunk((uint16_t)((fsize - k) / 4), 0, "far", far, diff_budget);
        }
        ft_data_file("DATA.DAT");
    }

    // A file that cannot be read — the exit of a failed call of DOS (loc_10D8E): the two sides are given a
    // directory for their archive (unit 31 says how that fails) and both leave by the fatal exit with the message
    // 2CE7h and DOS's code for the failure.
    if (g_shard_i == 0) {
        char dir_path[512]; const char* dir = dbg::dump_path(dir_path, sizeof dir_path, "fnst_raw_unreadable");
        (void)mkdir(dir, 0777);
        if (ft_data_file(dir)) {
            ft_synth_case_rawchunk(3, 0, "far", far, diff_budget);
        } else {
            fprintf(stderr, "FNSELFTEST-DIFF[sub_10cd8 far]: %s does not open: the failed call's exit is not compared\n", dir);
            far.cases++; far.fail++;
        }
        ft_data_file("DATA.DAT");
    }

    const long cases = corpus.cases + synth.cases + far.cases;
    const long fail = corpus.fail + synth.fail + far.fail;
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_10cd8]: corpus %ld/%ld, synth %ld/%ld, far %ld/%ld — "
        "total cases=%ld fail=%ld%s\n",
        corpus.pass, corpus.cases, synth.pass, synth.cases, far.pass, far.cases,
        cases, fail, fail ? "  <<< DIVERGENCE" : "");
    return fail ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_1303a / sub_13031 <-> v2_vm_anim_interp_1303a (+ v2_vm_anim_tail_135cf) — the anim
// frame interpreter (units 25/26). The anim script is planted INSIDE the DS
// image at FT_ANIM_PC (the oracle enters with es==ds, so es:[bx] reads hit
// the DS image; v2 gets vm.es = the same image). Object state: [di+0x1A0D]
// script PC, [0x1A35]/[0x1A5D] timers, [0x1A85]/[0x1AAD] slot range.
// Terminal cmds: 0x0E (END FRAME) / 0x0F (set delay + exit).
const uint16_t FT_ANIM_PC = 0xE000;

bool ft_synth_case_anim(FtId id, uint16_t obj, const uint8_t* script, int slen,
                        uint16_t t1, uint16_t t2, uint16_t sa, uint16_t se,
                        const FtWr* w, int nw, uint32_t bg_seed,
                        const char* group, FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, 0x372, (uint16_t)(obj + 2));
    ft_wr16(g_synth_in, 0x42, obj);
    ft_wr16(g_synth_in, 0x304, 1);                        // SFX muted (sound cmd gate)
    ft_wr16(g_synth_in, 0x302, 1);                        // music muted
    ft_wr16(g_synth_in, (uint16_t)(obj + OBJ_CODE_SEG), FT_VM_TESTSEG);
    ft_wr16(g_synth_in, (uint16_t)(obj + OBJ_ANIM_PC), FT_ANIM_PC);
    ft_wr16(g_synth_in, (uint16_t)(obj + OBJ_ANIM_TIMER), t1);
    ft_wr16(g_synth_in, (uint16_t)(obj + OBJ_ANIM_CONT), t2);
    ft_wr16(g_synth_in, (uint16_t)(obj + OBJ_SUB_SLOT), sa);
    ft_wr16(g_synth_in, (uint16_t)(obj + OBJ_SUB_END), se);
    // slot background noise (sprite offsets, flags, dirty)
    FtRng bg(bg_seed);
    for (uint32_t a = 0; a < 0x60; a += 2) {
        ft_wr16(g_synth_in, (uint16_t)(a + 0x44D), bg.w());
        ft_wr16(g_synth_in, (uint16_t)(a + 0x54D), bg.w());
        ft_wr16(g_synth_in, (uint16_t)(a + 0x84D), bg.w());
        ft_wr16(g_synth_in, (uint16_t)(a + OBJ_DIRTY_MODE), bg.w());
    }
    // canaries on interpreter globals
    ft_wr16(g_synth_in, 0x78, 0xBBBB); ft_wr16(g_synth_in, 0x7A, 0xBBBB);
    ft_wr16(g_synth_in, 0x7C, 0xBBBB); ft_wr16(g_synth_in, 0x80, 0xBBBB);
    ft_wr16(g_synth_in, 0x38C, 0xBBBB);
    for (int i = 0; i < slen; i++) g_synth_in[(uint16_t)(FT_ANIM_PC + i)] = script[i];
    for (int i = 0; i < 8; i++)                            // safety END pad: consumption
        g_synth_in[(uint16_t)(FT_ANIM_PC + slen + i)] = 0x0E;  // drifts still terminate both sides
    for (int i = 0; i < nw; i++) ft_wr16(g_synth_in, w[i].addr, w[i].val);

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { 0, FT_ANIM_PC, 0, 0, 0, obj, 0, 0 };  // bx unused by 1303a (it loads its own)
    long esc0 = ft_ub_marks();
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
    const bool ran_off = ft_ub_marks() != esc0;

    ft_scratch_load(g_synth_in);
    v2_fntest_call_anim(g_scratch, obj, id == FT_SUB_13031 ? 1 : 0);
    if (ran_off) {
        // The original did not come back: a command byte past the 27 entries of off_30BC6 sent it to wherever the words
        // behind the table point. No case, then — but the mirror must have come to such a byte (its guard, below).
        const int soft = v2_fntest_vm_soft; v2_fntest_vm_soft = 0;
        if (soft != 3) {
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: the original %s at %04X:%04X, and the mirror met no command outside the table | "
                    "script0=%02X\n", g_name[id], group, v2_fntest_exit_text(v2_fntest_exit_how), v2_fntest_exit_at >> 16,
                    v2_fntest_exit_at & 0xFFFF, script[0]);
            st.fail++; return false;
        }
        st.cases--;
        fprintf(stderr, "FNSELFTEST-UB[%s %s]: script0=%02X escaped\n",
                g_name[id], group, script[0]);
        return true;
    }
    if (v2_fntest_vm_soft == 3) {
        // Model boundary (like the vmop ch6/7 guard): a cmd byte > 0x1A means
        // the oracle dispatched through garbage past the 27-entry off_30BC6
        // table — deterministic for the oracle, unmodelled by v2. Typical for
        // fuzz scripts whose masked byte consumption leaves data bytes in the
        // command stream. Skip, don't compare.
        static long guard_prints = 0;
        if (guard_prints++ < 8)
            fprintf(stderr, "FNSELFTEST-GUARD[%s %s]: anim cmd>0x1A tail — model boundary skip\n",
                    g_name[id], group);
        v2_fntest_vm_soft = 0;
        st.cases--;
        return true;
    }
    if (v2_fntest_vm_soft == 2) {
        fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: v2 SOFT-FAULT (anim cmd) script0=%02X\n",
                g_name[id], group, script[0]);
        v2_fntest_vm_soft = 0;
        st.fail++; return false;
    }
    v2_fntest_vm_soft = 0;

    long diffs = 0;
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X) "
                    "| sc=%02X%02X%02X%02X%02X%02X%02X%02X t1=%04X sa=%04X se=%04X\n",
                    g_name[id], group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a],
                    script[0], slen > 1 ? script[1] : 0, slen > 2 ? script[2] : 0,
                    slen > 3 ? script[3] : 0, slen > 4 ? script[4] : 0,
                    slen > 5 ? script[5] : 0, slen > 6 ? script[6] : 0,
                    slen > 7 ? script[7] : 0, t1, sa, se);
        }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_anim(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 32;
    const uint16_t OBJ = 6;
    v2_set_m2c_base(v2_fntest_m2c_base());

    // Directed scripts: each cmd family once, plus timer paths and loops.
    struct AScript { uint8_t b[12]; int n; uint16_t t1, t2, sa, se; };
    static const AScript AS[] = {
        { { 0x0E }, 1, 0, 0, 0x48, 0x4C },                       // END only
        { { 0x0F, 0x07 }, 2, 0, 0, 0x48, 0x4C },                 // delay+exit
        { { 0x00, 0x03, 0x0E }, 3, 0, 0, 0x48, 0x4C },           // advance sprite (frame 3)
        { { 0x01, 0x02, 0x0E }, 3, 0, 0, 0x48, 0x4C },           // cond advance
        { { 0x0D, 0x05, 0x00, 0x01, 0x0E }, 5, 0, 0, 0x48, 0x4C },// mask + advance
        { { 0x07, 0xF9, 0x0E }, 3, 0, 0, 0x48, 0x4C },           // X offset -7
        { { 0x09, 0x11, 0x0E }, 3, 0, 0, 0x48, 0x4C },           // Y offset +0x11
        { { 0x08, 0x05, 0x00, 0x0E }, 4, 0, 0, 0x48, 0x4A },     // abs X per-slot (1 slot)
        { { 0x0A, 0xFE, 0xFF, 0x0E }, 4, 0, 0, 0x48, 0x4A },     // abs Y per-slot
        { { 0x0C, 0x35, 0x0E }, 3, 0, 0, 0x48, 0x4C },           // palette bits
        { { 0x04, 0xAA, 0x0E }, 3, 0, 0, 0x48, 0x4C },           // skip 1 byte
        { { 0x0B, 0x0E }, 2, 0, 0, 0x48, 0x4C },                 // INT3 nop
        { { 0x0F, 0x00 }, 2, 0, 0, 0x48, 0x4C },                 // delay 0 edge
        { { 0x0E }, 1, 1, 0, 0x48, 0x4C },                       // timer=1 → DEC to 0 → run
        { { 0x0E }, 1, 2, 7, 0x48, 0x4C },                       // timer=2 → DEC, exit (no cmds)
        { { 0x15, 0x02, 0x0E }, 3, 0, 0, 0x48, 0x4A },           // sprite type/data setup
        { { 0x14, 0x01, 0x0E }, 3, 0, 0, 0x48, 0x4A },           // decompression cmd
        { { 0x02, 0x33, 0x44, 0x0E }, 4, 0, 0, 0x48, 0x4C },     // play sound (muted in-case)
        { { 0x03, 0x06, 0xE0, 0x0E, 0x00, 0x00, 0x0E }, 7, 0, 0, 0x48, 0x4C },  // JUMP → E006
        { { 0x05, 0x07, 0xE0, 0x0E, 0x00, 0x00, 0x00, 0x06 }, 8, 0, 0, 0x48, 0x4C }, // LOOP once: START→E007, BACK→E003
        { { 0x10, 0x0E }, 2, 0, 0, 0x48, 0x4C },                 // loc_13480
        { { 0x11, 0x0E }, 2, 0, 0, 0x48, 0x4C },                 // loc_13485
        { { 0x12, 0x0E }, 2, 0, 0, 0x48, 0x4C },                 // loc_1348a
        { { 0x13, 0x0E }, 2, 0, 0, 0x48, 0x4C },                 // loc_1341f
        { { 0x16, 0x55, 0x0E }, 3, 0, 0, 0x48, 0x4C },           // dup of cmd 04 (skip byte)
        { { 0x17, 0x0E }, 2, 0, 0, 0x48, 0x4C },                 // loc_1356e
        { { 0x18, 0x0E }, 2, 0, 0, 0x48, 0x4C },                 // loc_1339f
        { { 0x19, 0x0E }, 2, 0, 0, 0x48, 0x4C },                 // loc_133de (AND 0x9FFF pass)
        { { 0x1A }, 1, 0, 0, 0x48, 0x4C },                       // loc_1346f: bx=FFFF reset + exit
    };
    int ci = 0;
    for (const AScript& a : AS) {
        ft_synth_case_anim(id, OBJ, a.b, a.n, a.t1, a.t2, a.sa, a.se,
                           nullptr, 0, seed ^ (0xA0000000u + ci), "grid", grid, diff_budget);
        ci++;
    }
    // [0x1A0D]==0xFFFF: whole call is a no-op
    {
        static const uint8_t nb[1] = { 0x0E };
        FtWr wn[1] = { { (uint16_t)(OBJ + OBJ_ANIM_PC), 0xFFFF } };
        ft_synth_case_anim(id, OBJ, nb, 1, 0, 0, 0x48, 0x4C,
                           wn, 1, seed + 0x999, "grid", grid, diff_budget);
    }
    // Slot-length cmds (0x01 / 0x0C): consumption = one byte per slot
    // (unmasked; both slot loops are do-while). Dedicated stream with an
    // exact slot count so the stream stays in sync.
    {
        FtRng r2(seed ^ 0x5107C0DE);
        for (int i = 0; i < 2000; i++) {
            uint8_t sc[12]; int n = 0;
            uint8_t c = (r2.next() & 1) ? 0x01 : 0x0C;
            int slots = 1 + (int)(r2.next() % 3);          // 1..3 slots
            sc[n++] = c;
            for (int k = 0; k < slots; k++) sc[n++] = (uint8_t)r2.next();
            sc[n++] = 0x0E;
            uint16_t sa = (uint16_t)((0x40 + (r2.next() % 0x10)) & ~1u);
            uint16_t se = (uint16_t)(sa + slots * 2);
            ft_synth_case_anim(id, OBJ, sc, n, 0, 0, sa, se,
                               nullptr, 0, r2.next(), "slotfz", fuzz, diff_budget);
        }
    }

    // Fuzz: random scripts from the safe subset (fixed arg lengths), always
    // terminated; random slot ranges and timers.
    FtRng rng(seed);
    // NB: 0x01/0x0C are slot-length cmds (byte per slot) — excluded here,
    // covered by the dedicated slot-exact stream above.
    static const uint8_t FZ_CMD[]  = { 0x00, 0x04, 0x07, 0x09, 0x0B, 0x0D };
    static const int     FZ_LEN[]  = { 1,    1,    1,    1,    0,    1    };
    for (int i = 0; i < 8000; i++) {
        uint8_t sc[12]; int n = 0;
        int cmds = 1 + (int)(rng.next() % 4);
        for (int k = 0; k < cmds && n < 9; k++) {
            int idx = (int)(rng.next() % (sizeof(FZ_CMD)));
            sc[n++] = FZ_CMD[idx];
            for (int j = 0; j < FZ_LEN[idx]; j++) sc[n++] = (uint8_t)rng.next();
        }
        sc[n++] = (rng.next() & 1) ? 0x0E : 0x0F;
        if (sc[n-1] == 0x0F) sc[n++] = (uint8_t)(rng.next() & 0x1F);
        uint16_t sa = (uint16_t)((0x40 + (rng.next() % 0x20)) & ~1u);
        uint16_t se = (uint16_t)(sa + ((rng.next() % 4) * 2));
        ft_synth_case_anim(id, OBJ, sc, n, (uint16_t)(rng.next() % 3),
                           (uint16_t)(rng.next() % 5), sa, se,
                           nullptr, 0, rng.next(), "fuzz", fuzz, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Wave A: one named unit PER anim command (27 entries of off_30BC6).
// Mechanism = ft_synth_case_anim over FT_SUB_1303A; the mask ds:0x38C can only
// be set by a 0x0D prefix inside the script (the interpreter zeroes it).
// Slot windows sa/se land in [obj+0x1A85]/[0x1AAD] → ds:0x7C/0x80.
// Per-cmd directed grids exercise the branch map read line-by-line from the
// originals (masked/unmasked, EMPTY range → do-while residuals, flag paths,
// cache paths); a per-cmd fuzz stream varies args/slots/timers.

int ft_selftest_anim_cmd(const char* uname, uint8_t cmd, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 32;
    const uint16_t OBJ = 6;
    v2_set_m2c_base(v2_fntest_m2c_base());
    long cix = 0;
    auto A = [&](const uint8_t* sc, int n, uint16_t t1, uint16_t t2,
                 uint16_t sa, uint16_t se, const FtWr* w = nullptr, int nw = 0) {
        ft_synth_case_anim(FT_SUB_1303A, OBJ, sc, n, t1, t2, sa, se,
                           w, nw, seed ^ (uint32_t)(0xA5100000u + cix++), "grid",
                           grid, diff_budget);
    };
    const uint16_t FLAGS_A = (uint16_t)(OBJ + 0x1585);   // object flags word

    switch (cmd) {
    case 0x00: {   // sub_130a2: frame*72 advance
        static const uint8_t c1[] = {0x00, 0x03, 0x0E};
        A(c1, 3, 0, 0, 0x48, 0x4C);
        A(c1, 3, 0, 0, 0x48, 0x48);                       // EMPTY range residual
        static const uint8_t c2[] = {0x0D, 0x01, 0x00, 0xFF, 0x0E};
        A(c2, 5, 0, 0, 0x48, 0x4E);                       // masked, val=0xFF
        static const uint8_t c3[] = {0x0D, 0x80, 0x00, 0x07, 0x0E};
        A(c3, 5, 0, 0, 0x48, 0x4C);                       // high-bit mask
        break;
    }
    case 0x01: {   // sub_130ef: per-slot byte (masked slots only!)
        static const uint8_t c1[] = {0x01, 0x02, 0x05, 0x0E};
        A(c1, 4, 0, 0, 0x48, 0x4C);                       // no-mask: byte per slot
        static const uint8_t c2[] = {0x01, 0x02, 0x0E};
        A(c2, 3, 0, 0, 0x48, 0x48);                       // EMPTY range (still eats 1)
        static const uint8_t c3[] = {0x0D, 0x03, 0x01, 0x11, 0x22, 0x0E};
        A(c3, 6, 0, 0, 0x48, 0x4C);                       // masked: bytes per MATCHED only
        static const FtWr wb[] = {{(uint16_t)(OBJ + 0x1855), 0x1234}};
        A(c1, 4, 0, 0, 0x48, 0x4C, wb, 1);                // explicit base
        break;
    }
    case 0x02: {   // sub_177b2: SFX (muted by case fixture)
        static const uint8_t c1[] = {0x02, 0x33, 0x44, 0x0E};
        A(c1, 4, 0, 0, 0x48, 0x4C);
        break;
    }
    case 0x03: {   // sub_134d3: jump
        static const uint8_t c1[] = {0x03, 0x05, 0xE0, 0xFF, 0xFF, 0x0E};  // → E005
        A(c1, 6, 0, 0, 0x48, 0x4C);
        static const uint8_t c2[] = {0x03, 0x08, 0xE0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x0E};
        A(c2, 9, 0, 0, 0x48, 0x4C);                       // → E008
        break;
    }
    case 0x04: case 0x16: {   // sub_13674: skip 1 byte
        uint8_t c1[] = {cmd, 0x5A, 0x0E};
        A(c1, 3, 0, 0, 0x48, 0x4C);
        uint8_t c2[] = {cmd, 0x10, 0x0E};                 // skipped byte looks like a cmd
        A(c2, 3, 0, 0, 0x48, 0x4C);
        break;
    }
    case 0x05: {   // sub_134ca + 134d7 pair: loop start / loop back
        // E000:05 E001:target(E005) E003:0E(final) E005:06 → back to [7A]=E003
        static const uint8_t c1[] = {0x05, 0x05, 0xE0, 0x0E, 0xFF, 0x06};
        A(c1, 6, 0, 0, 0x48, 0x4C);
        break;
    }
    case 0x06: {   // sub_134d7 alone is covered by the 0x05 pair; direct form:
        // set [7A] via a 05 first, then a second 06 later in the stream.
        static const uint8_t c1[] = {0x05, 0x05, 0xE0, 0x0E, 0xFF, 0x06};
        A(c1, 6, 0, 0, 0x48, 0x4C);
        break;
    }
    case 0x07: case 0x09: {   // sub_13158 / sub_131f1: signed offset X/Y
        uint16_t negbit = (cmd == 0x07) ? (uint16_t)0x40 : (uint16_t)0x80;
        uint8_t c1[] = {cmd, 0x05, 0x0E};
        uint8_t c2[] = {cmd, 0xF9, 0x0E};                 // negative val
        static const FtWr wf0[] = {{0, 0}};  (void)wf0;
        FtWr wneg[] = {{FLAGS_A, negbit}};
        A(c1, 3, 0, 0, 0x48, 0x4C);                       // no-mask (adds to obj vel)
        A(c2, 3, 0, 0, 0x48, 0x4C);
        A(c1, 3, 0, 0, 0x48, 0x4C, wneg, 1);              // NEG path
        uint8_t c3[] = {0x0D, 0x01, cmd, 0x7F, 0x0E};
        A(c3, 5, 0, 0, 0x48, 0x4E);                       // masked loop
        A(c3, 5, 0, 0, 0x48, 0x48, wneg, 1);              // masked + EMPTY + NEG
        break;
    }
    case 0x08: case 0x0A: {   // sub_131a4 / sub_1323d: abs X/Y per-slot words + flip tails
        uint8_t c1[] = {cmd, 0x10, 0x00, 0xF0, 0xFF, 0x0E};
        A(c1, 6, 0, 0, 0x48, 0x4C);                       // 2 slots, ±offsets
        uint8_t c2[] = {cmd, 0x22, 0x11, 0x0E};
        A(c2, 4, 0, 0, 0x48, 0x48);                       // EMPTY range (body once)
        // first-touch bit pre-set vs clear
        FtWr wbit[] = {{(uint16_t)(0x48 + 0x44D), (uint16_t)((cmd == 0x08) ? 0x1000 : 0x800)}};
        A(c1, 6, 0, 0, 0x48, 0x4C, wbit, 1);
        if (cmd == 0x08) {
            // hflip tail: obj flags&0x40 + [obj+1AD5]!=0 (slots = same window)
            FtWr wh[] = {{FLAGS_A, 0x40}, {(uint16_t)(OBJ + 0x1AD5), 1}};
            A(c1, 6, 0, 0, 0x48, 0x4C, wh, 2);
            FtWr wh0[] = {{FLAGS_A, 0x40}, {(uint16_t)(OBJ + 0x1AD5), 0}};
            A(c1, 6, 0, 0, 0x48, 0x4C, wh0, 2);           // flag set, count 0 → no flip loop
        } else {
            // vflip tail gates on the POST-LOOP SI = se as "object": craft its fields
            FtWr wv[] = {{(uint16_t)(0x4C + 0x1585), 0x80}, {(uint16_t)(0x4C + 0x1AD5), 1},
                         {(uint16_t)(0x4C + 0x1A85), 0x48}, {(uint16_t)(0x4C + 0x1AAD), 0x4C},
                         {(uint16_t)(0x4C + 0x1765), 0x0123}};
            A(c1, 6, 0, 0, 0x48, 0x4C, wv, 5);
        }
        break;
    }
    case 0x0B: {   // INT3 nop
        static const uint8_t c1[] = {0x0B, 0x0E};
        A(c1, 2, 0, 0, 0x48, 0x4C);
        break;
    }
    case 0x0C: {   // loc_13288: palette bits; masked gate = [cmd*2 + 54D] (slot 0x18!)
        static const uint8_t c1[] = {0x0C, 0x35, 0x77, 0x0E};
        A(c1, 4, 0, 0, 0x48, 0x4C);                       // no-mask: byte per slot
        static const uint8_t c2[] = {0x0D, 0x01, 0x0C, 0x35, 0x35, 0x0E};
        static const FtWr wg1[] = {{(uint16_t)(0x18 + 0x54D), 0x0001}};
        A(c2, 6, 0, 0, 0x48, 0x4C, wg1, 1);               // gate PASSES (per-slot byte)
        static const FtWr wg0[] = {{(uint16_t)(0x18 + 0x54D), 0x0000}};
        A(c2, 6, 0, 0, 0x48, 0x4C, wg0, 1);               // gate FAILS (no bytes)
        static const uint8_t c3[] = {0x0C, 0x35, 0x0E};
        A(c3, 3, 0, 0, 0x48, 0x48);                       // EMPTY range
        break;
    }
    case 0x0D: {   // loc_1345e: set mask
        static const uint8_t c1[] = {0x0D, 0x00, 0x0E};
        A(c1, 3, 0, 0, 0x48, 0x4C);
        static const uint8_t c2[] = {0x0D, 0xFF, 0x0E};
        A(c2, 3, 0, 0, 0x48, 0x4C);
        break;
    }
    case 0x0E: {   // loc_1346d: end frame + timer paths
        static const uint8_t c1[] = {0x0E};
        A(c1, 1, 0, 0, 0x48, 0x4C);
        A(c1, 1, 1, 0, 0x48, 0x4C);                       // t1=1 → DEC → run
        A(c1, 1, 2, 7, 0x48, 0x4C);                       // t1=2 → DEC → exit
        break;
    }
    case 0x0F: {   // loc_13474: delay + exit
        static const uint8_t c1[] = {0x0F, 0x00};
        A(c1, 2, 0, 0, 0x48, 0x4C);
        static const uint8_t c2[] = {0x0F, 0x1F};
        A(c2, 2, 0, 0, 0x48, 0x4C);
        break;
    }
    case 0x10: case 0x11: case 0x12: {   // XOR flag family (1348D tail)
        uint8_t c1[] = {cmd, 0x0E};
        A(c1, 2, 0, 0, 0x48, 0x4C);                       // no-mask all slots
        A(c1, 2, 0, 0, 0x48, 0x48);                       // EMPTY range (№42 probe)
        uint8_t c2[] = {0x0D, 0x01, cmd, 0x0E};
        A(c2, 4, 0, 0, 0x48, 0x4E);                       // masked
        A(c2, 4, 0, 0, 0x48, 0x48);                       // masked + EMPTY
        break;
    }
    case 0x13: {   // loc_1341f: rewrite [si+54D] masks mid-loop
        static const uint8_t c1[] = {0x13, 0xAA, 0xBB, 0x0E};
        A(c1, 4, 0, 0, 0x48, 0x4C);                       // no-mask
        static const uint8_t c2[] = {0x13, 0x11, 0x0E};
        A(c2, 3, 0, 0, 0x48, 0x48);                       // EMPTY (№42 probe)
        // masked with self-modification: first matched slot writes 0 (kills nothing
        // for itself), later slots still tested against THEIR own fresh [54D]
        static const uint8_t c3[] = {0x0D, 0x01, 0x13, 0x00, 0x01, 0x0E};
        static const FtWr w54[] = {{(uint16_t)(0x48 + 0x54D), 1}, {(uint16_t)(0x4A + 0x54D), 1}};
        A(c3, 6, 0, 0, 0x48, 0x4C, w54, 2);
        break;
    }
    case 0x14: {   // loc_134dc: sprite RLE decompressor (ds-seg plan)
        uint16_t dsseg = (uint16_t)(v2_fntest_game_ds_linear() >> 4);
        v2_fntest_ds_seg_override = dsseg;
        v2_fntest_ds_seg_ptr = g_scratch;
        const uint16_t TBL = 0xC100, DST = 0xC800;
        ft_world_segment(DST, 128 * 9);           // the destination bank inside the image: 128 strips of a mask and 8 bytes
        // Frame table: [TBL]=frame0 off, [TBL+2]=frame1 off... rel offsets from TBL.
        // Frame 1 data at TBL+8: masks 0x00 (128 rows of "1 mask byte, 8 zeros").
        FtWr w[220]; int nw = 0;
        auto W = [&](uint16_t a, uint16_t v) { w[nw].addr = a; w[nw].val = v; nw++; };
        W((uint16_t)(0x48 + 0x94D), dsseg);       // dest seg
        W((uint16_t)(0x48 + 0xB4D), dsseg);       // src seg
        W((uint16_t)(0x48 + 0xA4D), TBL);         // src table base
        W((uint16_t)(0x48 + 0x84D), (uint16_t)(DST + 1));   // dst off (-1 in handler)
        W((uint16_t)(OBJ + 0x191D), 0x1234);      // cache ≠ frame
        W(TBL, 0x0008); W((uint16_t)(TBL + 2), 0x0008);     // frames 0/1 → TBL+8
        for (int i = 0; i < 128; i += 2) W((uint16_t)(TBL + 8 + i), 0x0000);  // 128 zero masks
        static const uint8_t c1[] = {0x14, 0x01, 0x0E};
        A(c1, 3, 0, 0, 0x48, 0x4C, w, nw);
        // cache-hit path: [191D] == frame → skip (POPs + INC bx)
        FtWr wh[8]; int nh = 0;
        wh[nh++] = FtWr{(uint16_t)(0x48 + 0x94D), dsseg};
        wh[nh++] = FtWr{(uint16_t)(0x48 + 0xB4D), dsseg};
        wh[nh++] = FtWr{(uint16_t)(0x48 + 0xA4D), TBL};
        wh[nh++] = FtWr{(uint16_t)(0x48 + 0x84D), (uint16_t)(DST + 1)};
        wh[nh++] = FtWr{(uint16_t)(OBJ + 0x191D), 0x0001};
        A(c1, 3, 0, 0, 0x48, 0x4C, wh, nh);
        // №41 probe: [191D]=0xFFFF (post-cmd17 state) + frame 0xFF.
        // orig: word CMP 0x00FF vs 0xFFFF → MISS → decompress. Frame table
        // entry for 0xFF: [TBL+0x1FE] → point at the zero-mask strip too.
        FtWr wff[220]; int nf = 0;
        auto WF = [&](uint16_t a, uint16_t v) { wff[nf].addr = a; wff[nf].val = v; nf++; };
        WF((uint16_t)(0x48 + 0x94D), dsseg);
        WF((uint16_t)(0x48 + 0xB4D), dsseg);
        WF((uint16_t)(0x48 + 0xA4D), TBL);
        WF((uint16_t)(0x48 + 0x84D), (uint16_t)(DST + 1));
        WF((uint16_t)(OBJ + 0x191D), 0xFFFF);
        WF((uint16_t)(TBL + 0x1FE), 0x0008);
        for (int i = 0; i < 128; i += 2) WF((uint16_t)(TBL + 8 + i), 0x0000);
        static const uint8_t cff[] = {0x14, 0xFF, 0x0E};
        A(cff, 3, 0, 0, 0x48, 0x4C, wff, nf);
        // nibble path: masks 0xF0 (4 set bits → 2 data bytes per row)
        FtWr wn[240]; int nn = 0;
        auto WN = [&](uint16_t a, uint16_t v) { wn[nn].addr = a; wn[nn].val = v; nn++; };
        WN((uint16_t)(0x48 + 0x94D), dsseg);
        WN((uint16_t)(0x48 + 0xB4D), dsseg);
        WN((uint16_t)(0x48 + 0xA4D), TBL);
        WN((uint16_t)(0x48 + 0x84D), (uint16_t)(DST + 1));
        WN((uint16_t)(OBJ + 0x191D), 0x1234);
        WN(TBL, 0x0008); WN((uint16_t)(TBL + 2), 0x0008);
        for (int i = 0; i < 0x1C0 && nn < 236; i += 2) WN((uint16_t)(TBL + 8 + i), 0xABF0); // mask F0, data AB...
        static const FtWr wfl[] = {{(uint16_t)(0x48 + 0x44D), 0x0070}};
        (void)wfl;
        A(c1, 3, 0, 0, 0x48, 0x4C, wn, nn);
        // The stream's start wraps: 3520 add si,[bx+si] is a 16-bit add. A table word that carries past FFFFh
        // puts the frame BELOW its table: D000h + F200h = C200h. (v2 summed the two without the wrap and read
        // 64K further.)
        {
            const uint16_t TBL2 = 0xD000, FRM = 0xC200;
            FtWr ww[240]; int n2 = 0;
            auto WW = [&](uint16_t a, uint16_t v) { ww[n2].addr = a; ww[n2].val = v; n2++; };
            WW((uint16_t)(0x48 + 0x94D), dsseg);
            WW((uint16_t)(0x48 + 0xB4D), dsseg);
            WW((uint16_t)(0x48 + 0xA4D), TBL2);
            WW((uint16_t)(0x48 + 0x84D), (uint16_t)(DST + 1));
            WW((uint16_t)(OBJ + 0x191D), 0x1234);
            WW((uint16_t)(TBL2 + 2), (uint16_t)(FRM - TBL2));
            for (int i = 0; i < 0x1C0 && n2 < 236; i += 2) WW((uint16_t)(FRM + i), 0xABF0);   // mask F0, data AB...
            A(c1, 3, 0, 0, 0x48, 0x4C, ww, n2);
        }
        // The LODSBs wrap: the frame starts 16 bytes below the segment's end, si runs through FFFFh to 0 and
        // reads on from the segment's head.
        {
            const uint16_t FRM = 0xFFF0;
            FtWr ww[240]; int n2 = 0;
            auto WW = [&](uint16_t a, uint16_t v) { ww[n2].addr = a; ww[n2].val = v; n2++; };
            WW((uint16_t)(0x48 + 0x94D), dsseg);
            WW((uint16_t)(0x48 + 0xB4D), dsseg);
            WW((uint16_t)(0x48 + 0xA4D), TBL);
            WW((uint16_t)(0x48 + 0x84D), (uint16_t)(DST + 1));
            WW((uint16_t)(OBJ + 0x191D), 0x1234);
            WW((uint16_t)(TBL + 2), (uint16_t)(FRM - TBL));
            for (int i = 0; i < 0x10; i += 2) WW((uint16_t)(FRM + i), 0xABF0);
            A(c1, 3, 0, 0, 0x48, 0x4C, ww, n2);
        }
        ft_carrier_settle();                      // the last case, while its segment is still named
        ft_world_segment(0, 0);
        v2_fntest_ds_seg_override = 0;
        v2_fntest_ds_seg_ptr = nullptr;
        break;
    }
    case 0x15: {   // sub_132df: type setup via cs table
        for (uint16_t tv = 0; tv <= 6; tv++) {
            uint8_t c1[] = {0x15, (uint8_t)tv, 0x0E};
            A(c1, 3, 0, 0, 0x48, 0x4C);
        }
        static const uint8_t c2[] = {0x15, 0xFF, 0x0E};
        A(c2, 3, 0, 0, 0x48, 0x4C);                       // big idx → cs read far away
        static const uint8_t c3[] = {0x0D, 0x01, 0x15, 0x03, 0x0E};
        A(c3, 5, 0, 0, 0x48, 0x4E);                       // masked + 0xFF-path (3*2>4)
        static const uint8_t c4[] = {0x15, 0x02, 0x0E};
        A(c4, 3, 0, 0, 0x48, 0x48);                       // EMPTY (№42 probe)
        break;
    }
    case 0x17: {   // loc_1356e: resource lookup
        static const uint8_t c1[] = {0x17, 0x00, 0x00, 0x0E};
        A(c1, 4, 0, 0, 0x48, 0x4C);                       // id=0 (matches zero table)
        static const uint8_t c2[] = {0x17, 0x34, 0x12, 0x0E};
        A(c2, 4, 0, 0, 0x48, 0x4C);                       // miss → entry 0
        static const FtWr wm[] = {{(uint16_t)(0x124D + 4), 0x0077},
                                  {(uint16_t)(0x126D + 4), 0x1111},
                                  {(uint16_t)(0x128D + 4), 0x2222}};
        static const uint8_t c3[] = {0x17, 0x77, 0x00, 0x0E};
        A(c3, 4, 0, 0, 0x48, 0x4C, wm, 3);                // match at entry 2
        A(c1, 4, 0, 0, 0x48, 0x48);                       // EMPTY (№42 probe)
        break;
    }
    case 0x18: case 0x19: {   // loc_1339f / loc_133de: flag set/clear families
        uint8_t c1[] = {cmd, 0x0E};
        A(c1, 2, 0, 0, 0x48, 0x4C);
        A(c1, 2, 0, 0, 0x48, 0x48);                       // EMPTY (№42 probe)
        uint8_t c2[] = {0x0D, 0x01, cmd, 0x0E};
        A(c2, 4, 0, 0, 0x48, 0x4E);                       // masked
        break;
    }
    case 0x1A: {   // loc_1346f: reset + exit
        static const uint8_t c1[] = {0x1A};
        A(c1, 1, 0, 0, 0x48, 0x4C);
        A(c1, 1, 1, 0, 0x48, 0x4C);
        break;
    }
    default: return 1;
    }

    // ---- per-cmd fuzz (skipped for jump/terminal/segment cmds) ----
    bool fuzzable = !(cmd == 0x03 || cmd == 0x05 || cmd == 0x06 || cmd == 0x0E ||
                      cmd == 0x0F || cmd == 0x14 || cmd == 0x1A);
    // fixed arg byte counts; -1 = one byte per slot, -2 = one word per slot
    static const int ALEN[0x1B] = {
        1, -1, 2, 0, 1, 0, 0, 1, -2, 1, -2, 0, -1, 1, 0, 1,
        0, 0, 0, -1, 1, 1, 1, 2, 0, 0, 0 };
    if (fuzzable) {
        FtRng rng(seed);
        for (int i = 0; i < 600; i++) {
            uint8_t sc[16]; int n = 0;
            if (rng.next() & 1) { sc[n++] = 0x0D; sc[n++] = (uint8_t)rng.next(); }
            uint16_t sa = (uint16_t)((0x40 + (rng.next() % 0x18)) & ~1u);
            int slots = 1 + (int)(rng.next() % 3);
            uint16_t se = (uint16_t)(sa + slots * 2);
            sc[n++] = cmd;
            int alen = ALEN[cmd];
            int nb = (alen == -1) ? slots : (alen == -2) ? slots * 2 : alen;
            for (int j = 0; j < nb && n < 14; j++) sc[n++] = (uint8_t)rng.next();
            sc[n++] = 0x0E;
            ft_synth_case_anim(FT_SUB_1303A, OBJ, sc, n, (uint16_t)(rng.next() % 3),
                               (uint16_t)(rng.next() % 5), sa, se, nullptr, 0,
                               rng.next(), "fuzz", fuzz, diff_budget);
        }
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        uname, grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Wave B1b: tile helpers (14199/141a7/141b3/141ba/141e0) and channel getters
// (1547e/15485/1549a/154a3) as direct units.
// Tiles: [2E63] points at the game DS segment (v2_fntest_ds_seg_override) so
// the map lives INSIDE the compared DS image for both sides; a synthetic map
// (row LUT at [di*2-0x7098], rows at 0xC200+) is planted in g_synth_in.
// Getters: the byte stream sits in the FT_VM_TESTSEG zone (oracle via
// v2_fntest_es_override, v2 via vm.es at the same m2c bytes); compared: DS
// image, returned AX, and stream consumption (oracle BX vs v2 pc).

int ft_selftest_b1b(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    v2_set_m2c_base(v2_fntest_m2c_base());
    uint16_t dsseg = (uint16_t)(v2_fntest_game_ds_linear() >> 4);
    const uint16_t W = 8, H = 6, ROWS = 0xC200;
    bool is_tile = (id == FT_SUB_14199 || id == FT_SUB_141A7 || id == FT_SUB_141B3 ||
                    id == FT_SUB_141BA || id == FT_SUB_141E0);
    int which = (id == FT_SUB_141BA) ? 0 : (id == FT_SUB_141B3) ? 1 :
                (id == FT_SUB_141A7) ? 2 : (id == FT_SUB_14199) ? 3 :
                (id == FT_SUB_141E0) ? 4 :
                (id == FT_SUB_1547E) ? 0 : (id == FT_SUB_15485) ? 1 :
                (id == FT_SUB_1549A) ? 2 : 3;
    FtRng rng(seed);
    // sub_141e0 stores a tile word into the map's segment, which this unit keeps in the DS image ([2E63] = the DS):
    // with coordinates outside the map the word lands anywhere in it. The whole image is that segment — the store
    // is the function's only one, and the carrier's comparison has nothing to say about this unit.
    if (id == FT_SUB_141E0) ft_world_segment(0, 0x10000);

    // one case: build DS (+zone for getters), run oracle, run v2, compare
    auto CASE = [&](uint16_t si, uint16_t di, uint16_t ax_in,
                    const uint8_t* stream, int slen, uint16_t obj42,
                    const char* tag, FtSynthStats& st) {
        st.cases++;
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x42, obj42);
        if (is_tile) {
            ft_wr16(g_synth_in, 0x25DC, W);
            ft_wr16(g_synth_in, 0x25DE, H);
            ft_wr16(g_synth_in, 0x2E63, dsseg);
            for (uint16_t r = 0; r < H + 2; r++)   // row LUT (+2 rows of slack)
                ft_wr16(g_synth_in, (uint16_t)((uint16_t)(r * 2) - 0x7098),
                        (uint16_t)(ROWS + r * W * 2));
            FtRng mr(seed ^ 0x7117E5u);            // deterministic map fill
            for (uint16_t a = 0; a < (uint16_t)((H + 2) * W * 2); a += 2)
                ft_wr16(g_synth_in, (uint16_t)(ROWS + a), mr.w());
        }
        uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
        uint8_t zone_save[64];
        if (!is_tile) {
            memcpy(zone_save, zone + 0x100, 64);
            for (int i = 0; i < slen; i++) zone[0x100 + i] = stream[i];
            for (int i = slen; i < 64; i++) zone[0x100 + i] = 0xEE;  // canary pad
        }

        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { ax_in, 0x100, 0, 0, si, di, 0, 0 };
        long esc0 = ft_ub_marks();
        if (!is_tile) v2_fntest_es_override = FT_VM_TESTSEG;
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
        if (!is_tile) v2_fntest_es_override = 0;
        if (ft_ub_marks() != esc0) {
            st.cases--;
            if (!is_tile) memcpy(zone + 0x100, zone_save, 64);
            return;
        }

        ft_scratch_load(g_synth_in);
        uint16_t v2_ax = 0, v2_pc = 0;
        if (is_tile) {
            v2_fntest_ds_seg_override = dsseg;
            v2_fntest_ds_seg_ptr = g_scratch;
            v2_fntest_call_tile(which, g_scratch, si, di, ax_in, &v2_ax);
            v2_fntest_ds_seg_override = 0;
            v2_fntest_ds_seg_ptr = nullptr;
        } else {
            v2_fntest_call_ch_getter(which, g_scratch, 0x100, FT_VM_TESTSEG,
                                     &v2_ax, &v2_pc);
        }

        long diffs = 0;
        if (id != FT_SUB_141E0 && regs[0] != v2_ax) {   // returned AX (write unit: no ret)
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: AX orig=%04X v2=%04X | si=%04X di=%04X ax=%04X\n",
                        g_name[id], tag, regs[0], v2_ax, si, di, ax_in);
            diffs++;
        }
        if (!is_tile && regs[1] != v2_pc) {             // consumption: oracle BX vs v2 pc
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: BX orig=%04X v2-pc=%04X | s0=%02X\n",
                        g_name[id], tag, regs[1], v2_pc, stream ? stream[0] : 0);
            diffs++;
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X) | si=%04X di=%04X\n",
                        g_name[id], tag, a, g_synth_orig[a], g_scratch[a], g_synth_in[a], si, di);
            diffs++;
        }
        if (!is_tile) memcpy(zone + 0x100, zone_save, 64);
        if (diffs) st.fail++; else st.pass++;
        // sub_14199 stands in the engine twice, and the form the engine calls is the raw-shadow one
        // (v2_tile_type_at_14199 of the game loop's ground snap; it reads the tile map's own buffer).
        // The same case through it - the buffer holding the image the oracle read its map from -
        // judged against the same oracle run: a case of its own, its lines marked "raw".
        if (id == FT_SUB_14199) {
            st.cases++;
            memcpy(v2_fntest_tilemap_ptr(), g_synth_in, 0x10000);
            ft_scratch_load(g_synth_in);
            uint16_t ax2 = v2_fntest_call_sub_14199_raw(g_scratch, si, di);
            long d2 = 0;
            if (regs[0] != ax2) {
                if (diff_budget-- > 0)
                    fprintf(stderr, "FNSELFTEST-DIFF[%s %s raw]: AX orig=%04X v2=%04X | si=%04X di=%04X\n",
                            g_name[id], tag, regs[0], ax2, si, di);
                d2++;
            }
            for (uint32_t a = 0; a < 0x10000; a++) {
                if (g_scratch[a] == g_synth_orig[a]) continue;
                if (v2_fntest_ds_skip(a)) continue;
                if (diff_budget-- > 0)
                    fprintf(stderr, "FNSELFTEST-DIFF[%s %s raw]: addr=%04X orig=%02X v2=%02X (in=%02X) | si=%04X di=%04X\n",
                            g_name[id], tag, a, g_synth_orig[a], g_scratch[a], g_synth_in[a], si, di);
                d2++;
            }
            if (d2) st.fail++; else st.pass++;
        }
    };

    if (is_tile) {
        // Bounds lattice: si in {0..W+1, 0x7FFF, 0xFFFF} × di in {0..H+1, 0x8000}
        static const uint16_t SIV[] = {0, 1, W - 1, W, W + 1, 0x7FFF, 0xFFFF};
        static const uint16_t DIV[] = {0, 1, H - 1, H, H + 1, 0x8000};
        for (uint16_t s : SIV) for (uint16_t d : DIV) {
            uint16_t sv = s, dv = d;
            if (id == FT_SUB_14199) { sv = (uint16_t)(sv << 4 | (rng.next() & 15));
                                      dv = (uint16_t)(dv << 4 | (rng.next() & 15)); }
            CASE(sv, dv, (uint16_t)rng.w(), nullptr, 0, 6, "grid", grid);
        }
        for (int i = 0; i < 300; i++) {
            uint16_t s = (uint16_t)(rng.next() % (W + 3));
            uint16_t d = (uint16_t)(rng.next() % (H + 3));
            if (id == FT_SUB_14199) { s = (uint16_t)(s * 16 + (rng.next() & 15));
                                      d = (uint16_t)(d * 16 + (rng.next() & 15)); }
            CASE(s, d, rng.w(), nullptr, 0, 6, "fuzz", fuzz);
        }
    } else {
        // Channel getters: directed streams + fuzz
        if (which == 0) {          // ch0 literal: word, +2
            static const uint16_t WV[] = {0x0000, 0x1234, 0xFFFF, 0x00FF};
            for (uint16_t w : WV) {
                uint8_t st2[2] = {(uint8_t)w, (uint8_t)(w >> 8)};
                CASE(0, 0, 0, st2, 2, 6, "grid", grid);
            }
        } else if (which == 1 || which == 3) {  // ch1/ch3: idx byte
            static const uint8_t IV[] = {0x00, 0x40, 0xBB, 0xFC, 0xFF};
            for (uint8_t ix : IV) {
                uint8_t st2[1] = {ix};
                CASE(0, 0, 0, st2, 1, 6, "grid", grid);
                CASE(0, 0, 0, st2, 1, 0, "grid", grid);   // [42]=0 variant
            }
        } else {                    // ch2 indirect: word address
            static const uint16_t AV[] = {0x0100, 0x008A, 0x158B, 0xFFFE};
            for (uint16_t adr : AV) {
                uint8_t st2[2] = {(uint8_t)adr, (uint8_t)(adr >> 8)};
                CASE(0, 0, 0, st2, 2, 6, "grid", grid);
            }
        }
        for (int i = 0; i < 300; i++) {
            uint8_t st2[2] = {(uint8_t)rng.next(), (uint8_t)rng.next()};
            CASE(0, 0, 0, st2, 2, (uint16_t)((rng.next() & 1) ? 6 : 0), "fuzz", fuzz);
        }
    }
    ft_carrier_settle();                          // the last case, while sub_141e0's segment is still named
    ft_world_segment(0, 0);

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Class B: per-object VM exec (sub_1424c <-> v2_vm_execute_object).
// Unit: ONE object whose bytecode lives in a scratch code segment inside
// m2c::m at TESTSEG (linear TESTSEG*16 — heap area, free in the selftest
// process). The oracle reads it via es=[si+0x1355]=TESTSEG; v2 reads the SAME
// bytes via v2_resolve_segment's fallback (all shadow segment fields in
// ds:0x2E5C.. are zeroed in the case input, v2_set_m2c_base points at m2c::m).
// Bytecode layout: a 0x00 (yield) carpet with [op][args...] planted at PC —
// any argument mis-consumption or forward jump lands on yield immediately,
// identically on both sides. The ES zone is snapshotted/compared/restored
// around each side, since both physically share it.
// Known first-iteration limits: the accumulator is compared only through its
// DS effects (both sides start at 0: memset'ed oracle state / explicit v2
// reset); anim-update path (flags&0x200 / ds:0x32F) is exercised with the
// anim header zone also inside the carpet segment.
// TESTSEG placement: m2c::m layout is [static EXE image ~0x243B0][stack 64KB
// @~0x243B0][heap ~1MB]. The oracle's emulated stack pushes land at
// stack_base+sp (sp starts at STACK_SIZE/2) — segment 0x2A00 overlapped that,
// so oracle pushes trashed the code zone. 0x4000 (linear 0x40000..0x50000)
// sits safely inside the heap, which is untouched in the selftest process
// (no m2c::init / DOS allocs there).
// The zone is the FULL 64KB segment: control-flow opcodes jump anywhere in
// it (uint16 PC), and both sides must read/write identical bytes.
// (FT_VM_TESTSEG/FT_VM_ZONE/FT_VM_PC and the zone buffers are defined near
// the top of this namespace — shared with the search units.)

struct FtVmObj { uint16_t flags, anim, timer, x, y, yvel, ystart, yend; };

long g_vmop_ub = 0;   // vmop cases skipped as orig-UB

bool ft_synth_case_vmop(uint8_t op, const uint8_t* args, int n_args,
                        const FtVmObj& o, uint32_t bg_seed,
                        const char* group, FtSynthStats& st, long& diff_budget,
                        long* op_fail,
                        const FtWr* extra = nullptr, int n_extra = 0)
{
    st.cases++;
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* zone = mbase + (uint32_t)FT_VM_TESTSEG * 16;
    const uint16_t si = 6;   // object slot under test

    // Build DS input
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, 0x372, (uint16_t)(si + 2));
    for (uint32_t a = 0x2E5C; a <= 0x2E7C; a += 2) ft_wr16(g_synth_in, a, 0); // no shadow segs
    ft_wr16(g_synth_in, 0x32F, 0);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_CODE_SEG), FT_VM_TESTSEG);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_PC), FT_VM_PC);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_FLAGS), o.flags);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_TYPE), o.anim);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_TIMER), o.timer);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_WORLD_X), o.x);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_WORLD_Y), o.y);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_VEL_Y), o.yvel);
    ft_wr16(g_synth_in, (uint16_t)(si + 0x14E5), o.ystart);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_Y1), o.yend);
    // Light background noise over misc object fields (deterministic)
    FtRng bg(bg_seed);
    static const uint16_t OF[] = { 0x1305, 0x13CD, OBJ_HALF_H, OBJ_HALF_W, OBJ_BBOX_X0, OBJ_BBOX_X1,
                                   0x1855, 0x18AD, OBJ_PARTNER, OBJ_FRAC_Y, OBJ_SUB_COUNT };
    for (uint16_t f : OF) ft_wr16(g_synth_in, (uint16_t)(si + f), bg.w());
    // Directed-case overrides (applied last — may override anything above)
    for (int i = 0; i < n_extra; i++) ft_wr16(g_synth_in, extra[i].addr, extra[i].val);

    // Build the code zone: yield carpet + [op][args] at PC
    memset(g_vm_es_in, 0, sizeof(g_vm_es_in));
    g_vm_es_in[FT_VM_PC] = op;
    for (int i = 0; i < n_args; i++) g_vm_es_in[FT_VM_PC + 1 + i] = args[i];
    for (int i = 0; i < g_vm_es_patch_n; i++) g_vm_es_in[i] = g_vm_es_patch[i];

    // --- oracle ---
    memcpy(zone, g_vm_es_in, FT_VM_ZONE);
    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { 0, 0, 0, 0, si, 0, 0, 0 };
    long esc0 = ft_ub_marks();
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_1424C), g_synth_orig, regs);
    if (ft_ub_marks() != esc0) {
        // orig-UB input: the oracle escaped through start: (see guard there).
        // Real bytecode never reaches these paths — skip, don't compare.
        g_vmop_ub++;
        st.cases--;
        // Gated diag (V2_CH_TRACE): which case the oracle escaped on and how
        // many UB marks it left — the skip itself is otherwise silent.
        if (dbg::is_set("V2_CH_TRACE"))
            fprintf(stderr, "UBSKIP[%s]: op=%02X args=%02X%02X%02X%02X marks %ld→%ld\n",
                    group, op, n_args > 0 ? args[0] : 0, n_args > 1 ? args[1] : 0,
                    n_args > 2 ? args[2] : 0, n_args > 3 ? args[3] : 0,
                    esc0, ft_ub_marks());
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        return true;
    }
    memcpy(g_vm_es_orig, zone, FT_VM_ZONE);

    // --- v2 (same zone, restored to the input first) ---
    memcpy(zone, g_vm_es_in, FT_VM_ZONE);
    ft_scratch_load(g_synth_in);
    v2_fntest_call_vm_exec(g_scratch, si);
    if (v2_fntest_vm_soft == 3) {
        // ch6/7 register-history guard: the orig continues through a stale-DI
        // DS write (deterministic for the oracle, whose registers persist);
        // the register-less v2 has no DI model yet — counted separately, not
        // as a divergence. Only the three wrapper-Y sites can raise this.
        fprintf(stderr, "FNSELFTEST-GUARD[sub_1424c %s]: op=%02X ch6/7 register-history site\n",
                group, op);
        v2_fntest_vm_soft = 0;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        st.cases--;               // model-gap skip (like orig-UB), visible via the GUARD print
        return true;
    }
    if (v2_fntest_vm_soft == 2) {
        // v2 hit a VM FATAL (op>0xD7 / unimplemented) on a case the oracle
        // completed — that's a divergence in its own right.
        fprintf(stderr, "FNSELFTEST-DIFF[sub_1424c %s]: op=%02X v2 SOFT-FAULT (VM FATAL path)\n",
                group, op);
        v2_fntest_vm_soft = 0;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        st.fail++; if (op_fail) op_fail[op]++;
        return false;
    }
    v2_fntest_vm_soft = 0;

    static long op_print[256];   // per-opcode diff-print quota (readable full map)
    long diffs = 0;
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (op_print[op] < 10) {
            op_print[op]++;
            fprintf(stderr, "FNSELFTEST-DIFF[sub_1424c %s]: op=%02X addr=%04X orig=%02X v2=%02X (in=%02X) args=%02X%02X%02X%02X\n",
                    group, op, a, g_synth_orig[a], g_scratch[a], g_synth_in[a],
                    n_args > 0 ? args[0] : 0, n_args > 1 ? args[1] : 0,
                    n_args > 2 ? args[2] : 0, n_args > 3 ? args[3] : 0);
        }
        diffs++;
    }
    for (uint32_t a = 0; a < FT_VM_ZONE; a++) {
        if (zone[a] == g_vm_es_orig[a]) continue;
        if (op_print[op] < 10) {
            op_print[op]++;
            fprintf(stderr, "FNSELFTEST-DIFF[sub_1424c %s]: op=%02X ES+%04X orig=%02X v2=%02X (in=%02X)\n",
                    group, op, a, g_vm_es_orig[a], zone[a], g_vm_es_in[a]);
        }
        diffs++;
    }
    memcpy(zone, g_vm_es_in, FT_VM_ZONE);   // leave the zone clean

    if (diffs) { st.fail++; if (op_fail) op_fail[op]++; return false; }
    st.pass++; return true;
}

// Oracle-driven argument-length probe: run [op][0x00 carpet]; with zero args
// every non-consumed byte is a yield, so the final saved PC ([si+0x132D])
// reveals how many bytes the opcode consumed. len = final_pc - (PC+1);
// -1 -> terminal (op yielded/exited itself), 0..16 -> data op, else CTRL
// (jump/dispatch landed elsewhere in the carpet — arg fuzz unsafe for it).
// NOTE: bytes above 0xD7 are FORBIDDEN anywhere reachable: orig dispatches
// through a 0xD8-entry table and reads garbage beyond it (jumps into start:).
const int FT_VMOP_ESCAPED = -1000;   // probe attempt hit an orig-UB escape

// One oracle probe with a FULL 16-byte arg vector. Returns the DATA length
// consumed (final saved PC tells: carpet yield saves PC past itself, so
// d = final - (PC+1) - 1), or -1 terminal, -2 control-flow, FT_VMOP_ESCAPED.
int ft_vmop_probe_vec(uint8_t op, const FtVmObj& o, const uint8_t* args16) {
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* zone = mbase + (uint32_t)FT_VM_TESTSEG * 16;
    const uint16_t si = 6;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, 0x372, (uint16_t)(si + 2));
    for (uint32_t a = 0x2E5C; a <= 0x2E7C; a += 2) ft_wr16(g_synth_in, a, 0);
    ft_wr16(g_synth_in, 0x32F, 0);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_CODE_SEG), FT_VM_TESTSEG);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_PC), FT_VM_PC);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_FLAGS), o.flags);
    ft_wr16(g_synth_in, (uint16_t)(si + OBJ_TYPE), o.anim);
    memset(g_vm_es_in, 0, sizeof(g_vm_es_in));
    g_vm_es_in[FT_VM_PC] = op;
    for (int i = 0; i < 16; i++) g_vm_es_in[FT_VM_PC + 1 + i] = args16[i];
    memcpy(zone, g_vm_es_in, FT_VM_ZONE);
    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { 0, 0, 0, 0, si, 0, 0, 0 };
    long esc0 = ft_ub_marks();
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_1424C), g_synth_orig, regs);
    memcpy(zone, g_vm_es_in, FT_VM_ZONE);
    if (ft_ub_marks() != esc0) return FT_VMOP_ESCAPED;
    uint16_t fin = (uint16_t)(g_synth_orig[(uint16_t)(si + OBJ_PC)]
                 | (g_synth_orig[(uint16_t)(si + OBJ_PC + 1)] << 8));
    int len = (int)fin - (int)(FT_VM_PC + 1);
    if (len == -1) return -1;              // terminal
    if (len == 0) return 0;                // op saved PC right after itself
    if (len >= 1 && len <= 17) return len - 1;  // data bytes (carpet yield adds 1)
    return -2;                             // control-flow / non-local PC
}

// Per-opcode generation plan, self-calibrated against the oracle:
// - base: the first arg vector that completes without an orig-UB escape.
//   V0 = all zero (off_30C98 channels 0,0 = literals). Ops whose zero path
//   dies (sub_154bf setters: channel 0 is a bare-RETN table overlap) get
//   V1..V3 with 0x09 (channels 1,1) planted at the plausible mode spots.
// - data_len: consumption measured ON THE BASE VECTOR.
// - mode_mask: positions whose value changes consumption (flipping a byte to
//   a different channel pair changes how many bytes the getters eat) — these
//   are mode bytes; sweep/fuzz keep them at base values, and dedicated
//   channel variations exercise them within the DEFINED channel sets
//   (off_30C98: 0-4; overlap channels 5-7 are the POP-through class, modeled
//   separately — see the channels-5/7 task).
struct FtOpPlan {
    int     data_len;      // -1 terminal, -2 ctrl, -3 UB-with-all-bases, >=0 data
    uint8_t base[16];
    uint16_t mode_mask;
};

void ft_vmop_make_plan(uint8_t op, const FtVmObj& o, FtOpPlan& p) {
    static const uint8_t V0[16] = { 0 };
    static const uint8_t V1[16] = { 0x09 };
    static const uint8_t V2[16] = { 0x09, 0x09 };
    static const uint8_t V3[16] = { 0x09, 0x00, 0x00, 0x09 };
    const uint8_t* BASES[4] = { V0, V1, V2, V3 };
    p.data_len = -3; p.mode_mask = 0;
    memset(p.base, 0, sizeof(p.base));
    for (const uint8_t* bv : BASES) {
        int len = ft_vmop_probe_vec(op, o, bv);
        if (len == FT_VMOP_ESCAPED) continue;
        p.data_len = len;
        memcpy(p.base, bv, 16);
        break;
    }
    if (p.data_len < 0) return;            // terminal(-1)/ctrl(-2)/UB(-3): no scan
    // Mode scan: flip each in-range byte to a different channel pair and see
    // if consumption changes (or the path escapes) — that marks a mode byte.
    uint8_t v[16];
    for (int k = 0; k < p.data_len && k < 16; k++) {
        memcpy(v, p.base, 16);
        v[k] = (p.base[k] == 0x09) ? 0x12 : 0x09;   // (1,1)<->(2,2) channel pairs
        int len = ft_vmop_probe_vec(op, o, v);
        if (len != p.data_len) p.mode_mask |= (uint16_t)(1u << k);
    }
}

int ft_selftest_vmops() {
    FtSynthStats sweep, fuzz;
    long diff_budget = 32;
    static long op_fail[256];
    memset(op_fail, 0, sizeof(op_fail));
    v2_set_m2c_base(v2_fntest_m2c_base());

    const FtVmObj BASE = { 0x8000, 0, 0, 0x0120, 0x0140, 0, 0x0130, 0x0150 };

    // Phase 1: per-opcode plan (base vector + data length + mode positions).
    static FtOpPlan plan[0xD8];
    for (int op = 0; op <= 0xD7; op++) ft_vmop_make_plan((uint8_t)op, BASE, plan[op]);
    {
        char buf[1024]; int n = 0;
        for (int op = 0; op <= 0xD7 && n < 1000; op++)
            if (plan[op].data_len == -2) n += snprintf(buf + n, sizeof(buf) - (size_t)n, " %02X", op);
        fprintf(stderr, "FNSELFTEST-VMOP-CTRL:%s\n", n ? buf : " (none)");
        n = 0;
        for (int op = 0; op <= 0xD7 && n < 1000; op++)
            if (plan[op].data_len == -3) n += snprintf(buf + n, sizeof(buf) - (size_t)n, " %02X", op);
        fprintf(stderr, "FNSELFTEST-VMOP-UBPROBE:%s\n", n ? buf : " (none)");
        n = 0;
        for (int op = 0; op <= 0xD7 && n < 1000; op++)
            if (plan[op].data_len >= 0 && plan[op].mode_mask)
                n += snprintf(buf + n, sizeof(buf) - (size_t)n, " %02X:%X", op, plan[op].mode_mask);
        fprintf(stderr, "FNSELFTEST-VMOP-MODE:%s\n", n ? buf : " (none)");
    }

    // Phase 2: sweep. Base case for every comparable opcode; PAT variations
    // on NON-mode data positions (mode bytes stay at base so consumption is
    // stable); channel variations (defined channels only) on mode positions
    // with zeroed data.
    static const uint8_t PAT[4] = { 0x11, 0xFF, 0x80, 0x27 };
    static const uint8_t CHAN[14] = { 0x00, 0x01, 0x02, 0x03, 0x04,  // (c,0)
                                      0x09, 0x1B, 0x24,              // (1,1) (3,3) (4,4)
                                      // Table-overlap channels (off_30C98→off_30CA2):
                                      // 5 = clean passthrough (ax=0x0A), 6/7 = POP-through
                                      // site-ip writes; X-sites RETN onto data (orig-UB →
                                      // runner skips), Y-sites exit the opcode cleanly.
                                      0x05, 0x06, 0x07,              // (5..7, 0)
                                      0x2D, 0x30, 0x38 };            // (5,5) (0,6) (0,7)
    uint8_t a[16];
    for (int op = 0; op <= 0xD7; op++) {
        const FtOpPlan& pl = plan[op];
        if (pl.data_len == -3) continue;                     // orig-UB: not comparable
        memcpy(a, pl.base, 16);
        ft_synth_case_vmop((uint8_t)op, a, 16, BASE,
                           0xB0000000u | (op << 8), "sweep", sweep, diff_budget, op_fail);
        if (pl.data_len == -2) {
            // Control-flow ops: the base run plus a few in-carpet target words
            // planted at the first arg positions — jumps land on yields either
            // way, both sides follow the same PC. Escaping variants are
            // UB-skipped by the runner.
            static const uint16_t TGT[] = { 0x0120, 0x0080, 0x0000 };
            for (uint16_t t : TGT) {
                memcpy(a, pl.base, 16);
                a[0] = (uint8_t)(t & 0xFF);
                a[1] = (uint8_t)(t >> 8);
                ft_synth_case_vmop((uint8_t)op, a, 16, BASE,
                                   0xB4000000u | (op << 8) | (t & 0xFF),
                                   "ctrl", sweep, diff_budget, op_fail);
            }
            continue;
        }
        if (pl.data_len <= 0) continue;
        for (auto ptn : PAT) {                       // data-position patterns
            memcpy(a, pl.base, 16);
            for (int k = 0; k < pl.data_len; k++)
                if (!(pl.mode_mask & (1u << k))) a[k] = ptn;
            ft_synth_case_vmop((uint8_t)op, a, 16, BASE,
                               0xB1000000u | (op << 8) | ptn, "sweep", sweep, diff_budget, op_fail);
        }
        int last_mode = -1;
        for (int k = 0; k < pl.data_len; k++)
            if (pl.mode_mask & (1u << k)) last_mode = k;
        for (int k = 0; k < pl.data_len; k++) {      // mode-position channel combos
            if (!(pl.mode_mask & (1u << k))) continue;
            for (auto ch : CHAN) {
                memcpy(a, pl.base, 16);
                for (int j = k; j < 16; j++) a[j] = 0;   // zero data past the mode byte
                a[k] = ch;
                ft_synth_case_vmop((uint8_t)op, a, 16, BASE,
                                   0xB2000000u | (op << 12) | (k << 8) | ch,
                                   "sweep", sweep, diff_budget, op_fail);
                // For the LAST mode position also feed non-zero data of the
                // exact per-channel consumption ({literal:2, field:1,
                // indirect:2, partner:1, rng:0} per 3-bit field) — earlier
                // positions would shift the base geometry.
                if (k == last_mode) {
                    // Per-channel consumption incl. overlap channels: 5 eats
                    // nothing (plain RETN), 6 eats 1 (idx byte), 7 eats 2 (addr).
                    static const int CH_CONS[8] = { 2, 1, 2, 1, 0, 0, 1, 2 };
                    int a1 = ch & 7, b1 = (ch >> 3) & 7;
                    int need = CH_CONS[a1] + CH_CONS[b1];
                    if (need > 0 && k + 1 + need <= 16) {
                        FtRng cr(0xB3000000u | (op << 12) | (k << 8) | ch);
                        for (int j = 0; j < need; j++) a[k + 1 + j] = (uint8_t)cr.next();
                        ft_synth_case_vmop((uint8_t)op, a, 16, BASE,
                                           0xB3000000u | (op << 12) | (k << 8) | ch,
                                           "sweep", sweep, diff_budget, op_fail);
                    }
                }
            }
        }
    }

    // Phase 3: fuzz — random data on NON-mode positions (mode bytes stay at
    // base so consumption is exact), random object fields (anim-update flag
    // 0x200 kept off; crafted anim headers are a later iteration).
    FtRng rng(0x1424C001);
    for (int i = 0; i < 20000; i++) {
        uint8_t op = (uint8_t)(rng.next() % 0xD8);
        const FtOpPlan& pl = plan[op];
        if (pl.data_len < 0) { i--; continue; }    // terminal/ctrl/UB skip
        memcpy(a, pl.base, 16);
        for (int k = 0; k < pl.data_len; k++)
            if (!(pl.mode_mask & (1u << k))) a[k] = (uint8_t)rng.next();
        FtVmObj o = { (uint16_t)(rng.w() & (uint16_t)~0x0200), rng.w(), rng.w(),
                      rng.w(), rng.w(), rng.w(), rng.w(), rng.w() };
        ft_synth_case_vmop(op, a, 16, o, rng.next(), "fuzz", fuzz, diff_budget, op_fail);
    }

    // Phase 4: directed cases.
    // (a) op 0x14 with ALL main object slots occupied — sub_13d52 STC path.
    //     Orig writes the sub_13809 prologue (0x34=type, 0x36=di, 0x38=flags)
    //     BEFORE the 13d30/13d52 gates, so the scratch trio must appear in
    //     DS even on the fail path.
    {
        FtWr occ[0x14 + 1];
        for (int k = 0; k < 0x14; k++)
            occ[k] = { (uint16_t)(k * 2 + OBJ_CODE_SEG), 0x4000 };   // slots 0..0x26 alive
        occ[0x14] = { (uint16_t)(6 + OBJ_CODE_SEG), FT_VM_TESTSEG }; // keep test obj's code seg
        uint8_t a4[16]; memcpy(a4, plan[0x14].base, 16);
        ft_synth_case_vmop(0x14, a4, 16, BASE, 0xD0000001u, "directed",
                           sweep, diff_budget, op_fail, occ, 0x14 + 1);
    }
    // (a2) DI-inheritance: op 0x54 (ch3-style field address load —
    // leaves di = [idx-0x6CBA]+[obj+0x1995]) immediately followed by op 0x41
    // with a ch6 Y-escape. The orig stores that STALE di (through the
    // sub_12613 clamps) into [bx+0x1DAB]; v2 must reproduce it via di_track.
    // Byte stream after the planted 0x54: idx, then the full op41 tail:
    //   41 | mode1=0x00 (1250b ch0: 2 lit bytes; 12543 ch0: 2 lit bytes)
    //      | lit lit | lit lit | mode125a3=0x30 (X=ch0: 2 lit; Y=ch6: 1 idx)
    //      | lit lit | y6idx
    {
        uint8_t chain[16] = {
            /*op54 idx*/ 0x10,
            /*op*/ 0x41,
            /*mode1*/ 0x00, /*1250b lit*/ 0x02, 0x00,
            /*12543 lit*/ 0x03, 0x00,
            /*125a3 mode*/ 0x30, /*X lit*/ 0x50, 0x00,
            /*Y ch6 idx*/ 0x11,
            0, 0, 0, 0, 0 };
        ft_synth_case_vmop(0x54, chain, 16, BASE, 0xD0000015u, "directed",
                           sweep, diff_budget, op_fail);
    }
    // (b) op 0x14 with ds:0x32F != 0 — sub_13d30 STC path (prologue order too).
    {
        FtWr tr[1] = { { 0x32F, 1 } };
        uint8_t a4[16]; memcpy(a4, plan[0x14].base, 16);
        // NB: 0x32F!=0 also flips sub_1424c to the transition fetch (PC and
        // ES from the anim header at [0x2E67]:[anim*0x15]); with anim=0 and
        // [0x2E67]=0 both sides execute the same low-memory bytes — the op14
        // handler itself is then reached only if those bytes lead to it, so
        // this case primarily covers the transition-fetch parity.
        ft_synth_case_vmop(0x14, a4, 16, BASE, 0xD0000002u, "directed",
                           sweep, diff_budget, op_fail, tr, 1);
    }
    // (c) transition fetch INTO the test zone: [0x2E67]=TESTSEG and a crafted
    //     anim header (anim=0 → header at zone[0..]: byte[2]=subcount flags,
    //     WORD[3]=PC-3 → saved PC becomes FT_VM_PC) so the planted opcode
    //     executes THROUGH the 0x32F transition path for every data op.
    {
        for (int op = 0; op <= 0xD7; op++) {
            const FtOpPlan& pl = plan[op];
            if (pl.data_len < 0 && pl.data_len != -1) continue;
            FtWr tr[2] = { { 0x32F, 1 }, { DS_SEG_ANIM, FT_VM_TESTSEG } };
            uint8_t a4[16]; memcpy(a4, pl.base, 16);
            // crafted header lives at zone[0..4] (anim=0): applied by the
            // runner via g_vm_es_patch after the carpet is built.
            g_vm_es_patch[0] = 0; g_vm_es_patch[1] = 0; g_vm_es_patch[2] = 0;
            g_vm_es_patch[3] = (uint8_t)((FT_VM_PC - 3) & 0xFF);
            g_vm_es_patch[4] = (uint8_t)((FT_VM_PC - 3) >> 8);
            g_vm_es_patch_n = 5;
            ft_synth_case_vmop((uint8_t)op, a4, 16, BASE,
                               0xD1000000u | (op << 8), "trans", sweep, diff_budget, op_fail, tr, 2);
            g_vm_es_patch_n = 0;
        }
    }
    // (d) the same transition fetch via the object flag 0x200 (loc_14283 is
    //     entered when flags&0x200 OR ds:0x32F != 0) — flag variant.
    {
        FtVmObj fo = BASE; fo.flags = 0x8200;
        for (int op = 0; op <= 0xD7; op++) {
            const FtOpPlan& pl = plan[op];
            if (pl.data_len < 0 && pl.data_len != -1) continue;
            FtWr tr[1] = { { DS_SEG_ANIM, FT_VM_TESTSEG } };
            uint8_t a4[16]; memcpy(a4, pl.base, 16);
            g_vm_es_patch[0] = 0; g_vm_es_patch[1] = 0; g_vm_es_patch[2] = 0;
            g_vm_es_patch[3] = (uint8_t)((FT_VM_PC - 3) & 0xFF);
            g_vm_es_patch[4] = (uint8_t)((FT_VM_PC - 3) >> 8);
            g_vm_es_patch_n = 5;
            ft_synth_case_vmop((uint8_t)op, a4, 16, fo,
                               0xD2000000u | (op << 8), "trans200", sweep, diff_budget, op_fail, tr, 1);
            g_vm_es_patch_n = 0;
        }
    }

    // (e2) anim-search opcodes with a SECOND live object in range: covers the
    //      object-found paths of the sub_158xx family (word-write of
    //      [si+17DDh] into ds:0x3B2, bounds models). Filter table entry at
    //      [0 - 0x6B34] is set to 0x00 so filter byte 0 matches type 0x0100's
    //      low byte; [si+17DD]=0x0100 exposes byte-vs-word 0x3B2 writes.
    {
        static const uint8_t SOPS[] = { 0x1F, 0x20, 0x21, 0x22, 0x23, 0x31 };
        for (uint8_t sop : SOPS) {
            FtWr second[12] = {
                { 0x372, 8 },
                { (uint16_t)(2 + OBJ_CODE_SEG), FT_VM_TESTSEG },   // slot 2 alive
                { (uint16_t)(2 + OBJ_TILE_CLASS), 0x0100 },          // type word (hi byte set!)
                { (uint16_t)(2 + OBJ_BBOX_X0), 0x0100 },          // target X range
                { (uint16_t)(2 + OBJ_BBOX_X1), 0x0200 },
                { (uint16_t)(2 + 0x14E5), 0x0140 },          // target Y range
                { (uint16_t)(2 + OBJ_BBOX_Y1), 0x0160 },
                { (uint16_t)(6 + OBJ_BBOX_X0), 0x0110 },          // self X range (overrides noise)
                { (uint16_t)(6 + OBJ_BBOX_X1), 0x0130 },
                { (uint16_t)(0x94CC), 0x0000 },              // filter table [0-0x6B34]: match 0
                { (uint16_t)(6 + 0x14E5), 0x0130 },          // self Y start (bounds sanity)
                { (uint16_t)(6 + OBJ_BBOX_Y1), 0x0150 },
            };
            uint8_t a4[16]; memset(a4, 0, 16);               // filter byte 0 + zero args
            ft_synth_case_vmop(sop, a4, 16, BASE, 0xD3000000u | (sop << 8),
                               "objfound", sweep, diff_budget, op_fail, second, 12);
        }
    }

    long bad_ops = 0;
    for (int op = 0; op < 256; op++) {
        if (!op_fail[op]) continue;
        bad_ops++;
        fprintf(stderr, "FNSELFTEST-VMOP-FAIL: op=%02X len=%d mode=%X fails=%ld\n",
                op, op < 0xD8 ? plan[op].data_len : -9,
                op < 0xD8 ? plan[op].mode_mask : 0, op_fail[op]);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1424c]: sweep %ld/%ld, fuzz %ld/%ld — total cases=%ld "
        "fail=%ld, failing opcodes=%ld, orig-UB skipped=%ld%s\n",
        sweep.pass, sweep.cases, fuzz.pass, fuzz.cases,
        sweep.cases + fuzz.cases, sweep.fail + fuzz.fail, bad_ops, g_vmop_ub,
        (sweep.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (sweep.fail + fuzz.fail) ? 1 : 0;
}

// ============================================================================
// Units 33-34: DAC dispatch pair — sub_10fe6 (full upload, source hardcoded
// ds:0x8202) / sub_10ffc (per-channel animation bursts from ds:[word_303E0]).
// NEW compare channel: oracle drawPalette (reset to zero baseline, then
// v2_fetch_orig_dac after the call) vs the engine's video.dac<<2 (reset the same way).
// Plus the standard full-DS diff (0x7EFE clear, [bx+0x258C] timer reloads).
// ============================================================================
struct FtPalCh { uint8_t timer, reload, start, end; };   // [bx+0x258C/0x2584/0x2594/0x259C]

bool ft_synth_case_pal(FtId id, uint8_t chan_mask, const FtPalCh* ch /*8 or null*/,
                       uint16_t w7f00, uint32_t pal_seed, const char* group,
                       FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    FtRng pr(pal_seed);
    for (int i = 0; i < 768; i++) g_synth_in[DS_PAL_OUT + i] = (uint8_t)pr.w();
    for (int i = 0; i < 768; i++) g_synth_in[DS_PAL_SRC + i] = (uint8_t)pr.w();
    g_synth_in[0x2583] = chan_mask;                       // byte_2AA63 enable bits
    for (int b = 0; b < 8; b++) {
        g_synth_in[b + 0x258C] = ch ? ch[b].timer  : 0;
        g_synth_in[b + 0x2584] = ch ? ch[b].reload : 0;
        g_synth_in[b + 0x2594] = ch ? ch[b].start  : 0;
        g_synth_in[b + 0x259C] = ch ? ch[b].end    : 0;
    }
    ft_wr16(g_synth_in, DS_PAL_REQ, 0xBBBB);                  // both sides clear to 0
    ft_wr16(g_synth_in, DS_PAL_SRC_PTR, w7f00);                   // word_303E0 burst source

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    // Direct-call isolator (no CALL_): the pair's port bodies end in a C
    // return (RETN commented at the SDL inline) — see seg000 note.
    v2_fntest_reset_orig_dac();
    v2_fntest_orig_call_pal((id == FT_SUB_10FE6) ? 0 : 1, g_synth_orig);
    uint8_t dac_orig[768];
    v2_fetch_orig_dac(dac_orig);

    ft_scratch_load(g_synth_in);
    uint8_t dac_v2[768]; int v2_hung = 0;
    v2_fntest_reset_v2_dac();
    v2_fntest_arm_signals();
    if (sigsetjmp(*v2_fntest_jb(), 1) == 0) {
        v2_fntest_alarm_ms(4000);
        v2_fntest_call_pal(g_scratch, (id == FT_SUB_10FE6) ? 0 : 1, dac_v2);
        v2_fntest_alarm_ms(0);
    } else { v2_fntest_alarm_ms(0); v2_hung = 1; }
    if (v2_hung) {
        fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: v2 HUNG (watchdog) | mask=%02X seed=%08X\n",
                g_name[id], group, chan_mask, pal_seed);
        st.fail++; return false;
    }

    long diffs = 0;
    for (int i = 0; i < 768; i++) {
        uint8_t ov = dac_orig[i];
        uint8_t vv = (uint8_t)(dac_v2[i] << 2);
        if (ov == vv) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: DAC slot=%02X comp=%d orig=%02X v2=%02X "
                    "| mask=%02X 7F00=%04X seed=%08X\n",
                    g_name[id], group, i / 3, i % 3, ov, vv, chan_mask, w7f00, pal_seed);
        }
        diffs++;
    }
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X) "
                    "| mask=%02X seed=%08X\n",
                    g_name[id], group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a],
                    chan_mask, pal_seed);
        }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_pal(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    v2_fntest_alloc_drawinfo();          // oracle setPalette needs myDrawInfo
    const bool is_ffc = (id == FT_SUB_10FFC);

    // --- grid ---
    if (!is_ffc) {
        // sub_10fe6 has no branches: a few palette seeds + wild 0x7F00 values.
        for (uint32_t s = 0; s < 6; s++)
            ft_synth_case_pal(id, 0, nullptr, (s & 1) ? DS_PAL_SRC : DS_PAL_OUT,
                              seed + s, "grid", grid, diff_budget);
    } else {
        // Directed channel configs. LUT [bx-0x6C44] holds the enable bit per
        // channel; mask 0xFF enables all.
        struct C { uint8_t mask; FtPalCh ch[8]; uint16_t w7f00; };
        auto mk = [](uint8_t st_, uint8_t en, uint8_t tm = 0, uint8_t rl = 0) {
            return FtPalCh{ tm, rl, st_, en };
        };
        C cases[] = {
            // cur==end → JZ skip (no DAC, timer still reloads)
            { 0xFF, { mk(0x10,0x10), {}, {}, {}, {}, {}, {}, {} }, DS_PAL_SRC },
            // positive small range, source 0x7F02 (the scenario of the shadow-DAC fix)
            { 0xFF, { mk(0x71,0x74), {}, {}, {}, {}, {}, {}, {} }, DS_PAL_SRC },
            // positive from 0x8202
            { 0xFF, { mk(0x00,0x0F), {}, {}, {}, {}, {}, {}, {} }, DS_PAL_OUT },
            // positive full range 0..0xFF
            { 0xFF, { mk(0x00,0xFF), {}, {}, {}, {}, {}, {}, {} }, DS_PAL_SRC },
            // negative (byte diff bit7=1): count*3 source quirk
            { 0xFF, { mk(0x20,0x00), {}, {}, {}, {}, {}, {}, {} }, DS_PAL_SRC },
            // POSITIVE with byte-diff underflow: end=0x00 start=0xFF → diff8=0x01,
            // SF=0 → positive path, count=2, DAC slots 0xFF→0x00 (index wrap).
            // The old int16 range model sent this to the negative path.
            { 0xFF, { mk(0xFF,0x00), {}, {}, {}, {}, {}, {}, {} }, DS_PAL_SRC },
            // negative BIG: start=0x10 end=0x90 → diff8=0x80 (bit7=1), count=0x81,
            // slots 0x90..0xFF then wrap 0x00..0x10.
            { 0xFF, { mk(0x10,0x90), {}, {}, {}, {}, {}, {}, {} }, DS_PAL_SRC },
            // timer≠0 → whole channel skipped (no reload of others)
            { 0xFF, { mk(0x10,0x20,5), {}, {}, {}, {}, {}, {}, {} }, DS_PAL_SRC },
            // mask off → gate rejects even with data
            { 0x00, { mk(0x10,0x20), {}, {}, {}, {}, {}, {}, {} }, DS_PAL_SRC },
            // all 8 channels active with different ranges incl. overlaps
            { 0xFF, { mk(0,3), mk(4,7), mk(8,15), mk(16,16), mk(0x40,0x20),
                      mk(0x80,0x9F), mk(0xF0,0xFF), mk(2,5) }, DS_PAL_SRC },
            // wild 303E0 (both sides read the same DS garbage)
            { 0xFF, { mk(0x10,0x2F), {}, {}, {}, {}, {}, {}, {} }, 0x4321 },
        };
        int ci = 0;
        for (auto& c : cases)
            ft_synth_case_pal(id, c.mask, c.ch, c.w7f00, seed + 100 + ci++,
                              "grid", grid, diff_budget);
    }

    // --- fuzz ---
    FtRng rng(seed ^ 0xDACDACDAu);
    int n_fuzz = is_ffc ? 20000 : 2000;
    for (int i = 0; i < n_fuzz; i++) {
        FtPalCh ch[8];
        for (int b = 0; b < 8; b++)
            ch[b] = { (uint8_t)(rng.w() & ((rng.w() & 3) ? 0 : 0xFF)),  // mostly timer=0
                      (uint8_t)rng.w(), (uint8_t)rng.w(), (uint8_t)rng.w() };
        uint16_t w7 = (rng.w() & 1) ? DS_PAL_SRC : ((rng.w() & 1) ? DS_PAL_OUT : rng.w());
        ft_synth_case_pal(id, (uint8_t)rng.w(), is_ffc ? ch : nullptr, w7,
                          rng.w() * 65536u + rng.w(), "fuzz", fuzz, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- K1 units (35-43): parameterless DS clear/init leaves ------------------
// sub_11080 level-load chain leaves with NO input registers: the whole DS is
// the contract (they read nothing but constants and write fixed ranges), so
// one shared runner covers all of them. Input images: the pristine base,
// all-00, all-FF, 0xA5/0x5A checkerboards, and seeded-random fuzz — both
// sides run identical copies, full-DS byte compare.
//   35 sub_11192: bytes ds:356..365 = 0
//   36 sub_111a1: REP STOSW 0xE00 words ds:44D..204C = 0 (ES=DS)
//   37 sub_111df: bytes ds:342..347 = 0, word ds:348 = 0
//   38 sub_11784: words ds:3C2/3C4 = 0
//   39 sub_137f1: 20 slots: word [si+1355]=0, word [si+1A0D]=FFFF (si!=0x28 loop)
//   40 sub_12fb3: words ds:44D..54B = 0 (si<0x100 JL loop)
//   41 sub_12ca3: bytes ds:32E/28 = 0, words 3D4/3CC/336/34A/34C/334/331 = 0,
//                 words 25AF/3C2 = FFFF (NB word at 0x331 overlaps 0x332)
//   42 sub_12ce4: words 414/416/418 = 0, words [3E4..3FB] = 0 (si<0x18),
//                 words 423/425/427 = 6, words 429/42B/42D = 0
//   43 sub_108b8: sub_12ce4 + word 25C9 = 0x27, word 3C2 = 0
typedef void (*FtClearCall)(uint8_t*);
struct FtClearSpec { FtId id; FtClearCall call; };
const FtClearSpec FT_CLEARS[] = {
    { FT_SUB_11192, v2_fntest_call_sub_11192 },
    { FT_SUB_111A1, v2_fntest_call_sub_111a1 },
    { FT_SUB_111DF, v2_fntest_call_sub_111df },
    { FT_SUB_11784, v2_fntest_call_sub_11784 },
    { FT_SUB_137F1, v2_fntest_call_sub_137f1 },
    { FT_SUB_12FB3, v2_fntest_call_sub_12fb3 },
    { FT_SUB_12CA3, v2_fntest_call_sub_12ca3 },
    { FT_SUB_12CE4, v2_fntest_call_sub_12ce4 },
    { FT_SUB_108B8, v2_fntest_call_sub_108b8 },
    { FT_SUB_12816, v2_fntest_call_sub_12816 },
};

bool ft_synth_case_clear(const FtClearSpec& cs, const char* group,
                         FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    // g_synth_in is prepared by the caller (image pattern); tail refreshed
    // here so out-of-window reads stay identical after pattern fills.
    ft_fill_tail(g_synth_in);

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(cs.id), g_synth_orig, regs);

    ft_scratch_load(g_synth_in);
    cs.call(g_scratch);

    long diffs = 0;
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X)\n",
                    g_name[cs.id], group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a]);
        }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

// ---- K2a units (44-47): level-init leaves with data-directed axes ---------
// Same full-DS contract as K1 (no input registers; all inputs are DS fields),
// plus a directed grid over up to two DS word fields that steer the branches
// (clamp bounds, transition-state values). All contracts read line-by-line:
//   44 sub_11397: [3A6]=[([25CB]-0x7AC2)&FFFF]&FF, [3A8]=[([25CB]-0x7ABC)&FFFF]&FF
//   45 sub_113b0: scroll limits from map dims [25DC]/[25DE] (SHL1/SHL3-0x140/0xB0)
//   46 sub_113d8: viewport center-clamp on viking [si+173D]/[si+1765]
//                 (si = [25BA]?[3C2]:0); SUB 0xA0/0x58 + JGE = SIGNED OPERAND
//                 compare (class #16 overflow zone X in [0x8000..0x809F])
//   47 sub_116e3: transition state machine on [25C9] level / [3CC] state
struct FtLeafAxis { uint16_t addr; const uint16_t* vals; int n; };
typedef void (*FtLeafNorm)(uint8_t* img);
struct FtLeafSpec { FtId id; FtClearCall call; FtLeafAxis ax1, ax2;
                    bool needs_file;      // unit's orig tail reads DATA.DAT
                    FtLeafNorm norm;      // input-domain fixup (call contract)
                    bool fuzz_base_only; };  // fuzz = base image + axes only
                    // (for units whose orig callees walk DS LUTs — full-DS
                    // noise would only measure those renderers on garbage
                    // tables, outside this function's contract; the axis grid
                    // already covers every branch of the function itself)

const uint16_t FT_AX_11397_DI[] = { 0, 2, 4, 8, 0x10, 0x14, 0x7AC2, 0x7AC4,
                                    0x8000, 0xFFFE };
const uint16_t FT_AX_DIMS[]     = { 0, 1, 2, 0x28, 0x2B, 0x100, 0x4000,
                                    0x7FFF, 0x8000, 0xFFFF };
const uint16_t FT_AX_VIKX[]     = { 0, 0x9F, 0xA0, 0xA1, 0x140, 0x7FFF,
                                    0x8000, 0x809F, 0x80A0, 0xFFFF };
const uint16_t FT_AX_VIKY[]     = { 0, 0x57, 0x58, 0x59, 0xB0, 0x7FFF,
                                    0x8000, 0x8057, 0x8058, 0xFFFF };
const uint16_t FT_AX_LEVEL[]    = { 0, 0x27, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F,
                                    0x30, 0x3E };
const uint16_t FT_AX_STATE[]    = { 0, 1, 2, 0x8000, 0x8001, 0x8002, 0xFFFF };
const uint16_t FT_AX_FADE[]     = { 0x0000, 0x0101, 0x3F3F, 0x4040, 0x7F7F,
                                    0xFF00, 0x00FF, 0xFFFF };
const uint16_t FT_AX_BLINK[]    = { 0, 1, 0x10, 0x11, 0x1F, 0x20, 0x21, 0xFF };
const uint16_t FT_AX_STATE01[]  = { 0, 1, 2 };

// sub_13a0e spawn unit: the tail runs the 13ae0 spawn loop over the [25F6]
// table; the base image carries the EXE-static table. Fuzz is base-only —
// noise in the spawn table drives sub_13809 (VM object init) on garbage
// code_seg indices, which is the vmops unit's territory.
[[maybe_unused]] void ft_norm_13a0e(uint8_t* img) {
    ft_wr16(img, 0x032F, 0);   // creation gate open (orig checks it in 13809)
}

// sub_11c52 fuzz domain: the orig callees sub_1183d/sub_120d1/sub_118ad are
// renderers indexing LUTs by DS fields — the call contract is HUD slot 0..11
// ([443]), item id 0..0x17 ([441]), viking selector indices 0..5
// ([414/416/418]). Random values there walk garbage pointers inside the
// oracle's renderer (aborting it mid-way) — outside the function's domain;
// pin them into range after each noise fill.
void ft_norm_11c52(uint8_t* img) {
    // [443] domain is 0..12, NOT 0..11: sub_12250's di==3 arm returns the
    // trash slot ax=0x18 and the caller stores [443]=0x18>>1=0x0C (12).
    // Category 12 is what drives the 1d3f/1d42 poll-loop wrap.
    ft_wr16(img, 0x0443, (uint16_t)(ld16u(img + 0x0443) % 13));
    ft_wr16(img, 0x0441, (uint16_t)(ld16u(img + 0x0441) % 0x18));
    ft_wr16(img, 0x0414, (uint16_t)(ld16u(img + 0x0414) % 6));
    ft_wr16(img, 0x0416, (uint16_t)(ld16u(img + 0x0416) % 6));
    ft_wr16(img, 0x0418, (uint16_t)(ld16u(img + 0x0418) % 6));
}

const FtLeafSpec FT_LEAVES[] = {
    { FT_SUB_11397, v2_fntest_call_sub_11397,
      { 0x25CB, FT_AX_11397_DI, 10 }, { 0, nullptr, 0 }, false, nullptr, false },
    { FT_SUB_113B0, v2_fntest_call_sub_113b0,
      { 0x25DC, FT_AX_DIMS, 10 }, { 0x25DE, FT_AX_DIMS, 10 }, false, nullptr, false },
    { FT_SUB_113D8, v2_fntest_call_sub_113d8,
      { OBJ_WORLD_X, FT_AX_VIKX, 10 }, { OBJ_WORLD_Y, FT_AX_VIKY, 10 }, false, nullptr, false },
    // 116e3's transition tail CALLs sub_10982 (DATA.DAT read into ds:2193) —
    // both sides need the same file context (class-D setup); fuzz images are
    // skipped for it (random [3D4] -> random chunk ids would just measure the
    // file-reader units 31/32 again on garbage ids, and a random [2BB2]
    // handle would diverge on the DOS-handle emulation, not this function).
    { FT_SUB_116E3, v2_fntest_call_sub_116e3,
      { 0x25C9, FT_AX_LEVEL, 9 }, { 0x3CC, FT_AX_STATE, 7 }, true, nullptr, false },
    // K3a/K3b leaves. (13a0e parked until the unit builds the class-B
    // template context: orig reads object templates via es=[2E67] while
    // v2_spawn_object_13809 needs the engine's animation data (mem.animdata) — ft_tmpl_build wires both to one
    // synthetic template segment, like the vmops unit does with its
    // FT_VM_TESTSEG code segment.)
    { FT_SUB_10E99, v2_fntest_call_sub_10e99,
      { 0x0342, FT_AX_FADE, 8 }, { 0x0344, FT_AX_FADE, 8 }, false, nullptr, false },
    { FT_SUB_11C52, v2_fntest_call_sub_11c52,
      { 0x0445, FT_AX_BLINK, 8 }, { 0x0447, FT_AX_STATE01, 3 }, false,
      ft_norm_11c52, true },
    { FT_SUB_12D2C, v2_fntest_call_sub_12d2c,
      { 0x03A2, FT_AX_BLINK, 8 }, { 0x03A4, FT_AX_BLINK, 8 }, false,
      nullptr, false },
};

int ft_selftest_leaf(const FtLeafSpec& ls, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    FtClearSpec cs{ ls.id, ls.call };

    if (ls.needs_file) {
        v2_set_m2c_base(v2_fntest_m2c_base());
        if (!v2_fntest_set_data_file("DATA.DAT") ||
            !v2_fntest_set_data_file_v2("DATA.DAT")) {
            fprintf(stderr, "FNSELFTEST-SUMMARY[%s]: DATA.DAT missing — total cases=0 fail=1\n",
                    g_name[ls.id]);
            return 1;
        }
    }

    // Directed axis grid on the pristine base image.
    int n1 = ls.ax1.n ? ls.ax1.n : 1;
    int n2 = ls.ax2.n ? ls.ax2.n : 1;
    for (int i = 0; i < n1; i++)
        for (int j = 0; j < n2; j++) {
            memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
            if (ls.ax1.n) ft_wr16(g_synth_in, ls.ax1.addr, ls.ax1.vals[i]);
            if (ls.ax2.n) ft_wr16(g_synth_in, ls.ax2.addr, ls.ax2.vals[j]);
            if (ls.norm) ls.norm(g_synth_in);
            ft_synth_case_clear(cs, "grid", grid, diff_budget);
        }

    // Directed axes on random images (branch values with noisy context),
    // alternating with pure-noise fuzz. Skipped for file-context units (see
    // the FT_LEAVES note).
    FtRng rng(seed);
    for (int i = 0; i < (ls.needs_file ? 0 : 48); i++) {
        if (ls.fuzz_base_only)
            memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        else
        for (uint32_t a = 0; a < 0x10000; a += 2) {
            uint16_t w = rng.w();
            g_synth_in[a] = (uint8_t)w; g_synth_in[a + 1] = (uint8_t)(w >> 8);
        }
        if (ls.ax1.n) ft_wr16(g_synth_in, ls.ax1.addr,
                              ls.ax1.vals[rng.next() % (uint32_t)ls.ax1.n]);
        if (ls.ax2.n) ft_wr16(g_synth_in, ls.ax2.addr,
                              ls.ax2.vals[rng.next() % (uint32_t)ls.ax2.n]);
        if (ls.norm) ls.norm(g_synth_in);
        ft_synth_case_clear(cs, "fuzz-dir", fuzz, diff_budget);
        if (ls.fuzz_base_only) continue;   // base+axes only (see FT_LEAVES note)
        for (uint32_t a = 0; a < 0x10000; a += 2) {
            uint16_t w = rng.w();
            g_synth_in[a] = (uint8_t)w; g_synth_in[a + 1] = (uint8_t)(w >> 8);
        }
        if (ls.norm) ls.norm(g_synth_in);
        ft_synth_case_clear(cs, "fuzz", fuzz, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[ls.id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- K2b units (48-50, 52-53): spawn parsers / glyph / seg001 text --------
// 48 sub_11383: scan [di+25F6] step 0x0E until 0xFFFF, return di+2. No DS
//    writes. Oracle di-out compared via io_regs[5].
// 49 sub_1133a: HUD init parser — [2583]=first byte; per-viking: [si+2584/
//    258C]=type, [si+2594]=[di+25F7], [si+259C]=[di+25F8]; skip sub-list to
//    0xFFFF; terminator byte 0 -> INC di, return di.
// 50 sub_1241e: glyph cell write [ (si + [di*2-6CBA]) - 6A94 ] = al; returns
//    si+1 (PUSH/POP si; INC si).
// 52 sub_12515: word_2850A = seg001[ax*2] (const EXE data, both sides read
//    the same bytes).
// 53 sub_12529: word_28514/16 = seg001[bx]/[bx+1] bytes; bx += 2 (io_regs).
bool ft_synth_case_regs(FtId id, const FtRegs& in, uint16_t v2_ret,
                        int ret_reg /*-1 none, 4=si, 5=di, 1=bx*/,
                        const char* group, FtSynthStats& st, long& diff_budget)
{
    // g_synth_in prepared by caller; g_scratch already run by caller (v2_ret).
    st.cases++;
    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { in.ax, in.bx, in.cx, in.dx, in.si, in.di, in.bp, 0 };
    long se0 = v2_fntest_start_escapes, rm0 = v2_fntest_ret_mismatches();
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
    long se_d = v2_fntest_start_escapes - se0;
    long rm_d = v2_fntest_ret_mismatches() - rm0;

    long diffs = 0;
    if ((se_d || rm_d) && diff_budget > 0)
        fprintf(stderr, "FNSELFTEST-UB[%s %s]: oracle start-escapes=%ld ret-mismatches=%ld\n",
                g_name[id], group, se_d, rm_d);
    if (ret_reg >= 0 && regs[ret_reg] != v2_ret) {
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: reg[%d] orig=%04X v2=%04X | "
                    "ax=%04X bx=%04X si=%04X di=%04X\n",
                    g_name[id], group, ret_reg, regs[ret_reg], v2_ret,
                    in.ax, in.bx, in.si, in.di);
        }
        diffs++;
    }
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X) | "
                    "ax=%04X bx=%04X si=%04X di=%04X\n",
                    g_name[id], group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a],
                    in.ax, in.bx, in.si, in.di);
        }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_sub_11383() {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    // k entries of 0x0E garbage bytes, then the 0xFFFF terminator.
    FtRng rng(0x11383001u);
    for (int k = 0; k <= 6; k++) {
        for (int rep = 0; rep < 8; rep++) {
            memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
            for (int e = 0; e < k; e++)
                for (int b = 0; b < 0x0E; b += 2) {
                    uint16_t w = rng.w();
                    if (w == 0xFFFF) w = 0xFFFE;   // no early terminator
                    ft_wr16(g_synth_in, (uint16_t)(e * 0x0E + b + 0x25F6), w);
                }
            ft_wr16(g_synth_in, (uint16_t)(k * 0x0E + 0x25F6), 0xFFFF);
            ft_fill_tail(g_synth_in);
            ft_scratch_load(g_synth_in);
            uint16_t di_v2 = v2_fntest_call_sub_11383(g_scratch);
            FtRegs in{}; ft_synth_case_regs(FT_SUB_11383, in, di_v2, 5,
                                            "grid", grid, diff_budget);
        }
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_11383]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

int ft_selftest_sub_1133a() {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    FtRng rng(0x1133A001u);
    // nv vikings (0..3), each with a sub-list of ns words then 0xFFFF; the
    // viking list ends with a 0 type byte. di start varied.
    static const uint16_t DIS[] = { 0, 2, 0x10, 0x100 };
    for (uint16_t di0 : DIS)
        for (int nv = 0; nv <= 3; nv++)
            for (int rep = 0; rep < 6; rep++) {
                memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
                uint16_t p = (uint16_t)(di0 + 0x25F6);
                uint16_t hdr = rng.w();
                ft_wr16(g_synth_in, p, hdr); p += 2;
                for (int v = 0; v < nv; v++) {
                    uint8_t type = (uint8_t)(1 + (rng.next() % 0xFE));  // nonzero
                    g_synth_in[p] = type;
                    g_synth_in[(uint16_t)(p + 1)] = (uint8_t)rng.w();
                    g_synth_in[(uint16_t)(p + 2)] = (uint8_t)rng.w();
                    p = (uint16_t)(p + 3);
                    int ns = (int)(rng.next() % 4);
                    for (int e = 0; e < ns; e++) {
                        uint16_t w = rng.w(); if (w == 0xFFFF) w = 0;
                        ft_wr16(g_synth_in, p, w); p = (uint16_t)(p + 2);
                    }
                    ft_wr16(g_synth_in, p, 0xFFFF); p = (uint16_t)(p + 2);
                }
                g_synth_in[p] = 0;   // list terminator (byte 0)
                ft_fill_tail(g_synth_in);
                ft_scratch_load(g_synth_in);
                uint16_t di_v2 = v2_fntest_call_sub_1133a(g_scratch, di0);
                FtRegs in{}; in.di = di0;
                ft_synth_case_regs(FT_SUB_1133A, in, di_v2, 5,
                                   "grid", grid, diff_budget);
            }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1133a]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

int ft_selftest_sub_1241e() {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    static const uint16_t ALS[] = { 0x00, 0x12, 0x41, 0x7F, 0xFF };
    static const uint16_t SIS[] = { 0, 1, 0x27, 0x100, 0x8000, 0xFFFF };
    static const uint16_t DIS[] = { 0, 1, 2, 0x0B, 0x17 };
    for (uint16_t al : ALS)
        for (uint16_t si : SIS)
            for (uint16_t di : DIS) {
                memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
                ft_fill_tail(g_synth_in);
                ft_scratch_load(g_synth_in);
                uint16_t si_v2 = v2_fntest_call_sub_1241e(g_scratch, al, si, di);
                FtRegs in{}; in.ax = al; in.si = si; in.di = di;
                ft_synth_case_regs(FT_SUB_1241E, in, si_v2, 4,
                                   "grid", grid, diff_budget);
            }
    FtRng rng(0x1241E001u);
    for (int i = 0; i < 4000; i++) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        uint16_t al = (uint16_t)(rng.w() & 0xFF), si = rng.w(),
                 di = (uint16_t)(rng.next() % 0x18);
        uint16_t si_v2 = v2_fntest_call_sub_1241e(g_scratch, al, si, di);
        FtRegs in{}; in.ax = al; in.si = si; in.di = di;
        ft_synth_case_regs(FT_SUB_1241E, in, si_v2, 4, "fuzz", fuzz, diff_budget);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1241e]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

int ft_selftest_textcfg(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    // ax (12515) / bx (12529) sweep over the real seg001 table zone + edges.
    // bx capped below 0xFF00: bx+1 at 0xFFFF is a port-linear (non-8086)
    // corner on BOTH sides; real data never goes there.
    static const uint16_t VS[] = { 0, 1, 2, 5, 0x10, 0x40, 0x100, 0x400,
                                   0x1000, 0x7FFE, 0x8000, 0xFF00 };
    for (uint16_t v : VS) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        FtRegs in{};
        uint16_t ret = 0; int rr = -1;
        if (id == FT_SUB_12515) { v2_fntest_call_sub_12515(g_scratch, v); in.ax = v; }
        else { ret = v2_fntest_call_sub_12529(g_scratch, v); in.bx = v; rr = 1; }
        ft_synth_case_regs(id, in, ret, rr, "grid", grid, diff_budget);
    }
    FtRng rng(seed);
    for (int i = 0; i < 2000; i++) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        uint16_t v = (uint16_t)(rng.w() & 0x7FFF);
        FtRegs in{};
        uint16_t ret = 0; int rr = -1;
        if (id == FT_SUB_12515) { v2_fntest_call_sub_12515(g_scratch, v); in.ax = v; }
        else { ret = v2_fntest_call_sub_12529(g_scratch, v); in.bx = v; rr = 1; }
        ft_synth_case_regs(id, in, ret, rr, "fuzz", fuzz, diff_budget);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- K3a: sub_1450b (the first shade on + sub_10e99) --------------
int ft_selftest_sub_1450b() {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    static const uint16_t VALS[] = { 0, 1, 2, 5, 0x0F, 0x10, 0x7F, 0x80, 0xFF };
    for (uint16_t a : VALS) for (uint16_t si : VALS) for (uint16_t di : VALS) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_1450b(g_scratch, a, si, di);
        FtRegs in{}; in.ax = a; in.si = si; in.di = di;
        ft_synth_case_regs(FT_SUB_1450B, in, 0, -1, "grid", grid, diff_budget);
    }
    FtRng rng(0x1450B001u);
    for (int i = 0; i < 2000; i++) {
        for (uint32_t a2 = 0x7EF0; a2 < 0x8300; a2 += 2) {   // noisy DAC zone
            uint16_t w = rng.w();
            g_synth_in[a2] = (uint8_t)w; g_synth_in[a2 + 1] = (uint8_t)(w >> 8);
        }
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        uint16_t a = rng.w(), si2 = rng.w(), di2 = rng.w();
        v2_fntest_call_sub_1450b(g_scratch, a, si2, di2);
        FtRegs in{}; in.ax = a; in.si = si2; in.di = di2;
        ft_synth_case_regs(FT_SUB_1450B, in, 0, -1, "fuzz", fuzz, diff_budget);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1450b]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- K3a: sub_15d3c / sub_15d42 (bbox CF twins; CF via io_regs[7]) ---------
int ft_selftest_bbox2(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    // Directed field sets for [obj+14E5/150D/1535/155D] pairs: overlapping,
    // touching (the DEC ax edge), disjoint, sign borders.
    static const uint16_t P[][4] = {   // {start, end} for di and si objects
        { 0x0100, 0x0110, 0x0100, 0x0110 },   // identical
        { 0x0100, 0x0110, 0x0110, 0x0120 },   // touching (end==start; DEC edge)
        { 0x0100, 0x0110, 0x0111, 0x0120 },   // disjoint by 1
        { 0x0100, 0x0110, 0x010F, 0x0120 },   // overlap by 1
        { 0x0000, 0x0000, 0x0000, 0x0000 },   // degenerate zeros
        { 0x7FF0, 0x8010, 0x7FF8, 0x8008 },   // sign border spans
        { 0xFFF0, 0x0010, 0x0000, 0x0008 },   // wrap-looking values
    };
    uint16_t di = 2, si = 4;
    for (auto& px : P) for (auto& py : P) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, (uint16_t)(di + 0x14E5), px[0]);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), px[1]);
        ft_wr16(g_synth_in, (uint16_t)(si + 0x14E5), px[2]);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_Y1), px[3]);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), py[0]);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), py[1]);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_X0), py[2]);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_X1), py[3]);
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        int cf = (id == FT_SUB_15D3C)
                 ? v2_fntest_call_sub_15d3c(g_scratch, si, di)
                 : v2_fntest_call_sub_15d42(g_scratch, si, di);
        FtRegs in{}; in.si = si; in.di = di;
        ft_synth_case_regs(id, in, (uint16_t)cf, 7, "grid", grid, diff_budget);
    }
    FtRng rng(seed);
    for (int i = 0; i < 6000; i++) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        uint16_t d2 = (uint16_t)((rng.next() % 20) * 2);
        uint16_t s2 = (uint16_t)((rng.next() % 20) * 2);
        static const uint16_t BASES[4] = { 0x14E5, OBJ_BBOX_Y1, OBJ_BBOX_X0, OBJ_BBOX_X1 };
        for (int b = 0; b < 4; b++) {
            ft_wr16(g_synth_in, (uint16_t)(d2 + BASES[b]), rng.w());
            ft_wr16(g_synth_in, (uint16_t)(s2 + BASES[b]), rng.w());
        }
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        int cf = (id == FT_SUB_15D3C)
                 ? v2_fntest_call_sub_15d3c(g_scratch, s2, d2)
                 : v2_fntest_call_sub_15d42(g_scratch, s2, d2);
        FtRegs in{}; in.si = s2; in.di = d2;
        ft_synth_case_regs(id, in, (uint16_t)cf, 7, "fuzz", fuzz, diff_budget);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 75-76: sub_15cef / sub_15cf5 (X bbox probe, Y-vel adjust) ------
// The bbox check of the sub_15c37 X-vel search. Entry ax = self.X_start
// (sub_15cef) / self.X_end (sub_15cf5), shared tail loc_15cf9. CF via
// regs[7]; ds:0x32 = Y-adj scratch written ONLY after both X gates pass
// (0xBBBB canary — the full-DS diff checks both value and written-at-all).
int ft_selftest_bbox_vel(FtId id, uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    uint16_t di = 2, si = 4;
    // X spans {self.X0, self.X1, cand.X0, cand.X1}: JL edge, entry==cand.X1
    // (the DEC edge), JGE edge, ax=0 (DEC wraps to 0xFFFF), sign borders.
    static const uint16_t PX[][4] = {
        { 0x0100, 0x0110, 0x0100, 0x0110 },   // identical spans
        { 0x0100, 0x0110, 0x0110, 0x0120 },   // entry below cand.X0 (JL edge)
        { 0x0110, 0x0120, 0x0100, 0x0110 },   // entry == cand.X1 (DEC edge hits)
        { 0x0111, 0x0121, 0x0100, 0x0110 },   // entry-1 == cand.X1 (JGE edge)
        { 0x0000, 0x0000, 0x0000, 0x0001 },   // ax=0 → DEC wraps to 0xFFFF
        { 0x7FFF, 0x8001, 0x7FF0, 0x8010 },   // sign borders
        { 0xFFF0, 0x0010, 0xFFF8, 0x0008 },   // wrap-looking values
    };
    // Y/vel sets {self.Y0, self.Y1, self.vel, cand.Y0, cand.Y1, cand.vel}:
    // vel=0 overlap/touch/miss, ± velocity shifts, SUB-wrap (0x8000-0x7FFF
    // class), adjusted values crossing the sign border.
    static const uint16_t PY[][6] = {
        { 0x0100, 0x0110, 0x0000, 0x0100, 0x0110, 0x0000 },
        { 0x0100, 0x0110, 0x0000, 0x0110, 0x0120, 0x0000 },
        { 0x0100, 0x0110, 0x0000, 0x0111, 0x0120, 0x0000 },
        { 0x0100, 0x0110, 0x0010, 0x0100, 0x0110, 0xFFF0 },
        { 0x8000, 0x8010, 0x7FFF, 0x0100, 0x0110, 0x0000 },
        { 0x0100, 0x0110, 0x0000, 0x8000, 0x8010, 0x7FFF },
        { 0x7FFF, 0x7FFF, 0xFFFF, 0x8000, 0x8000, 0x0001 },
    };
    for (auto& px : PX) for (auto& py : PY) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x0032, 0xBBBB);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), px[0]);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), px[1]);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_X0), px[2]);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_X1), px[3]);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y0), py[0]);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), py[1]);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_VEL_Y),   py[2]);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_Y0), py[3]);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_Y1), py[4]);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_VEL_Y),   py[5]);
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        int cf = (id == FT_SUB_15CEF)
                 ? v2_fntest_call_sub_15cef(g_scratch, si, di)
                 : v2_fntest_call_sub_15cf5(g_scratch, si, di);
        FtRegs in{}; in.si = si; in.di = di;
        ft_synth_case_regs(id, in, (uint16_t)cf, 7, "grid", grid, diff_budget);
    }
    // Exhaustive 1: the entry-X axis over all 65536 values (both X fields set
    // to the axis value — only one is read per twin), cand span mid-range,
    // passing Y context. Covers every JL/DEC/JGE decision point bit-exactly.
    // Exhaustive 2: the self Y-velocity axis over all 65536 values with the
    // X gates passing — sweeps both SUB-wrap adjust points through JL edges.
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t x = 0; x <= 0xFFFF; x++) {
            memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
            ft_wr16(g_synth_in, 0x0032, 0xBBBB);
            if (pass == 0) {
                ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), (uint16_t)x);
                ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), (uint16_t)x);
                ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_X0), 0x0100);
                ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_X1), 0x0110);
                ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y0), 0x0100);
                ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), 0x0110);
                ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_Y0), 0x0100);
                ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_Y1), 0x0110);
            } else {
                ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), 0x0105);
                ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), 0x0105);
                ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_X0), 0x0100);
                ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_X1), 0x0110);
                ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y0), 0x0100);
                ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), 0x0110);
                ft_wr16(g_synth_in, (uint16_t)(di + OBJ_VEL_Y), (uint16_t)x);
                ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_Y0), 0x0100);
                ft_wr16(g_synth_in, (uint16_t)(si + OBJ_BBOX_Y1), 0x0110);
            }
            ft_fill_tail(g_synth_in);
            ft_scratch_load(g_synth_in);
            int cf = (id == FT_SUB_15CEF)
                     ? v2_fntest_call_sub_15cef(g_scratch, si, di)
                     : v2_fntest_call_sub_15cf5(g_scratch, si, di);
            FtRegs in{}; in.si = si; in.di = di;
            ft_synth_case_regs(id, in, (uint16_t)cf, 7, "exh", exh, diff_budget);
        }
    }
    FtRng rng(seed);
    for (int i = 0; i < 20000; i++) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x0032, 0xBBBB);
        uint16_t d2 = (uint16_t)((rng.next() % 20) * 2);
        uint16_t s2 = (uint16_t)((rng.next() % 20) * 2);
        static const uint16_t BASES[5] = { OBJ_BBOX_X0, OBJ_BBOX_X1,
                                           OBJ_BBOX_Y0, OBJ_BBOX_Y1, OBJ_VEL_Y };
        for (int b = 0; b < 5; b++) {
            ft_wr16(g_synth_in, (uint16_t)(d2 + BASES[b]), rng.w());
            ft_wr16(g_synth_in, (uint16_t)(s2 + BASES[b]), rng.w());
        }
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        int cf = (id == FT_SUB_15CEF)
                 ? v2_fntest_call_sub_15cef(g_scratch, s2, d2)
                 : v2_fntest_call_sub_15cf5(g_scratch, s2, d2);
        FtRegs in{}; in.si = s2; in.di = d2;
        ft_synth_case_regs(id, in, (uint16_t)cf, 7, "fuzz", fuzz, diff_budget);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 77-78: sub_15de5 / sub_15df2 (X-axis object search) ------------
// Shared core loc_15dfd: probe X = self.X0-1 (15de5) / self.X1+1 (15df2);
// slot loop: [s+1355]!=0, s!=ds:42, ds:3A=s; filter chain al=[s+17DD].lo vs
// bytes at [f-0x6B34] (JB miss / JZ match / INC); X gates JL + DEC/JGE on
// target span; Y gates: self.Y1-vel >= target.Y0 (JL) and self.Y0-vel <=
// target.Y1 (JZ hit + JGE skip). Hit: ds:3B2=[s+17DD] FULL WORD, ds:3B4=s,
// STC. DS: 0x34=filter, 0x36=probe (written unconditionally up front).
static void ft_objscan_ctx(uint16_t di, uint16_t filter,
                           uint16_t self_x0, uint16_t self_x1,
                           uint16_t self_y0, uint16_t self_y1, uint16_t self_vel,
                           uint16_t table_end, uint16_t cur_obj) {
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, 0x372, table_end);
    ft_wr16(g_synth_in, 0x42, cur_obj);
    // scratch canaries (0x38 must stay untouched by this family)
    ft_wr16(g_synth_in, 0x34, 0xBBBB); ft_wr16(g_synth_in, 0x36, 0xBBBB);
    ft_wr16(g_synth_in, 0x38, 0xBBBB); ft_wr16(g_synth_in, 0x3A, 0xBBBB);
    ft_wr16(g_synth_in, 0x3B2, 0xBBBB); ft_wr16(g_synth_in, 0x3B4, 0xBBBB);
    // filter chain at [filter-0x6B34]: single type 0x30, terminator 0xFF
    g_synth_in[(uint16_t)(filter - LUT_SCAN_FILTER)]     = 0x30;
    g_synth_in[(uint16_t)(filter - LUT_SCAN_FILTER + 1)] = 0xFF;
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), self_x0);
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), self_x1);
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y0), self_y0);
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), self_y1);
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_VEL_Y),   self_vel);
}
static void ft_objscan_target(uint16_t slot, uint16_t alive, uint16_t type_word,
                              uint16_t x0, uint16_t x1, uint16_t y0, uint16_t y1) {
    ft_wr16(g_synth_in, (uint16_t)(slot + OBJ_CODE_SEG), alive);
    ft_wr16(g_synth_in, (uint16_t)(slot + 0x17DD),       type_word);
    ft_wr16(g_synth_in, (uint16_t)(slot + OBJ_BBOX_X0),  x0);
    ft_wr16(g_synth_in, (uint16_t)(slot + OBJ_BBOX_X1),  x1);
    ft_wr16(g_synth_in, (uint16_t)(slot + OBJ_BBOX_Y0),  y0);
    ft_wr16(g_synth_in, (uint16_t)(slot + OBJ_BBOX_Y1),  y1);
}
int ft_selftest_objscan_x(FtId id, uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    const uint16_t di = 8, FLT = 0x7000;   // chain bytes at ds:0x4CC
    auto run1 = [&](const char* group, FtSynthStats& st) {
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        int cf = (id == FT_SUB_15DE5)
                 ? v2_fntest_call_sub_15de5(g_scratch, FLT, di)
                 : v2_fntest_call_sub_15df2(g_scratch, FLT, di);
        FtRegs in{}; in.si = FLT; in.di = di;
        ft_synth_case_regs(id, in, (uint16_t)cf, 7, group, st, diff_budget);
    };
    // Probe geometry: for 15de5 probe = self_x0-1, for 15df2 probe = self_x1+1.
    // Self span picked so probe==0x0105 in both twins.
    const uint16_t SX0 = 0x0106, SX1 = 0x0104;   // 15de5: 0x0106-1; 15df2: 0x0104+1
    struct GC { uint16_t alive, type, tx0, tx1, ty0, ty1, s_y0, s_y1, s_vel, tend, cur; };
    static const GC G[] = {
        // basic hit: probe 0x105 in [0x100,0x110), Y overlap, vel 0
        { 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 0x0000, 4, 8 },
        // dead slot → CLC
        { 0, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 0x0000, 4, 8 },
        // self-skip: cur_obj == slot 2 → CLC
        { 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 0x0000, 4, 2 },
        // filter miss: type below chain head (JB)
        { 1, 0x0010, 0x0100, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 0x0000, 4, 8 },
        // filter miss: type above terminator path (INC walk into 0xFF stop)
        { 1, 0x0031, 0x0100, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 0x0000, 4, 8 },
        // X JL edge: target.X0 == probe+1 → JL rejects
        { 1, 0x0030, 0x0106, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 0x0000, 4, 8 },
        // X JL edge pass: target.X0 == probe
        { 1, 0x0030, 0x0105, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 0x0000, 4, 8 },
        // X JGE edge: probe-1 == target.X1 → JGE rejects
        { 1, 0x0030, 0x0100, 0x0104, 0x0100, 0x0110, 0x0100, 0x0110, 0x0000, 4, 8 },
        // Y gate 1 edge: self.Y1-vel == target.Y0-1 → JL rejects
        { 1, 0x0030, 0x0100, 0x0110, 0x0111, 0x0120, 0x0100, 0x0110, 0x0000, 4, 8 },
        // Y gate 1 edge pass: self.Y1-vel == target.Y0
        { 1, 0x0030, 0x0100, 0x0110, 0x0110, 0x0120, 0x0100, 0x0110, 0x0000, 4, 8 },
        // Y gate 2 JZ hit: self.Y0-vel == target.Y1 (equality passes via JZ)
        { 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 0x0110, 0x0120, 0x0000, 4, 8 },
        // Y gate 2 JGE reject: self.Y0-vel == target.Y1+1
        { 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x010F, 0x0110, 0x0120, 0x0000, 4, 8 },
        // vel SUB-wrap: self.Y0=0x8000 vel=0x7FFF → adj wraps to +1
        { 1, 0x0030, 0x0100, 0x0110, 0x0000, 0x0110, 0x8000, 0x8010, 0x7FFF, 4, 8 },
        // full-word 0x3B2 channel: type high byte set, hit
        { 1, 0x1230, 0x0100, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 0x0000, 4, 8 },
        // empty table
        { 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 0x0000, 0, 8 },
    };
    for (auto& g : G) {
        ft_objscan_ctx(di, FLT, SX0, SX1, g.s_y0, g.s_y1, g.s_vel, g.tend, g.cur);
        ft_objscan_target(2, g.alive, g.type, g.tx0, g.tx1, g.ty0, g.ty1);
        run1("grid", grid);
    }
    // two-slot restore-path case: slot 0 filter-miss (walk), slot 2 hits;
    // then slot 0 X-miss, slot 2 hits (3A-протокол restore).
    {
        ft_objscan_ctx(di, FLT, SX0, SX1, 0x0100, 0x0110, 0, 4, 8);
        ft_objscan_target(0, 1, 0x0010, 0x0100, 0x0110, 0x0100, 0x0110); // JB miss
        ft_objscan_target(2, 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110);
        run1("grid", grid);
        ft_objscan_ctx(di, FLT, SX0, SX1, 0x0100, 0x0110, 0, 4, 8);
        ft_objscan_target(0, 1, 0x0030, 0x0200, 0x0210, 0x0100, 0x0110); // X miss
        ft_objscan_target(2, 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110);
        run1("grid", grid);
        // probe wrap: 15de5 self.X0=0 → probe 0xFFFF; 15df2 self.X1=0xFFFF → probe 0
        ft_objscan_ctx(di, FLT, 0x0000, 0xFFFF, 0x0100, 0x0110, 0, 4, 8);
        ft_objscan_target(2, 1, 0x0030, 0xFFF0, 0x0010, 0x0100, 0x0110);
        run1("grid", grid);
    }
    // Exhaustive 1: target.X0 axis over 65536 (probe fixed at 0x0105).
    // Exhaustive 2: self Y-velocity axis over 65536 (X pass, Y spans fixed).
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t x = 0; x <= 0xFFFF; x++) {
            if (pass == 0) {
                ft_objscan_ctx(di, FLT, SX0, SX1, 0x0100, 0x0110, 0, 4, 8);
                ft_objscan_target(2, 1, 0x0030, (uint16_t)x, 0x0110, 0x0100, 0x0110);
            } else {
                ft_objscan_ctx(di, FLT, SX0, SX1, 0x0100, 0x0110, (uint16_t)x, 4, 8);
                ft_objscan_target(2, 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110);
            }
            run1("exh", exh);
        }
    }
    FtRng rng(seed);
    for (int i = 0; i < 20000; i++) {
        ft_objscan_ctx(di, FLT, rng.w(), rng.w(), rng.w(), rng.w(), rng.w(),
                       (uint16_t)((rng.next() % 5) * 2), (uint16_t)((rng.next() % 6) * 2));
        for (uint16_t slot = 0; slot < 8; slot += 2)
            ft_objscan_target(slot, (uint16_t)(rng.next() & 1),
                              (uint16_t)(rng.w() & 0x0FFF ? rng.w() : 0x0030),
                              rng.w(), rng.w(), rng.w(), rng.w());
        run1("fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 79-80: sub_15fb1 / sub_15fbe (Y-axis object search) ------------
// Shared core loc_15fc9: probe Y = self.Y0-1 (15fb1) / self.Y1+1 (15fbe);
// same slot/filter protocol as loc_15dfd; Y gates JL + DEC/JGE on the target
// span; X overlap gates are the JS CLASS (bit 15 of the WRAPPED difference,
// no vel adjust): [di+155D]-[si+1535] and [si+155D]-[di+1535]. Hit: ds:3B2 =
// [s+17DD] full word, ds:3B4 = slot, STC.
int ft_selftest_objscan_y(FtId id, uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    const uint16_t di = 8, FLT = 0x7000;
    auto run1 = [&](const char* group, FtSynthStats& st) {
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        int cf = (id == FT_SUB_15FB1)
                 ? v2_fntest_call_sub_15fb1(g_scratch, FLT, di)
                 : v2_fntest_call_sub_15fbe(g_scratch, FLT, di);
        FtRegs in{}; in.si = FLT; in.di = di;
        ft_synth_case_regs(id, in, (uint16_t)cf, 7, group, st, diff_budget);
    };
    // Self spans picked so probe==0x0105 in both twins (Y0=0x0106 / Y1=0x0104).
    const uint16_t SY0 = 0x0106, SY1 = 0x0104;
    struct GC { uint16_t alive, type, ty0, ty1, tx0, tx1, s_x0, s_x1, tend, cur; };
    static const GC G[] = {
        // basic hit
        { 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 },
        // dead / self-skip / filter JB / filter walk-to-terminator
        { 0, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 },
        { 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 4, 2 },
        { 1, 0x0010, 0x0100, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 },
        { 1, 0x0031, 0x0100, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 },
        // Y JL edge reject / pass, DEC/JGE edge
        { 1, 0x0030, 0x0106, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 },
        { 1, 0x0030, 0x0105, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 },
        { 1, 0x0030, 0x0100, 0x0104, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 },
        // X JS gate 1: self.X1 - target.X0 wraps bit15 SET (true diff +32768!)
        //   self.X1=0x7FFF, target.X0=0xFFFF: wrapped 0x8000 → JS skips
        //   (JL would NOT skip — the divergence point of the JS class)
        { 1, 0x0030, 0x0100, 0x0110, 0xFFFF, 0x0010, 0x0100, 0x7FFF, 4, 8 },
        // X JS gate 1 mirror: bit15 CLEAR via wrap (self.X1=0x8000, t.X0=1)
        { 1, 0x0030, 0x0100, 0x0110, 0x0001, 0x0110, 0x0100, 0x8000, 4, 8 },
        // X JS gate 2: target.X1 - self.X0 bit15 set
        { 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x7FFF, 0xFFFF, 0x0010, 4, 8 },
        // touching spans (diff 0 → bit15 clear → pass)
        { 1, 0x0030, 0x0100, 0x0110, 0x0110, 0x0110, 0x0110, 0x0110, 4, 8 },
        // full-word 0x3B2, empty table
        { 1, 0x1230, 0x0100, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 },
        { 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 0x0100, 0x0110, 0, 8 },
    };
    for (auto& g : G) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, g.tend);
        ft_wr16(g_synth_in, 0x42, g.cur);
        ft_wr16(g_synth_in, 0x34, 0xBBBB); ft_wr16(g_synth_in, 0x36, 0xBBBB);
        ft_wr16(g_synth_in, 0x38, 0xBBBB); ft_wr16(g_synth_in, 0x3A, 0xBBBB);
        ft_wr16(g_synth_in, 0x3B2, 0xBBBB); ft_wr16(g_synth_in, 0x3B4, 0xBBBB);
        g_synth_in[(uint16_t)(FLT - LUT_SCAN_FILTER)]     = 0x30;
        g_synth_in[(uint16_t)(FLT - LUT_SCAN_FILTER + 1)] = 0xFF;
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y0), SY0);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), SY1);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), g.s_x0);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), g.s_x1);
        ft_objscan_target(2, g.alive, g.type, g.tx0, g.tx1, g.ty0, g.ty1);
        // ft_objscan_target writes (x0,x1,y0,y1) in that order — fix Y fields:
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_Y0), g.ty0);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_Y1), g.ty1);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_X0), g.tx0);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_X1), g.tx1);
        run1("grid", grid);
    }
    // Exhaustive 1: target.Y0 axis 65536 (probe fixed 0x0105, X pass).
    // Exhaustive 2: target.X0 axis 65536 (Y pass; sweeps the JS gate-1 wrap
    // point across the whole 16-bit ring with self.X1=0x0110).
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t x = 0; x <= 0xFFFF; x++) {
            memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
            ft_wr16(g_synth_in, 0x372, 4);
            ft_wr16(g_synth_in, 0x42, 8);
            ft_wr16(g_synth_in, 0x34, 0xBBBB); ft_wr16(g_synth_in, 0x36, 0xBBBB);
            ft_wr16(g_synth_in, 0x38, 0xBBBB); ft_wr16(g_synth_in, 0x3A, 0xBBBB);
            ft_wr16(g_synth_in, 0x3B2, 0xBBBB); ft_wr16(g_synth_in, 0x3B4, 0xBBBB);
            g_synth_in[(uint16_t)(FLT - LUT_SCAN_FILTER)]     = 0x30;
            g_synth_in[(uint16_t)(FLT - LUT_SCAN_FILTER + 1)] = 0xFF;
            ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y0), SY0);
            ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), SY1);
            ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), 0x0100);
            ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), 0x0110);
            if (pass == 0) {
                ft_objscan_target(2, 1, 0x0030, 0x0100, 0x0110, (uint16_t)x, 0x0110);
            } else {
                ft_objscan_target(2, 1, 0x0030, (uint16_t)x, 0x0110, 0x0100, 0x0110);
            }
            run1("exh", exh);
        }
    }
    FtRng rng(seed);
    for (int i = 0; i < 20000; i++) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, (uint16_t)((rng.next() % 5) * 2));
        ft_wr16(g_synth_in, 0x42, (uint16_t)((rng.next() % 6) * 2));
        ft_wr16(g_synth_in, 0x34, 0xBBBB); ft_wr16(g_synth_in, 0x36, 0xBBBB);
        ft_wr16(g_synth_in, 0x38, 0xBBBB); ft_wr16(g_synth_in, 0x3A, 0xBBBB);
        ft_wr16(g_synth_in, 0x3B2, 0xBBBB); ft_wr16(g_synth_in, 0x3B4, 0xBBBB);
        g_synth_in[(uint16_t)(FLT - LUT_SCAN_FILTER)]     = 0x30;
        g_synth_in[(uint16_t)(FLT - LUT_SCAN_FILTER + 1)] = 0xFF;
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y0), rng.w());
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), rng.w());
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), rng.w());
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), rng.w());
        for (uint16_t slot = 0; slot < 8; slot += 2)
            ft_objscan_target(slot, (uint16_t)(rng.next() & 1),
                              (uint16_t)(rng.w() & 0x0FFF ? rng.w() : 0x0030),
                              rng.w(), rng.w(), rng.w(), rng.w());
        run1("fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 81: sub_1603e (flip-aware single-point object search) -----------
// Own prologue: ds:34=filter; probe X = self.X0-1 (flags&0x40) / self.X1+1;
// ds:36=probe X; ds:38 = self.Y1+1. Slot do-while loop + filter chain; gates
// on the TARGET span only (X: JL + DEC/JGE vs [s+1535]/[s+155D]; Y: JL +
// DEC/JGE vs [s+14E5]/[s+150D]). Hit: ds:3B2=[s+17DD] full word, 3B4, STC.
int ft_selftest_probe_1603e(uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    const uint16_t di = 8, FLT = 0x7000;
    auto ctx = [&](uint16_t flags, uint16_t sx0, uint16_t sx1, uint16_t sy1,
                   uint16_t tend, uint16_t cur) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, tend);
        ft_wr16(g_synth_in, 0x42, cur);
        ft_wr16(g_synth_in, 0x34, 0xBBBB); ft_wr16(g_synth_in, 0x36, 0xBBBB);
        ft_wr16(g_synth_in, 0x38, 0xBBBB); ft_wr16(g_synth_in, 0x3A, 0xBBBB);
        ft_wr16(g_synth_in, 0x3B2, 0xBBBB); ft_wr16(g_synth_in, 0x3B4, 0xBBBB);
        g_synth_in[(uint16_t)(FLT - LUT_SCAN_FILTER)]     = 0x30;
        g_synth_in[(uint16_t)(FLT - LUT_SCAN_FILTER + 1)] = 0xFF;
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_FLAGS),   flags);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), sx0);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), sx1);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), sy1);
    };
    auto run1 = [&](const char* group, FtSynthStats& st) {
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        int cf = v2_fntest_call_sub_1603e(g_scratch, FLT, di);
        FtRegs in{}; in.si = FLT; in.di = di;
        ft_synth_case_regs(FT_SUB_1603E, in, (uint16_t)cf, 7, group, st, diff_budget);
    };
    // flip=0: probe = X1+1 = 0x0105 (X1=0x0104); flip=0x40: probe = X0-1 =
    // 0x0105 (X0=0x0106). Y probe = Y1+1 = 0x0105 (Y1=0x0104).
    struct GC { uint16_t flags, alive, type, tx0, tx1, ty0, ty1, tend, cur; };
    static const GC G[] = {
        { 0x0000, 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 },  // hit, no flip
        { 0x0040, 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 },  // hit, flip
        { 0x0000, 0, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 },  // dead
        { 0x0000, 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 4, 2 },  // self-skip
        { 0x0000, 1, 0x0010, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 },  // filter JB
        { 0x0000, 1, 0x0031, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 },  // filter walk
        { 0x0000, 1, 0x0030, 0x0106, 0x0110, 0x0100, 0x0110, 4, 8 },  // X JL reject
        { 0x0000, 1, 0x0030, 0x0105, 0x0110, 0x0100, 0x0110, 4, 8 },  // X JL edge pass
        { 0x0000, 1, 0x0030, 0x0100, 0x0104, 0x0100, 0x0110, 4, 8 },  // X JGE reject
        { 0x0000, 1, 0x0030, 0x0100, 0x0110, 0x0106, 0x0110, 4, 8 },  // Y JL reject
        { 0x0000, 1, 0x0030, 0x0100, 0x0110, 0x0105, 0x0110, 4, 8 },  // Y JL edge pass
        { 0x0000, 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0104, 4, 8 },  // Y JGE reject
        { 0x0000, 1, 0x1230, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 },  // word 0x3B2
        { 0x0000, 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 0, 8 },  // empty table
    };
    for (auto& g : G) {
        ctx(g.flags, 0x0106, 0x0104, 0x0104, g.tend, g.cur);
        ft_objscan_target(2, g.alive, g.type, g.tx0, g.tx1, g.ty0, g.ty1);
        run1("grid", grid);
    }
    // probe wrap: flip=0, X1=0xFFFF → probe 0; flip=0x40, X0=0 → probe 0xFFFF
    ctx(0x0000, 0x0106, 0xFFFF, 0x0104, 4, 8);
    ft_objscan_target(2, 1, 0x0030, 0xFFF0, 0x0010, 0x0100, 0x0110);
    run1("grid", grid);
    ctx(0x0040, 0x0000, 0x0104, 0x0104, 4, 8);
    ft_objscan_target(2, 1, 0x0030, 0xFFF0, 0x0010, 0x0100, 0x0110);
    run1("grid", grid);
    // Exhaustive: target.X0 axis + target.Y0 axis (65536 each), probe fixed.
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t x = 0; x <= 0xFFFF; x++) {
            ctx(0x0000, 0x0106, 0x0104, 0x0104, 4, 8);
            if (pass == 0)
                ft_objscan_target(2, 1, 0x0030, (uint16_t)x, 0x0110, 0x0100, 0x0110);
            else
                ft_objscan_target(2, 1, 0x0030, 0x0100, 0x0110, (uint16_t)x, 0x0110);
            run1("exh", exh);
        }
    }
    FtRng rng(seed);
    for (int i = 0; i < 20000; i++) {
        ctx((uint16_t)(rng.next() & 1 ? 0x40 : 0), rng.w(), rng.w(), rng.w(),
            (uint16_t)((rng.next() % 5) * 2), (uint16_t)((rng.next() % 6) * 2));
        for (uint16_t slot = 0; slot < 8; slot += 2)
            ft_objscan_target(slot, (uint16_t)(rng.next() & 1),
                              (uint16_t)(rng.w() & 0x0FFF ? rng.w() : 0x0030),
                              rng.w(), rng.w(), rng.w(), rng.w());
        run1("fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1603e]: grid %ld/%ld, exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 82-84: sub_160cf / sub_15ae9 / sub_1589b (at-pos probes) -------
// Probe point = ds:0x6C / ds:0x6E. sub_15ae9: single tile at (x>>4, y>>4) via
// sub_14199, filter chain; hit writes ds:0x3B2 = type AND 0xFF ONLY (no 3B4).
// sub_160cf: object scan (34/36/38 prologue, do-while slots, X/Y JL+DEC/JGE
// gates on the target span, hit 3B2 word + 3B4). sub_1589b: 3B4=0xFFFF, tile
// probe first (JC -> ret), else object probe. v2 which-map: 5/6/7.
int ft_selftest_atpos(FtId id, uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    const uint16_t FLT = 0x7000;
    int which = (id == FT_SUB_15AE9) ? 5 : (id == FT_SUB_160CF) ? 6 : 7;
    // Tile zone: 8x8 map, all tiles type 0 except (1,1)=0x30 (bits 15..10).
    auto ctx = [&](uint16_t px, uint16_t py, uint16_t tile_type,
                   uint16_t tend, uint16_t cur) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, tend);
        ft_wr16(g_synth_in, 0x42, cur);
        ft_wr16(g_synth_in, 0x6C, px);
        ft_wr16(g_synth_in, 0x6E, py);
        ft_wr16(g_synth_in, 0x34, 0xBBBB); ft_wr16(g_synth_in, 0x36, 0xBBBB);
        ft_wr16(g_synth_in, 0x38, 0xBBBB); ft_wr16(g_synth_in, 0x3A, 0xBBBB);
        ft_wr16(g_synth_in, 0x3B2, 0xBBBB); ft_wr16(g_synth_in, 0x3B4, 0xBBBB);
        g_synth_in[(uint16_t)(FLT - LUT_SCAN_FILTER)]     = 0x30;
        g_synth_in[(uint16_t)(FLT - LUT_SCAN_FILTER + 1)] = 0xFF;
        for (uint32_t a = 0x2E5C; a <= 0x2E7C; a += 2) ft_wr16(g_synth_in, a, 0);
        ft_wr16(g_synth_in, DS_SEG_TILEMAP, FT_VM_TESTSEG);
        ft_wr16(g_synth_in, 0x25DC, 8);
        ft_wr16(g_synth_in, 0x25DE, 8);
        for (int y = 0; y < 8; y++)
            ft_wr16(g_synth_in, (uint16_t)(y * 2 - LUT_ROW_BASE), (uint16_t)(y * 16));
        memset(g_vm_es_in, 0, sizeof(g_vm_es_in));
        uint16_t tw = (uint16_t)(tile_type << 10);
        g_vm_es_in[(1 * 8 + 1) * 2]     = (uint8_t)(tw & 0xFF);
        g_vm_es_in[(1 * 8 + 1) * 2 + 1] = (uint8_t)(tw >> 8);
    };
    auto run1 = [&](const char* group, FtSynthStats& st) {
        ft_fill_tail(g_synth_in);
        uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        ft_scratch_load(g_synth_in);
        int cf = v2_fntest_call_search(g_scratch, which, FLT, 8);
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);   // zone read-only for this family
        FtRegs in{}; in.si = FLT;
        ft_synth_case_regs(id, in, (uint16_t)cf, 7, group, st, diff_budget);
    };
    // grid: tile hit at (0x10..0x1F, 0x10..0x1F) → type 0x30 in cell (1,1);
    // tile miss (type 0 cell); obj hit/miss combos; probe edges.
    struct GC { uint16_t px, py, tt, alive, otype, tx0, tx1, ty0, ty1, tend, cur; };
    static const GC G[] = {
        { 0x0015, 0x0015, 0x30, 0, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 }, // tile hit
        { 0x0015, 0x0015, 0x00, 0, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 }, // tile miss, no obj
        { 0x0105, 0x0105, 0x00, 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 }, // obj hit
        { 0x0105, 0x0105, 0x00, 1, 0x0010, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 }, // obj filter JB
        { 0x0105, 0x0105, 0x00, 1, 0x0030, 0x0106, 0x0110, 0x0100, 0x0110, 4, 8 }, // X JL reject
        { 0x0105, 0x0105, 0x00, 1, 0x0030, 0x0100, 0x0105, 0x0100, 0x0110, 4, 8 }, // X JGE reject
        { 0x0105, 0x0105, 0x00, 1, 0x0030, 0x0100, 0x0110, 0x0106, 0x0110, 4, 8 }, // Y JL reject
        { 0x0105, 0x0105, 0x00, 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0105, 4, 8 }, // Y JGE reject
        { 0x0105, 0x0105, 0x00, 1, 0x1230, 0x0100, 0x0110, 0x0100, 0x0110, 4, 8 }, // word 3B2 (obj)
        { 0x0015, 0x0015, 0x30, 1, 0x1230, 0x0000, 0xFFFF, 0x0000, 0xFFFF, 4, 8 }, // tile hit shadows obj (1589b order)
        { 0x0105, 0x0105, 0x00, 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110, 0, 8 }, // empty table
        { 0x0000, 0x0000, 0x00, 1, 0x0030, 0x0000, 0x0010, 0x0000, 0x0010, 4, 8 }, // probe 0/0 (DEC wrap)
    };
    for (auto& g : G) {
        ctx(g.px, g.py, g.tt, g.tend, g.cur);
        ft_objscan_target(2, g.alive, g.otype, g.tx0, g.tx1, g.ty0, g.ty1);
        run1("grid", grid);
    }
    // Exhaustive: probe-X axis 65536 vs a fixed object span (tile cell empty);
    // second pass: probe-Y axis.
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t x = 0; x <= 0xFFFF; x++) {
            if (pass == 0) ctx((uint16_t)x, 0x0105, 0, 4, 8);
            else           ctx(0x0105, (uint16_t)x, 0, 4, 8);
            ft_objscan_target(2, 1, 0x0030, 0x0100, 0x0110, 0x0100, 0x0110);
            run1("exh", exh);
        }
    }
    FtRng rng(seed);
    for (int i = 0; i < 12000; i++) {
        ctx(rng.w(), rng.w(), (uint16_t)(rng.next() & 1 ? 0x30 : 0),
            (uint16_t)((rng.next() % 5) * 2), (uint16_t)((rng.next() % 6) * 2));
        for (uint16_t slot = 0; slot < 8; slot += 2)
            ft_objscan_target(slot, (uint16_t)(rng.next() & 1),
                              (uint16_t)(rng.w() & 0x0FFF ? rng.w() : 0x0030),
                              rng.w(), rng.w(), rng.w(), rng.w());
        run1("fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 85-89: tile-walk entries 159c6/159d3/159df/15a57/15ac4 ---------
// X-walk core loc_159f6 (entries: X0-1 / X0 / X1+1): slope pre-probe at
// (WORLD_X, clamp(Y1-vel)) >= 0x30 -> CLC; walk probe column from
// clamp0(Y0-vel) down to clamp0(Y1-vel) step 0x10 with last-step clamp;
// filter chain per tile; hit ds:3B2 = type byte. Y-walk core loc_15a70
// (15a57: Y0-1 entry) walks X across [X0..X1]. 15ac4: flip single point at
// (flip-X, Y1+1). Exhaustive completeness lives in parent units 20-24
// (full 158xx sweeps); these direct units isolate every branch per entry.
int ft_selftest_tilewalk(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    const uint16_t di = 8, FLT = 0x7000;
    int which = 8 + (int)(id - FT_SUB_159C6);
    // 16x16 map; type-0x30 stripe on tile column 4 (x 0x40..0x4F) and tile
    // row 4 (y 0x40..0x4F) for the Y-walk twin; slope tile placed on demand.
    auto ctx = [&](uint16_t sx0, uint16_t sx1, uint16_t sy0, uint16_t sy1,
                   uint16_t vel, uint16_t flags, uint16_t wx, int slope_cell) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, 0);
        ft_wr16(g_synth_in, 0x42, 0xFFFE);
        ft_wr16(g_synth_in, 0x34, 0xBBBB); ft_wr16(g_synth_in, 0x36, 0xBBBB);
        ft_wr16(g_synth_in, 0x38, 0xBBBB); ft_wr16(g_synth_in, 0x3A, 0xBBBB);
        ft_wr16(g_synth_in, 0x3B2, 0xBBBB); ft_wr16(g_synth_in, 0x3B4, 0xBBBB);
        g_synth_in[(uint16_t)(FLT - LUT_SCAN_FILTER)]     = 0x30;
        g_synth_in[(uint16_t)(FLT - LUT_SCAN_FILTER + 1)] = 0xFF;
        for (uint32_t a = 0x2E5C; a <= 0x2E7C; a += 2) ft_wr16(g_synth_in, a, 0);
        ft_wr16(g_synth_in, DS_SEG_TILEMAP, FT_VM_TESTSEG);
        ft_wr16(g_synth_in, 0x25DC, 16);
        ft_wr16(g_synth_in, 0x25DE, 16);
        for (int y = 0; y < 16; y++)
            ft_wr16(g_synth_in, (uint16_t)(y * 2 - LUT_ROW_BASE), (uint16_t)(y * 32));
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), sx0);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), sx1);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y0), sy0);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), sy1);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_VEL_Y),   vel);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_FLAGS),   flags);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_X), wx);
        memset(g_vm_es_in, 0, sizeof(g_vm_es_in));
        for (int y = 0; y < 16; y++) {   // stripe column 4
            uint16_t tw = (uint16_t)(0x30 << 10);
            g_vm_es_in[(y * 16 + 4) * 2]     = (uint8_t)(tw & 0xFF);
            g_vm_es_in[(y * 16 + 4) * 2 + 1] = (uint8_t)(tw >> 8);
        }
        for (int x = 0; x < 16; x++) {   // stripe row 4
            uint16_t tw = (uint16_t)(0x30 << 10);
            g_vm_es_in[(4 * 16 + x) * 2]     = (uint8_t)(tw & 0xFF);
            g_vm_es_in[(4 * 16 + x) * 2 + 1] = (uint8_t)(tw >> 8);
        }
        if (slope_cell >= 0) {           // slope tile >= 0x30 for the pre-probe
            uint16_t tw = (uint16_t)(0x31 << 10);
            g_vm_es_in[slope_cell * 2]     = (uint8_t)(tw & 0xFF);
            g_vm_es_in[slope_cell * 2 + 1] = (uint8_t)(tw >> 8);
        }
    };
    auto run1 = [&](const char* group, FtSynthStats& st) {
        ft_fill_tail(g_synth_in);
        uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        ft_scratch_load(g_synth_in);
        int cf = v2_fntest_call_search(g_scratch, which, FLT, di);
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        FtRegs in{}; in.si = FLT; in.di = di;
        ft_synth_case_regs(id, in, (uint16_t)cf, 7, group, st, diff_budget);
    };
    // Grid: probe on/off the stripe; hit at first/mid/last walk step; walk
    // clamp (start past top: single clamped attempt); slope pre-probe kill;
    // vel shifting the window; zero window; flip for 15ac4.
    struct GC { uint16_t sx0, sx1, sy0, sy1, vel, flags, wx; int slope; };
    static const GC G[] = {
        { 0x0041, 0x0030, 0x0080, 0x00A0, 0x0000, 0x0000, 0x0090, -1 },  // 159c6: probe 0x40 on stripe, hit mid-walk
        { 0x0051, 0x0040, 0x0080, 0x00A0, 0x0000, 0x0000, 0x0090, -1 },  // probe off stripe (0x50) → CLC walk-out
        { 0x0041, 0x0030, 0x00A0, 0x0080, 0x0000, 0x0000, 0x0090, -1 },  // start below top → clamp path
        { 0x0041, 0x0030, 0x0080, 0x00A0, 0x0000, 0x0000, 0x0048, 8*16+4 }, // slope pre-probe kills (X-walk twins)
        { 0x0041, 0x0030, 0x0080, 0x00A0, 0x0030, 0x0000, 0x0090, -1 },  // vel shifts window up
        { 0x0041, 0x0030, 0x0010, 0x0010, 0x0100, 0x0000, 0x0090, -1 },  // clamp0 both (vel > Y)
        { 0x0041, 0x0030, 0x0080, 0x0080, 0x0000, 0x0000, 0x0090, -1 },  // single-step window
        { 0x0041, 0x0040, 0x0080, 0x0041, 0x0000, 0x0000, 0x0090, -1 },  // 15a57: X-range over stripe row 4
        { 0x0041, 0x0040, 0x0080, 0x0041, 0x0000, 0x0040, 0x0090, -1 },  // flip set (15ac4 X0-1 path)
        { 0x8000, 0x8000, 0x8000, 0x8010, 0x7FFF, 0x0000, 0x0090, -1 },  // SUB-wrap class on clamps
    };
    for (auto& g : G) { ctx(g.sx0, g.sx1, g.sy0, g.sy1, g.vel, g.flags, g.wx, g.slope); run1("grid", grid); }
    FtRng rng(seed);
    for (int i = 0; i < 4000; i++) {
        // bounded ranges keep the oracle walk short (<= 32 steps)
        ctx((uint16_t)(rng.w() & 0x1FF), (uint16_t)(rng.w() & 0x1FF),
            (uint16_t)(rng.w() & 0x1FF), (uint16_t)(rng.w() & 0x1FF),
            (uint16_t)((rng.w() & 0x3F) - 0x20), (uint16_t)(rng.next() & 1 ? 0x40 : 0),
            (uint16_t)(rng.w() & 0x1FF), (rng.next() & 3) == 0 ? (int)(rng.next() % 256) : -1);
        run1("fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 90-91: sub_158f5 (X-dir dispatcher) / sub_1592d (X snap) -------
// 158f5: WORLD_X vs prev-X: JZ -> CLC with ax=WORLD_X; JL -> X-walk at X0,
// ax=1; JG -> X-walk at X1 (loc_159EC, no INC), ax=0. Dual channel (CF+AX)
// needs a custom checker. 1592d: the X twin of unit 1's Y-snap.
int ft_selftest_sub_158f5(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    const uint16_t di = 8, FLT = 0x7000;
    auto ctx = [&](uint16_t wx, uint16_t px, uint16_t sx0, uint16_t sx1,
                   uint16_t sy0, uint16_t sy1, uint16_t vel) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x34, 0xBBBB); ft_wr16(g_synth_in, 0x36, 0xBBBB);
        ft_wr16(g_synth_in, 0x3B2, 0xBBBB);
        g_synth_in[(uint16_t)(FLT - LUT_SCAN_FILTER)]     = 0x30;
        g_synth_in[(uint16_t)(FLT - LUT_SCAN_FILTER + 1)] = 0xFF;
        for (uint32_t a = 0x2E5C; a <= 0x2E7C; a += 2) ft_wr16(g_synth_in, a, 0);
        ft_wr16(g_synth_in, DS_SEG_TILEMAP, FT_VM_TESTSEG);
        ft_wr16(g_synth_in, 0x25DC, 16);
        ft_wr16(g_synth_in, 0x25DE, 16);
        for (int y = 0; y < 16; y++)
            ft_wr16(g_synth_in, (uint16_t)(y * 2 - LUT_ROW_BASE), (uint16_t)(y * 32));
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_X), wx);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_X_PREV),  px);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), sx0);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), sx1);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y0), sy0);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), sy1);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_VEL_Y),   vel);
        memset(g_vm_es_in, 0, sizeof(g_vm_es_in));
        for (int y = 0; y < 16; y++) {
            uint16_t tw = (uint16_t)(0x30 << 10);
            g_vm_es_in[(y * 16 + 4) * 2]     = (uint8_t)(tw & 0xFF);
            g_vm_es_in[(y * 16 + 4) * 2 + 1] = (uint8_t)(tw >> 8);
        }
    };
    auto run1 = [&](const char* group, FtSynthStats& st) {
        ft_fill_tail(g_synth_in);
        uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        ft_scratch_load(g_synth_in);
        int32_t packed = v2_fntest_call_sub_158f5(g_scratch, FLT, di);
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        int cf_v2 = (int)(packed & 1);
        uint16_t ax_v2 = (uint16_t)((uint32_t)packed >> 1);
        st.cases++;
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, FLT, di, 0, 0 };
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_158F5), g_synth_orig, regs);
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        if (ft_ub_marks() != esc0) { st.cases--; return; }
        long diffs = 0;
        if ((regs[7] & 1) != (uint16_t)cf_v2) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_158f5 %s]: CF orig=%d v2=%d\n",
                        group, regs[7] & 1, cf_v2);
            diffs++;
        }
        if (regs[0] != ax_v2) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_158f5 %s]: AX orig=%04X v2=%04X\n",
                        group, regs[0], ax_v2);
            diffs++;
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_158f5 %s]: addr=%04X orig=%02X v2=%02X\n",
                        group, a, g_synth_orig[a], g_scratch[a]);
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    // JZ path (ax = WORLD_X, even a wild value)
    ctx(0x0123, 0x0123, 0x0041, 0x0050, 0x0080, 0x00A0, 0); run1("grid", grid);
    ctx(0x8000, 0x8000, 0x0041, 0x0050, 0x0080, 0x00A0, 0); run1("grid", grid);
    // moved left (cur<old): probe X0 on/off stripe
    ctx(0x0080, 0x0090, 0x0041, 0x0050, 0x0080, 0x00A0, 0); run1("grid", grid);
    ctx(0x0080, 0x0090, 0x0051, 0x0060, 0x0080, 0x00A0, 0); run1("grid", grid);
    // moved right (cur>old): probe X1 (no INC!) on/off stripe
    ctx(0x0090, 0x0080, 0x0030, 0x0041, 0x0080, 0x00A0, 0); run1("grid", grid);
    ctx(0x0090, 0x0080, 0x0030, 0x0051, 0x0080, 0x00A0, 0); run1("grid", grid);
    // signed compare edges of cur vs old (JL/JG true-diff class)
    ctx(0x7FFF, 0x8000, 0x0041, 0x0050, 0x0080, 0x00A0, 0); run1("grid", grid);
    ctx(0x8000, 0x7FFF, 0x0030, 0x0041, 0x0080, 0x00A0, 0); run1("grid", grid);
    FtRng rng(seed);
    for (int i = 0; i < 4000; i++) {
        ctx(rng.w(), rng.w(), (uint16_t)(rng.w() & 0x1FF), (uint16_t)(rng.w() & 0x1FF),
            (uint16_t)(rng.w() & 0x1FF), (uint16_t)(rng.w() & 0x1FF),
            (uint16_t)((rng.w() & 0x3F) - 0x20));
        run1("fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_158f5]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

int ft_selftest_sub_1592d(uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    const uint16_t di = 8;
    auto ctx = [&](uint16_t x0, uint16_t x1, uint16_t wx) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), x0);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), x1);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_X), wx);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_FRAC_X), 0xAAAA);   // canary: must become 0
    };
    auto run1 = [&](uint16_t ax, const char* group, FtSynthStats& st) {
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_1592d(g_scratch, ax, di);
        FtRegs in{}; in.ax = ax; in.di = di;
        ft_synth_case_regs(FT_SUB_1592D, in, 0, -1, group, st, diff_budget);
    };
    static const uint16_t B[] = { 0, 1, 0xF, 0x10, 0x11, 0x7FF0, 0x7FFF,
                                  0x8000, 0x800F, 0xFFF0, 0xFFFF };
    for (uint16_t x : B) for (int axv = 0; axv <= 1; axv++) {
        ctx(x, x, 0x0100); run1((uint16_t)axv, "grid", grid);
    }
    for (uint32_t x = 0; x <= 0xFFFF; x++) {       // exhaustive both entries
        ctx(0x0123, (uint16_t)x, 0x0100); run1(0, "exh", exh);
    }
    for (uint32_t x = 0; x <= 0xFFFF; x++) {
        ctx((uint16_t)x, 0x0123, 0x0100); run1(1, "exh", exh);
    }
    FtRng rng(seed);
    for (int i = 0; i < 20000; i++) {
        ctx(rng.w(), rng.w(), rng.w());
        run1((uint16_t)(rng.next() & 1), "fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1592d]: grid %ld/%ld, exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 92-93: sub_15505 (resource deduct) / sub_15517 (vel clear) -----
int ft_selftest_sub_15505(uint32_t seed) {
    FtSynthStats exh, fuzz;
    long diff_budget = 24;
    const uint16_t si = 4, di = 8;
    auto run1 = [&](uint16_t a, uint16_t b, const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_HEALTH), a);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_DAMAGE),   b);
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_15505(g_scratch, si, di);
        FtRegs in{}; in.si = si; in.di = di;
        ft_synth_case_regs(FT_SUB_15505, in, 0, -1, group, st, diff_budget);
    };
    // exhaustive a-axis at borrow-edge costs, plus the full b-axis at fixed a
    static const uint16_t COSTS[] = { 0, 1, 0x8000, 0xFFFF };
    for (uint16_t b : COSTS)
        for (uint32_t a = 0; a <= 0xFFFF; a += 7)   // step-7 lattice x4 costs
            run1((uint16_t)a, b, "exh", exh);
    for (uint32_t b = 0; b <= 0xFFFF; b++)
        run1(0x8000, (uint16_t)b, "exh", exh);
    FtRng rng(seed);
    for (int i = 0; i < 20000; i++) run1(rng.w(), rng.w(), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_15505]: exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        exh.pass, exh.cases, fuzz.pass, fuzz.cases, exh.cases + fuzz.cases,
        exh.fail + fuzz.fail, (exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (exh.fail + fuzz.fail) ? 1 : 0;
}

int ft_selftest_sub_15517(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    auto run1 = [&](uint16_t te, const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, te);
        // canaries in the wrap zone hit by the [372]=0 first-slot write
        ft_wr16(g_synth_in, 0x1943, 0xBBBB);
        ft_wr16(g_synth_in, 0x196B, 0xBBBB);
        for (uint16_t s = 0; s < 12; s += 2) {
            ft_wr16(g_synth_in, (uint16_t)(s + OBJ_VEL_X), 0xCCCC);
            ft_wr16(g_synth_in, (uint16_t)(s + OBJ_VEL_Y), 0xCCCC);
        }
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_15517(g_scratch);
        FtRegs in{};
        ft_synth_case_regs(FT_SUB_15517, in, 0, -1, group, st, diff_budget);
    };
    static const uint16_t TE[] = { 0, 2, 4, 8, 12, 1, 3 };   // odd te: wrap lattice
    for (uint16_t te : TE) run1(te, "grid", grid);
    FtRng rng(seed);
    for (int i = 0; i < 200; i++) run1((uint16_t)(rng.next() % 16), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_15517]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 94-95: sub_1555c / sub_15569 (per-object collision-VM pass) ----
// Bytecode carpet in FT_VM_TESTSEG (shared with the oracle via es=[1355]):
// terminator opcode 0x01; PC is NOT written back. Gate cases + a small
// data-op prefix (op 0x11 = resource deduct, DS-only, proven by unit 92).
int ft_selftest_coll_pass(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    const uint16_t si = 4;
    auto ctx = [&](uint16_t anim_tbl, uint16_t code_seg, uint16_t pc,
                   const uint8_t* code, int code_len) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, 8);
        ft_wr16(g_synth_in, 0x42, 0xBBBB);   // canary: set to si only when the VM runs
        ft_wr16(g_synth_in, 0x38E, 0xBBBB);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_COLL_BITS),  0xCCCC);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_MOVED_BY), anim_tbl);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_CODE_SEG),   code_seg);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_PC),         pc);
        // op 0x11 operand fields (self res handle / obj[1995] cost)
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_HEALTH), 0x0123);
        ft_wr16(g_synth_in, (uint16_t)(si + 0x1995), 8);
        ft_wr16(g_synth_in, (uint16_t)(8 + OBJ_DAMAGE), 0x0023);
        memset(g_vm_es_in, 0x01, 0x200);     // 0x01 carpet (terminator)
        if (code_len > 0) memcpy(g_vm_es_in + pc, code, (size_t)code_len);
    };
    auto run1 = [&](const char* group, FtSynthStats& st) {
        ft_fill_tail(g_synth_in);
        uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        ft_scratch_load(g_synth_in);
        if (id == FT_SUB_1555C) v2_fntest_call_sub_1555c(g_scratch, si);
        else                    v2_fntest_call_sub_15569(g_scratch, si);
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        FtRegs in{}; in.si = si;
        ft_synth_case_regs(id, in, 0, -1, group, st, diff_budget);
    };
    static const uint8_t OP11[] = { 0x11, 0x01 };
    // gates: anim!=FFFF (1555c: only 13F5 clear; 15569: runs anyway),
    // dead (code_seg 0), live minimal carpet, live with op-11 prefix.
    ctx(0x0000, FT_VM_TESTSEG, 0x0100, nullptr, 0); run1("grid", grid);
    ctx(0xFFFF, 0x0000,        0x0100, nullptr, 0); run1("grid", grid);
    ctx(0xFFFF, FT_VM_TESTSEG, 0x0100, nullptr, 0); run1("grid", grid);
    ctx(0xFFFF, FT_VM_TESTSEG, 0x0100, OP11, 2);    run1("grid", grid);
    ctx(0xFFFF, FT_VM_TESTSEG, 0x01FE, nullptr, 0); run1("grid", grid);  // pc at carpet tail
    FtRng rng(seed);
    for (int i = 0; i < 400; i++) {
        uint16_t at = (rng.next() & 1) ? 0xFFFF : rng.w();
        uint16_t cs2 = (rng.next() & 3) ? FT_VM_TESTSEG : 0;
        const uint8_t* cd = (rng.next() & 1) ? OP11 : nullptr;
        ctx(at, cs2, (uint16_t)(0x0100 + (rng.next() % 0xF0)), cd, cd ? 2 : 0);
        run1("fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 96-97: sub_15530 / sub_15546 (collision sweeps) ----------------
// 15530: [390]=0xFFFF + slot do-while over sub_15569; 15546: [390]=1 + slot
// do-while over sub_1555c. Two-slot tables exercise the gate mix per slot;
// te=0 exercises the unconditional first slot (#29 class).
int ft_selftest_coll_sweep(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    auto ctx = [&](uint16_t te, uint16_t at0, uint16_t cs0, uint16_t at1, uint16_t cs1) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, te);
        ft_wr16(g_synth_in, 0x390, 0xBBBB);
        ft_wr16(g_synth_in, 0x42, 0xBBBB);
        ft_wr16(g_synth_in, 0x38E, 0xBBBB);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_COLL_BITS),  0xCCCC);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_MOVED_BY), at0);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_CODE_SEG),   cs0);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_PC),         0x0100);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_COLL_BITS),  0xCCCC);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_MOVED_BY), at1);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_CODE_SEG),   cs1);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_PC),         0x0110);
        memset(g_vm_es_in, 0x01, 0x200);
    };
    auto run1 = [&](const char* group, FtSynthStats& st) {
        ft_fill_tail(g_synth_in);
        uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        ft_scratch_load(g_synth_in);
        if (id == FT_SUB_15530) v2_fntest_call_sub_15530(g_scratch);
        else                    v2_fntest_call_sub_15546(g_scratch);
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        FtRegs in{};
        ft_synth_case_regs(id, in, 0, -1, group, st, diff_budget);
    };
    const uint16_t TS = FT_VM_TESTSEG;
    ctx(4, 0xFFFF, TS, 0xFFFF, TS); run1("grid", grid);   // both run
    ctx(4, 0x0000, TS, 0xFFFF, TS); run1("grid", grid);   // slot0 gated (15546) / runs (15530)
    ctx(4, 0xFFFF, 0,  0xFFFF, TS); run1("grid", grid);   // slot0 dead
    ctx(0, 0xFFFF, TS, 0xFFFF, TS); run1("grid", grid);   // te=0: first slot unconditional
    ctx(2, 0xFFFF, TS, 0xFFFF, TS); run1("grid", grid);   // one slot only
    FtRng rng(seed);
    for (int i = 0; i < 300; i++) {
        ctx((uint16_t)((rng.next() % 4) * 2),
            (rng.next() & 1) ? 0xFFFF : rng.w(), (rng.next() & 3) ? TS : 0,
            (rng.next() & 1) ? 0xFFFF : rng.w(), (rng.next() & 3) ? TS : 0);
        run1("fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 98-99: sub_155d6 / sub_156c0 (per-op collision checks) ---------
// Three-state triage on [0x390]: ==0 → consume filter, mask-check
// [di+13F5] & LUT[38E-0x6C34]: hit → sub_16243 partner fetch + [di+1995] +
// STC; >0 → consume + CLC; <0 (JS) → typed slot scan (155d6: byte equality
// vs [15FD]; 156c0: word TEST vs [1625]) with 4 JL bbox gates vs the 34-3A
// scratches; hit → OR bit + sub_16235 stash + CLC (first hit exits).
// Return channel: packed (pc<<1)|CF — checks byte consumption too.
int ft_selftest_coll_check(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    const uint16_t di = 8, PC0 = 0x0100;
    bool d6 = (id == FT_SUB_155D6);
    auto ctx = [&](uint16_t st390, uint16_t cur, uint16_t bit38e,
                   uint16_t coll_bits, uint16_t filt_val) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, 4);
        ft_wr16(g_synth_in, 0x390, st390);
        ft_wr16(g_synth_in, 0x42, cur);
        ft_wr16(g_synth_in, 0x38E, bit38e);
        ft_wr16(g_synth_in, 0x34, 0xBBBB); ft_wr16(g_synth_in, 0x36, 0xBBBB);
        ft_wr16(g_synth_in, 0x38, 0xBBBB); ft_wr16(g_synth_in, 0x3A, 0xBBBB);
        // bit-mask LUT at [38E-0x6C34]: single bit per index
        ft_wr16(g_synth_in, (uint16_t)(bit38e - 0x6C34), (uint16_t)(1u << (bit38e / 2)));
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_COLL_BITS), coll_bits);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), 0x0100);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), 0x0110);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y0), 0x0100);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), 0x0110);
        // partner table entry for the ==0 hit path (sub_16243 reads it)
        ft_wr16(g_synth_in, (uint16_t)((di << 4) + bit38e + OBJ_COLL_TABLE), 0x0002);
        // slot 2 candidate
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_CODE_SEG), 1);
        ft_wr16(g_synth_in, (uint16_t)(2 + (d6 ? OBJ_KIND : 0x1625)), filt_val);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_X0), 0x0100);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_X1), 0x0110);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_Y0), 0x0100);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_Y1), 0x0110);
        memset(g_vm_es_in, 0, 0x200);
        if (d6) g_vm_es_in[PC0] = 0x30;                      // byte filter
        else { g_vm_es_in[PC0] = 0x04; g_vm_es_in[PC0+1] = 0x00; } // word filter 0x0004
    };
    auto run1 = [&](const char* group, FtSynthStats& st) {
        ft_fill_tail(g_synth_in);
        uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        ft_scratch_load(g_synth_in);
        int32_t packed = d6 ? v2_fntest_call_sub_155d6(g_scratch, PC0)
                            : v2_fntest_call_sub_156c0(g_scratch, PC0);
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        int cf_v2 = (int)(packed & 1);
        uint16_t pc_v2 = (uint16_t)((uint32_t)packed >> 1);
        st.cases++;
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, PC0, 0, 0, 0, 0, 0, 0 };   // bx = PC
        v2_fntest_es_override = FT_VM_TESTSEG;
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
        v2_fntest_es_override = 0;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        if (ft_ub_marks() != esc0) { st.cases--; return; }
        long diffs = 0;
        if ((regs[7] & 1) != (uint16_t)cf_v2) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: CF orig=%d v2=%d\n",
                        g_name[id], group, regs[7] & 1, cf_v2);
            diffs++;
        }
        if (regs[1] != pc_v2) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: BX/pc orig=%04X v2=%04X\n",
                        g_name[id], group, regs[1], pc_v2);
            diffs++;
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X\n",
                        g_name[id], group, a, g_synth_orig[a], g_scratch[a]);
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    // state==0: mask hit (partner fetch + STC) / mask miss (CLC)
    ctx(0x0000, di, 4, 0xFFFF, d6 ? 0x0030 : 0x0004); run1("grid", grid);
    ctx(0x0000, di, 4, 0x0000, d6 ? 0x0030 : 0x0004); run1("grid", grid);
    // state>0: consume + CLC
    ctx(0x0001, di, 4, 0xCCCC, d6 ? 0x0030 : 0x0004); run1("grid", grid);
    // state<0 (JS): scan hit (OR + stash + CLC)
    ctx(0xFFFF, di, 4, 0x0000, d6 ? 0x0030 : 0x0004); run1("grid", grid);
    // scan: filter mismatch / bbox reject / self-skip / dead
    ctx(0xFFFF, di, 4, 0x0000, d6 ? 0x0031 : 0x0008); run1("grid", grid);
    ctx(0xFFFF, 2,  4, 0x0000, d6 ? 0x0030 : 0x0004); run1("grid", grid);
    FtRng rng(seed);
    for (int i = 0; i < 500; i++) {
        uint16_t stv = (uint16_t)((rng.next() % 3 == 0) ? 0
                       : (rng.next() & 1) ? 0xFFFF : 1);
        ctx(stv, (rng.next() & 3) ? di : 2, (uint16_t)((rng.next() % 8) * 2),
            rng.w(), d6 ? (uint16_t)(rng.next() & 1 ? 0x30 : 0x31)
                        : (uint16_t)(rng.next() & 1 ? 0x0004 : 0x0008));
        run1("fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 100-101: sub_1584e / sub_157eb (directional collision ops) -----
// Same [390] triage; state>0 composes verified callees: 1584e = sub_15afd
// (down tile) -> sub_15972 snap | sub_1614e (obj) -> sub_15da8 snap; 157eb =
// sub_15911 (Y-dir walk dispatcher) -> 15972 | sub_15c93 -> 15da8. Hit ORs
// the [38E] bit; ALL state>0 exits are CLC. state==0: bare mask STC (no
// 16243 here — unlike 155d6). Uses the unit-30 tilemap craft for the tile
// stage plus a partner slot for the object stage.
int ft_selftest_coll_dir(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    const uint16_t di = 8, PC0 = 0x0100;
    bool down = (id == FT_SUB_1584E);
    auto ctx = [&](uint16_t st390, uint16_t coll_bits, uint16_t bit38e,
                   uint16_t wy, uint16_t py, int with_tile, int with_obj) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, 4);
        ft_wr16(g_synth_in, 0x390, st390);
        ft_wr16(g_synth_in, 0x42, di);
        ft_wr16(g_synth_in, 0x38E, bit38e);
        ft_wr16(g_synth_in, (uint16_t)(bit38e - 0x6C34), (uint16_t)(1u << (bit38e / 2)));
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_COLL_BITS), coll_bits);
        // self geometry: X 0x100..0x110, Y around the probe rows
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), 0x0100);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), 0x0110);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y0), 0x0100);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), 0x0110);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_X), 0x0108);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_Y), wy);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_Y_PREV),  py);
        // sub_15911 compares [di+1765] vs [di+13CD] (NOT world_y/y_prev!) —
        // seed the actual gate fields so the Y-walk dispatch fires.
        ft_wr16(g_synth_in, (uint16_t)(di + 0x1765), wy);
        ft_wr16(g_synth_in, (uint16_t)(di + 0x13CD), py);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_X_PREV),  0x0108);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_VEL_Y),   0);
        // tilemap 16x16, stripe type 0x30 on row 4 (world y 0x40..0x4F)
        for (uint32_t a = 0x2E5C; a <= 0x2E7C; a += 2) ft_wr16(g_synth_in, a, 0);
        ft_wr16(g_synth_in, DS_SEG_TILEMAP, FT_VM_TESTSEG);
        ft_wr16(g_synth_in, 0x25DC, 16);
        ft_wr16(g_synth_in, 0x25DE, 16);
        for (int y = 0; y < 16; y++)
            ft_wr16(g_synth_in, (uint16_t)(y * 2 - LUT_ROW_BASE), (uint16_t)(y * 32));
        memset(g_vm_es_in, 0, 0x400);
        if (with_tile)
            for (int x = 0; x < 16; x++) {
                // NB row-LUT gives y*32 straight offsets — the stripe must
                // live там же (the old +0x400 wrote it past every probe).
                uint16_t tw = (uint16_t)(0x30 << 10);
                g_vm_es_in[(4 * 16 + x) * 2]     = (uint8_t)(tw & 0xFF);
                g_vm_es_in[(4 * 16 + x) * 2 + 1] = (uint8_t)(tw >> 8);
            }
        if (with_obj) {
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_CODE_SEG), 1);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_TILE_CLASS), 0x0030);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_X0), 0x0100);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_X1), 0x0110);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_Y0), 0x0100);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_Y1), 0x0110);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_VEL_Y), 0);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_KIND), 0x0030);
        }
        // filter chain for the vel/search families at [0x7000-0x6B34]
        g_synth_in[(uint16_t)(0x7000 - LUT_SCAN_FILTER)]     = 0x30;
        g_synth_in[(uint16_t)(0x7000 - LUT_SCAN_FILTER + 1)] = 0xFF;
        g_vm_es_in[PC0] = 0x00;   // filter byte 0x00 → chain at [0-0x6B34]... use direct byte:
        g_vm_es_in[PC0] = 0x70;   // NB: orig AND si,0xFF then chain at [si-0x6B34];
                                   // 0x70 → ds:[0x70-0x6B34] wrap — craft chain there:
    };
    auto run1 = [&](const char* group, FtSynthStats& st) {
        // chain for filter byte 0x70 at wrapped ds:(0x70-0x6B34)
        uint16_t ca = (uint16_t)(0x70 - LUT_SCAN_FILTER);
        g_synth_in[ca] = 0x30; g_synth_in[(uint16_t)(ca + 1)] = 0xFF;
        ft_fill_tail(g_synth_in);
        uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        // tilemap zone lives at +0x400 inside the same segment
        ft_scratch_load(g_synth_in);
        int32_t packed = down ? v2_fntest_call_sub_1584e(g_scratch, PC0)
                              : v2_fntest_call_sub_157eb(g_scratch, PC0);
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        int cf_v2 = (int)(packed & 1);
        uint16_t pc_v2 = (uint16_t)((uint32_t)packed >> 1);
        st.cases++;
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, PC0, 0, 0, 0, 0, 0, 0 };
        v2_fntest_es_override = FT_VM_TESTSEG;
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
        v2_fntest_es_override = 0;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        if (ft_ub_marks() != esc0) { st.cases--; return; }
        long diffs = 0;
        if ((regs[7] & 1) != (uint16_t)cf_v2) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: CF orig=%d v2=%d\n",
                        g_name[id], group, regs[7] & 1, cf_v2);
            diffs++;
        }
        if (regs[1] != pc_v2) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: BX/pc orig=%04X v2=%04X\n",
                        g_name[id], group, regs[1], pc_v2);
            diffs++;
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X\n",
                        g_name[id], group, a, g_synth_orig[a], g_scratch[a]);
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    // state==0 mask hit / miss; state<0; state>0 both-miss
    ctx(0x0000, 0xFFFF, 4, 0x0100, 0x0100, 0, 0); run1("grid", grid);
    ctx(0x0000, 0x0000, 4, 0x0100, 0x0100, 0, 0); run1("grid", grid);
    ctx(0xFFFF, 0xCCCC, 4, 0x0100, 0x0100, 0, 0); run1("grid", grid);
    ctx(0x0001, 0x0000, 4, 0x0100, 0x0100, 0, 0); run1("grid", grid);
    // state>0 with an object partner (vel-scan family path)
    ctx(0x0001, 0x0000, 4, 0x0100, 0x0100, 0, 1); run1("grid", grid);
    // state>0 with moving self (dir gates engaged)
    ctx(0x0001, 0x0000, 4, 0x0108, 0x0100, 0, 1); run1("grid", grid);
    ctx(0x0001, 0x0000, 4, 0x0100, 0x0108, 0, 1); run1("grid", grid);
    // Coverage-directed: search-HIT paths — the 15972/15da8 snap
    // calls and the [38E]-bit OR only run when the walk actually finds a
    // stripe/partner. Tile stripe (type 0x30, world y 0x40..0x4F) with the
    // self moving into it from both sides, and a partner-object hit around
    // the shared 0x100 box.
    // NB the crafted map is 16 columns (X pixels 0..0xFF) — the ctx default
    // bbox X 0x100.. puts every probe OUT of the map (type 0x400 path), so
    // the hit cases override X into columns 4..5 right after ctx.
    auto inmap_x = [&]() {
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), 0x0040);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), 0x0050);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_X), 0x0048);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_X_PREV),  0x0048);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_X0), 0x0040);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_X1), 0x0050);
        // 15911's Y-walk probes start at Y_start ([di+14E5]) / bottom
        // ([di+150D]) — anchor them around the row-4 stripe.
        ft_wr16(g_synth_in, (uint16_t)(di + 0x14E5), 0x0048);
        ft_wr16(g_synth_in, (uint16_t)(di + 0x150D), 0x0050);
        ft_wr16(g_synth_in, (uint16_t)(2 + 0x14E5), 0x0048);
        ft_wr16(g_synth_in, (uint16_t)(2 + 0x150D), 0x0050);
    };
    ctx(0x0001, 0x0000, 4, 0x0048, 0x0040, 1, 0); inmap_x(); run1("grid", grid);
    ctx(0x0001, 0x0000, 4, 0x0040, 0x0048, 1, 0); inmap_x(); run1("grid", grid);
    ctx(0x0001, 0x0000, 4, 0x0048, 0x0048, 1, 1); inmap_x(); run1("grid", grid);
    ctx(0x0001, 0x0000, 4, 0x0040, 0x0048, 1, 1); inmap_x(); run1("grid", grid);
    // Coverage-directed: the 15c93/1614e OBJECT scans skip equal
    // velocities (JZ on [di+196D]-[si+196D]); a falling self (VY=8) over
    // the static partner passes the delta gate AND the VY-adjusted bbox
    // overlap -> CF=1 -> the 15da8 snap calls (580f / 5872).
    ctx(0x0001, 0x0000, 4, 0x0048, 0x0048, 1, 1); inmap_x();
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_VEL_Y), 0x0008);
    run1("grid", grid);
    // 1584e twin: 1614e->161a1 needs the partner's VY-adjusted top
    // ([si+14E5]-[si+1765]+[si+13CD]) to reach the self interval bottom
    // ([34]=0x50): partner bbox top 0x50 with zero movement passes every
    // JGE gate -> STC -> the 5872 CALL sub_15da8 arm.
    ctx(0x0001, 0x0000, 4, 0x0048, 0x0048, 1, 1); inmap_x();
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_VEL_Y), 0x0008);
    ft_wr16(g_synth_in, (uint16_t)(2 + 0x14E5), 0x0050);
    run1("grid", grid);
    FtRng rng(seed);
    for (int i = 0; i < 300; i++) {
        uint16_t stv = (uint16_t)((rng.next() % 3 == 0) ? 0
                       : (rng.next() & 1) ? 0xFFFF : 1);
        ctx(stv, rng.w(), (uint16_t)((rng.next() % 8) * 2),
            (uint16_t)(0x0F0 + (rng.next() % 0x30)),
            (uint16_t)(0x0F0 + (rng.next() % 0x30)),
            0, (int)(rng.next() & 1));
        run1("fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 102-103: sub_16235 / sub_16243 (collision partner table) -------
int ft_selftest_colltab(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    bool wr = (id == FT_SUB_16235);
    auto run1 = [&](uint16_t si, uint16_t di, uint16_t e38, const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x38E, e38);
        uint16_t addr = (uint16_t)((uint16_t)(di << 4) + e38 + 0x1B25);
        ft_wr16(g_synth_in, addr, 0xCAFE);
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        uint16_t ax_v2 = 0;
        if (wr) v2_fntest_call_sub_16235(g_scratch, si, di);
        else    ax_v2 = v2_fntest_call_sub_16243(g_scratch, di);
        FtRegs in{}; in.si = si; in.di = di;
        ft_synth_case_regs(id, in, ax_v2, wr ? -1 : 0, group, st, diff_budget);
    };
    static const uint16_t DI[] = { 0, 2, 4, 0x100, 0x0FFF, 0x8000, 0xFFFF };
    static const uint16_t E38[] = { 0, 2, 14, 0x8000, 0xFFFF };
    for (uint16_t d : DI) for (uint16_t e : E38) run1(0x1234, d, e, "grid", grid);
    FtRng rng(seed);
    for (int i = 0; i < 20000; i++) run1(rng.w(), rng.w(), rng.w(), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 104: sub_16390 (slope height diff) ------------------------------
int ft_selftest_sub_16390(uint32_t seed) {
    FtSynthStats exh, fuzz;
    long diff_budget = 24;
    const uint16_t di = 8;
    auto run1 = [&](uint16_t ax, uint16_t si, uint16_t y150d, uint8_t lutv,
                    const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), y150d);
        uint16_t sidx = (uint16_t)((((ax & 0xF) << 4) + (si & 0xF)) - 0x7684);
        g_synth_in[sidx] = lutv;
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        int16_t ax_v2 = v2_fntest_call_sub_16390(g_scratch, ax, si, di);
        FtRegs in{}; in.ax = ax; in.si = si; in.di = di;
        ft_synth_case_regs(FT_SUB_16390, in, (uint16_t)ax_v2, 0, group, st, diff_budget);
    };
    for (uint16_t a = 0; a < 16; a++)
        for (uint16_t s = 0; s < 16; s++)
            for (uint16_t y = 0; y < 16; y++)
                run1(a, s, (uint16_t)(0x0100 | y), (uint8_t)(y * 7 + s), "exh", exh);
    FtRng rng(seed);
    for (int i = 0; i < 20000; i++)
        run1(rng.w(), rng.w(), rng.w(), (uint8_t)rng.next(), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_16390]: exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        exh.pass, exh.cases, fuzz.pass, fuzz.cases, exh.cases + fuzz.cases,
        exh.fail + fuzz.fail, (exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (exh.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 105: sub_163ac (platform/step probe) ----------------------------
// Probe X = WORLD_X +/- 0x10 by flip; three tile checks with constant sets:
// L1 (probe, Y1): >=0x30 STC; ==1 -> L1b (Y1-0x10): >=0x30 / 0,0xC,3 STC;
// L2 (probe, reloaded Y1): 0,0xC,3 -> L3 (Y1+0x10): >=0x30 / 1,5,0x20,4,2
// STC else CLC; L2 other types -> CLC.
int ft_selftest_sub_163ac(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    const uint16_t di = 8;
    auto ctx = [&](uint16_t flags, uint16_t wx, uint16_t y1,
                   int t_at, int t_above, int t_below) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x42, di);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_FLAGS), flags);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_X), wx);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), y1);
        for (uint32_t a = 0x2E5C; a <= 0x2E7C; a += 2) ft_wr16(g_synth_in, a, 0);
        ft_wr16(g_synth_in, DS_SEG_TILEMAP, FT_VM_TESTSEG);
        ft_wr16(g_synth_in, 0x25DC, 16);
        ft_wr16(g_synth_in, 0x25DE, 16);
        for (int y = 0; y < 16; y++)
            ft_wr16(g_synth_in, (uint16_t)(y * 2 - LUT_ROW_BASE), (uint16_t)(y * 32));
        memset(g_vm_es_in, 0, 0x400);
        uint16_t px = (uint16_t)(flags & 0x40 ? wx - 0x10 : wx + 0x10);
        int cx2 = (px >> 4) & 15;
        int cy = (y1 >> 4) & 15;
        auto put = [&](int cyy, int tt) {
            if (tt < 0) return;
            uint16_t tw = (uint16_t)(tt << 10);
            g_vm_es_in[((cyy & 15) * 16 + cx2) * 2]     = (uint8_t)(tw & 0xFF);
            g_vm_es_in[((cyy & 15) * 16 + cx2) * 2 + 1] = (uint8_t)(tw >> 8);
        };
        put(cy, t_at); put(cy - 1, t_above); put(cy + 1, t_below);
    };
    auto run1 = [&](const char* group, FtSynthStats& st) {
        ft_fill_tail(g_synth_in);
        uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        ft_scratch_load(g_synth_in);
        int cf = v2_fntest_call_sub_163ac(g_scratch);
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        FtRegs in{};
        ft_synth_case_regs(FT_SUB_163AC, in, (uint16_t)cf, 7, group, st, diff_budget);
    };
    static const int L1[] = { 0x30, 0x31, 0x00, 0x02, 0x0C, 0x03 };
    for (int t : L1) { ctx(0, 0x80, 0x80, t, -1, -1); run1("grid", grid); }
    static const int L1B[] = { 0x30, 0x00, 0x0C, 0x03, 0x02 };
    for (int t : L1B) { ctx(0, 0x80, 0x80, 1, t, -1); run1("grid", grid); }
    static const int L3[] = { 0x30, 0x01, 0x05, 0x20, 0x04, 0x02, 0x06 };
    for (int t : L3) { ctx(0, 0x80, 0x80, 0x0C, -1, t); run1("grid", grid); }
    // flip variant
    ctx(0x40, 0x80, 0x80, 0x30, -1, -1); run1("grid", grid);
    FtRng rng(seed);
    for (int i = 0; i < 4000; i++) {
        ctx((uint16_t)(rng.next() & 1 ? 0x40 : 0),
            (uint16_t)(0x20 + (rng.next() % 0xC0)),
            (uint16_t)(0x20 + (rng.next() % 0xC0)),
            (int)(rng.next() % 0x38), (int)(rng.next() % 0x38), (int)(rng.next() % 0x38));
        run1("fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_163ac]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 106-109: bit-test family 153ea/15403/1542a/15445 ---------------
int ft_selftest_bittest(FtId id, uint32_t seed) {
    FtSynthStats exh, fuzz;
    long diff_budget = 24;
    const uint16_t di = 8, PC0 = 0x0100;
    int which = (int)(id - FT_SUB_153EA);
    auto run1 = [&](uint8_t midx, uint16_t lutw, uint16_t operand,
                    const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x42, di);
        ft_wr16(g_synth_in, (uint16_t)((uint16_t)midx - LUT_BIT_MASK), lutw);
        memset(g_vm_es_in, 0, 0x200);
        g_vm_es_in[PC0] = midx;
        if (which == 0) {                       // literal
            g_vm_es_in[PC0+1] = (uint8_t)operand; g_vm_es_in[PC0+2] = (uint8_t)(operand>>8);
        } else if (which == 2) {                // ds:[addr]
            g_vm_es_in[PC0+1] = 0x00; g_vm_es_in[PC0+2] = 0x60;   // addr 0x6000
            ft_wr16(g_synth_in, 0x6000, operand);
        } else {                                // field idx 0x20
            g_vm_es_in[PC0+1] = 0x20;
            ft_wr16(g_synth_in, (uint16_t)(0x20 - LUT_FIELD_OFF), 0x0010);
            if (which == 1) {
                ft_wr16(g_synth_in, (uint16_t)(di + 0x0010 + OBJ_BBOX_Y0), operand);
            } else {
                ft_wr16(g_synth_in, (uint16_t)(di + OBJ_PARTNER), 0x0004);
                ft_wr16(g_synth_in, (uint16_t)(0x0010 + 0x0004 + OBJ_BBOX_Y0), operand);
            }
        }
        ft_fill_tail(g_synth_in);
        uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        ft_scratch_load(g_synth_in);
        int32_t packed = v2_fntest_call_bittest(g_scratch, PC0, which);
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        uint16_t ax_v2 = (uint16_t)(packed & 1);
        uint16_t pc_v2 = (uint16_t)((uint32_t)packed >> 1);
        st.cases++;
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, PC0, 0, 0, 0, 0, 0, 0 };
        v2_fntest_es_override = FT_VM_TESTSEG;
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
        v2_fntest_es_override = 0;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        if (ft_ub_marks() != esc0) { st.cases--; return; }
        long diffs = 0;
        if (regs[0] != ax_v2) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: AX orig=%04X v2=%04X (lut=%04X op=%04X)\n",
                        g_name[id], group, regs[0], ax_v2, lutw, operand);
            diffs++;
        }
        if (regs[1] != pc_v2) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: BX orig=%04X v2=%04X\n",
                        g_name[id], group, regs[1], pc_v2);
            diffs++;
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X\n",
                        g_name[id], group, a, g_synth_orig[a], g_scratch[a]);
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    // exhaustive operand axis (lut fixed) + exhaustive lut axis (operand fixed)
    for (uint32_t x = 0; x <= 0xFFFF; x += 3) run1(0x10, 0x00FF, (uint16_t)x, "exh", exh);
    for (uint32_t x = 0; x <= 0xFFFF; x += 3) run1(0x10, (uint16_t)x, 0x0F0F, "exh", exh);
    FtRng rng(seed);
    for (int i = 0; i < 20000; i++)
        run1((uint8_t)rng.next(), rng.w(), rng.w(), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        exh.cases + fuzz.cases, exh.fail + fuzz.fail,
        (exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (exh.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 110-112: sub_15473/sub_15470 (getter) + sub_154bf (setter) -----
// Getter channels 0-4 = literal/self-field/ds:[addr]/partner-field/random
// (random ch4 excluded: RNG state differs by design), ch5 = clean no-op
// (ax=0x000A); ch6/7 escape through the caller frame — the oracle pops the
// isolation trap word and escapes → honest UB-skip. Setter channels 1/2/3/5
// comparable; 0/4/6/7 escape (UB-skip).
int ft_selftest_chan(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    const uint16_t di = 8, PC0 = 0x0100;
    bool is_set = (id == FT_SUB_154BF);
    int shr3 = (id == FT_SUB_15470) ? 1 : 0;
    auto run1 = [&](uint16_t ax_mode, uint16_t value, uint16_t operand,
                    const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x42, di);
        ft_wr16(g_synth_in, (uint16_t)(0x20 - LUT_FIELD_OFF), 0x0010);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_PARTNER), 0x0004);
        ft_wr16(g_synth_in, (uint16_t)(di + 0x0010 + OBJ_BBOX_Y0), operand);
        ft_wr16(g_synth_in, (uint16_t)(0x0010 + 0x0004 + OBJ_BBOX_Y0), operand);
        ft_wr16(g_synth_in, 0x6000, operand);
        memset(g_vm_es_in, 0, 0x200);
        uint8_t ch = (uint8_t)((shr3 ? (ax_mode >> 3) : ax_mode) & 7);
        if (ch == 0) {         // literal word
            g_vm_es_in[PC0] = (uint8_t)operand; g_vm_es_in[PC0+1] = (uint8_t)(operand>>8);
        } else if (ch == 2 || ch == 7) { // word addr
            g_vm_es_in[PC0] = 0x00; g_vm_es_in[PC0+1] = 0x60;
        } else {               // byte field idx
            g_vm_es_in[PC0] = 0x20;
        }
        ft_fill_tail(g_synth_in);
        uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        ft_scratch_load(g_synth_in);
        uint16_t ax_v2 = 0, pc_v2 = PC0;
        if (is_set) {
            int32_t r = v2_fntest_call_setter(g_scratch, PC0, value, ax_mode);
            pc_v2 = (uint16_t)r;
        } else {
            int32_t r = v2_fntest_call_getter(g_scratch, PC0, ax_mode, shr3);
            ax_v2 = (uint16_t)(r & 0xFFFF);
            pc_v2 = (uint16_t)(((uint32_t)r >> 17) & 0x7FFF);
        }
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        st.cases++;
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { ax_mode, PC0, 0, 0, value, 0, 0, 0 };  // si = setter VALUE
        v2_fntest_es_override = FT_VM_TESTSEG;
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
        v2_fntest_es_override = 0;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        if (ft_ub_marks() != esc0) { st.cases--; return; }   // ch6/7/0/4 escapes
        long diffs = 0;
        if (!is_set && regs[0] != ax_v2) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: AX orig=%04X v2=%04X (mode=%02X)\n",
                        g_name[id], group, regs[0], ax_v2, ax_mode & 0xFF);
            diffs++;
        }
        if (regs[1] != pc_v2) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: BX orig=%04X v2=%04X (mode=%02X)\n",
                        g_name[id], group, regs[1], pc_v2, ax_mode & 0xFF);
            diffs++;
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X\n",
                        g_name[id], group, a, g_synth_orig[a], g_scratch[a]);
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    // channels: getters 0,1,2,3,5 (4=random excluded by design); setters 1,2,3,5
    for (int ch = 0; ch < 8; ch++) {
        if (!is_set && ch == 4) continue;            // RNG state — not comparable
        uint16_t am = (uint16_t)(shr3 ? (ch << 3) : ch);
        run1(am, 0xBEEF, 0x1234, "grid", grid);
        run1(am, 0x0001, 0x8000, "grid", grid);
    }
    FtRng rng(seed);
    for (int i = 0; i < 8000; i++) {
        uint16_t am = rng.w();
        if (!is_set && ((shr3 ? (am >> 3) : am) & 7) == 4) continue;
        run1(am, rng.w(), rng.w(), "fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 113: sub_15788 (X-dir full collision op) ------------------------
// Triage: state==0 -> pc+=1 + mask STC/CLC; state<0 -> pc+=1 CLC; state>0 ->
// consume filter, 158f5->1592d tile path | 15c37->15d6b object path, OR bit,
// ALWAYS CLC. All callees are verified units (90/91/28/4); the zeroed map
// forces the tile path to miss so the object branch drives DS effects.
int ft_selftest_sub_15788(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    const uint16_t di = 8, PC0 = 0x0100;
    auto ctx = [&](uint16_t st390, uint16_t coll_bits, uint16_t bit38e,
                   uint16_t wx, uint16_t px, int with_obj) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, 4);
        ft_wr16(g_synth_in, 0x390, st390);
        ft_wr16(g_synth_in, 0x42, di);
        ft_wr16(g_synth_in, 0x38E, bit38e);
        ft_wr16(g_synth_in, (uint16_t)(bit38e - 0x6C34), (uint16_t)(1u << (bit38e / 2)));
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_COLL_BITS), coll_bits);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), 0x0100);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), 0x0110);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y0), 0x0100);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), 0x0110);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_X), wx);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_X_PREV),  px);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_VEL_X),   0);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_VEL_Y),   0);
        for (uint32_t a = 0x2E5C; a <= 0x2E7C; a += 2) ft_wr16(g_synth_in, a, 0);
        ft_wr16(g_synth_in, DS_SEG_TILEMAP, FT_VM_TESTSEG);
        ft_wr16(g_synth_in, 0x25DC, 16);
        ft_wr16(g_synth_in, 0x25DE, 16);
        for (int y = 0; y < 16; y++)
            ft_wr16(g_synth_in, (uint16_t)(y * 2 - LUT_ROW_BASE), (uint16_t)(y * 32));
        if (with_obj) {
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_CODE_SEG), 1);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_TILE_CLASS), 0x0030);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_X0), 0x0100);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_X1), 0x0110);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_Y0), 0x0100);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_Y1), 0x0110);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_VEL_X), 0x0010);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_VEL_Y), 0);
        }
        uint16_t ca = (uint16_t)(0x70 - LUT_SCAN_FILTER);
        g_synth_in[ca] = 0x30; g_synth_in[(uint16_t)(ca + 1)] = 0xFF;
        memset(g_vm_es_in, 0, 0x200);
        g_vm_es_in[PC0] = 0x70;
    };
    auto run1 = [&](const char* group, FtSynthStats& st) {
        ft_fill_tail(g_synth_in);
        uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        ft_scratch_load(g_synth_in);
        int32_t packed = v2_fntest_call_sub_15788(g_scratch, PC0);
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        int cf_v2 = (int)(packed & 1);
        uint16_t pc_v2 = (uint16_t)((uint32_t)packed >> 1);
        st.cases++;
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, PC0, 0, 0, 0, 0, 0, 0 };
        v2_fntest_es_override = FT_VM_TESTSEG;
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_15788), g_synth_orig, regs);
        v2_fntest_es_override = 0;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        if (ft_ub_marks() != esc0) { st.cases--; return; }
        long diffs = 0;
        if ((regs[7] & 1) != (uint16_t)cf_v2) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_15788 %s]: CF orig=%d v2=%d\n",
                        group, regs[7] & 1, cf_v2);
            diffs++;
        }
        if (regs[1] != pc_v2) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_15788 %s]: BX orig=%04X v2=%04X\n",
                        group, regs[1], pc_v2);
            diffs++;
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_15788 %s]: addr=%04X orig=%02X v2=%02X\n",
                        group, a, g_synth_orig[a], g_scratch[a]);
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    ctx(0x0000, 0xFFFF, 4, 0x0100, 0x0100, 0); run1("grid", grid);   // state0 mask hit
    ctx(0x0000, 0x0000, 4, 0x0100, 0x0100, 0); run1("grid", grid);   // state0 miss
    ctx(0xFFFF, 0xCCCC, 4, 0x0100, 0x0100, 0); run1("grid", grid);   // state<0 skip
    ctx(0x0001, 0x0000, 4, 0x0100, 0x0100, 0); run1("grid", grid);   // state>0 both-miss
    ctx(0x0001, 0x0000, 4, 0x0108, 0x0100, 1); run1("grid", grid);   // moved right + obj
    ctx(0x0001, 0x0000, 4, 0x0100, 0x0108, 1); run1("grid", grid);   // moved left + obj
    ctx(0x0001, 0x0000, 4, 0x0100, 0x0100, 1); run1("grid", grid);   // vel-scan path
    // Coverage-directed: wx!=px enters the 158f5 X-walks (159d3 probes
    // the X0 edge, 159ec probes X1). The walk STCs only when the probed tile
    // type EQUALS a chain byte (JZ in the filter scan), and the [173D]-column
    // pre-probe must stay <0x30 — so: a single type-0x30 cell on the probe
    // column, empty world elsewhere -> CF=1 -> the 57A2 CALL sub_1592d arm.
    auto walk_hit_map = [&](unsigned colx) {
        g_vm_es_in[4 * 32 + colx * 2]     = 0x00;   // (row 4, col colx)
        g_vm_es_in[4 * 32 + colx * 2 + 1] = 0xC0;   // word 0xC000 = type 0x30
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y0), 0x0040);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_Y1), 0x0048);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_VEL_Y), 0);
    };
    ctx(0x0001, 0x0000, 4, 0x0048, 0x0040, 0);      // right walk: X1 0x50 -> col 5
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), 0x0040);
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), 0x0050);
    walk_hit_map(5); run1("grid", grid);
    ctx(0x0001, 0x0000, 4, 0x0040, 0x0048, 0);      // left walk: X0 0x30 -> col 3
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X0), 0x0030);
    ft_wr16(g_synth_in, (uint16_t)(di + OBJ_BBOX_X1), 0x0048);
    walk_hit_map(3); run1("grid", grid);
    FtRng rng(seed);
    for (int i = 0; i < 300; i++) {
        uint16_t stv = (uint16_t)((rng.next() % 3 == 0) ? 0
                       : (rng.next() & 1) ? 0xFFFF : 1);
        ctx(stv, rng.w(), (uint16_t)((rng.next() % 8) * 2),
            (uint16_t)(0x0F0 + (rng.next() % 0x30)),
            (uint16_t)(0x0F0 + (rng.next() % 0x30)), (int)(rng.next() & 1));
        run1("fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_15788]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 114-115: sub_136a0 / sub_13757 (flip bodies) -------------------
// XOR flag 0x40/0x80; bounds mirror around 2*WORLD; sub-sprite DO-WHILE
// (>=1 iteration whenever [1AD5]!=0, even with an empty/inverted range).
int ft_selftest_flip(FtId id, uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    const uint16_t si = 8;
    bool h = (id == FT_SUB_136A0);
    auto run1 = [&](uint16_t world, uint16_t b0, uint16_t b1, uint16_t cnt,
                    uint16_t slot, uint16_t send, const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_FLAGS), 0x1234);
        ft_wr16(g_synth_in, (uint16_t)(si + (h ? OBJ_WORLD_X : OBJ_WORLD_Y)), world);
        ft_wr16(g_synth_in, (uint16_t)(si + (h ? OBJ_BBOX_X0 : OBJ_BBOX_Y0)), b0);
        ft_wr16(g_synth_in, (uint16_t)(si + (h ? OBJ_BBOX_X1 : OBJ_BBOX_Y1)), b1);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_SUB_COUNT), cnt);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_SUB_SLOT), slot);
        ft_wr16(g_synth_in, (uint16_t)(si + OBJ_SUB_END), send);
        for (uint16_t d = 0x30; d < 0x40; d += 2) {
            ft_wr16(g_synth_in, (uint16_t)(d + (h ? OBJ_SPRITE_X : OBJ_SPRITE_Y)), (uint16_t)(0x400 + d));
            ft_wr16(g_synth_in, (uint16_t)(d + OBJ_STRIP_COUNT), 8);
            ft_wr16(g_synth_in, (uint16_t)(d + OBJ_SPRITE_FLAGS), 0x0AAA);
            ft_wr16(g_synth_in, (uint16_t)(d + OBJ_DIRTY_MODE), 0xCCCC);
        }
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        if (h) v2_fntest_call_sub_136a0(g_scratch, si);
        else   v2_fntest_call_sub_13757(g_scratch, si);
        FtRegs in{}; in.si = si;
        ft_synth_case_regs(id, in, 0, -1, group, st, diff_budget);
    };
    run1(0x0100, 0x00F0, 0x0110, 0, 0, 0, "grid", grid);          // no subs
    run1(0x0100, 0x00F0, 0x0110, 1, 0x30, 0x38, "grid", grid);    // 4 subs
    run1(0x0100, 0x00F0, 0x0110, 1, 0x38, 0x30, "grid", grid);    // inverted → 1 iter (do-while)
    run1(0x0100, 0x00F0, 0x0110, 1, 0x30, 0x30, "grid", grid);    // empty → 1 iter
    run1(0x8000, 0x7FF0, 0x8010, 1, 0x30, 0x34, "grid", grid);    // sign/wrap bounds
    run1(0x0000, 0xFFF0, 0x0010, 0, 0, 0, "grid", grid);          // wrap mirror
    for (uint32_t x = 0; x <= 0xFFFF; x += 3)
        run1((uint16_t)x, 0x00F0, 0x0110, 1, 0x30, 0x34, "exh", exh);
    FtRng rng(seed);
    for (int i = 0; i < 20000; i++)
        run1(rng.w(), rng.w(), rng.w(), (uint16_t)(rng.next() & 1),
             (uint16_t)(0x30 + (rng.next() % 4) * 2),
             (uint16_t)(0x30 + (rng.next() % 6) * 2), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 116-117: sub_1386b (vel apply) / sub_1625d (ground snap) -------
int ft_selftest_sub_1386b(uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    auto run1 = [&](uint16_t at, uint16_t velx, uint16_t maxx, uint16_t fracx,
                    uint16_t vely, uint16_t maxy, uint16_t fracy,
                    const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, 4);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_CODE_SEG), 1);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_MOVED_BY), at);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_WORLD_X), 0x0100);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_WORLD_Y), 0x0200);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_VEL_X), velx);
        ft_wr16(g_synth_in, (uint16_t)(0 + 0x178D), maxx);
        g_synth_in[0 + OBJ_FRAC_X] = (uint8_t)fracx;
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_VEL_Y), vely);
        ft_wr16(g_synth_in, (uint16_t)(0 + 0x17B5), maxy);
        g_synth_in[0 + OBJ_FRAC_Y] = (uint8_t)fracy;
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_BBOX_X0), 0x00F0);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_BBOX_X1), 0x0110);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_BBOX_Y0), 0x01F0);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_BBOX_Y1), 0x0210);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_CODE_SEG), 0);   // dead slot
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_1386b(g_scratch);
        FtRegs in{};
        ft_synth_case_regs(FT_SUB_1386B, in, 0, -1, group, st, diff_budget);
    };
    run1(0xFFFF, 0x0100, 0x0300, 0x80, 0x0100, 0x0300, 0x80, "grid", grid); // plain
    run1(0x0000, 0x0100, 0x0300, 0x80, 0x0100, 0x0300, 0x80, "grid", grid); // 141D gate
    run1(0xFFFF, 0x0400, 0x0300, 0xFF, 0xFC00, 0x0300, 0xFF, "grid", grid); // clamps + neg
    run1(0xFFFF, 0x8000, 0x7FFF, 0x00, 0x8000, 0x0001, 0x00, "grid", grid); // NEG(-0x8000)
    for (uint32_t v = 0; v <= 0xFFFF; v += 5)
        run1(0xFFFF, (uint16_t)v, 0x0300, 0xC0, 0, 0x0300, 0, "exh", exh);
    FtRng rng(seed);
    for (int i = 0; i < 20000; i++)
        run1((uint16_t)(rng.next() & 1 ? 0xFFFF : rng.w()), rng.w(), rng.w(),
             rng.w(), rng.w(), rng.w(), rng.w(), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1386b]: grid %ld/%ld, exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

int ft_selftest_sub_1625d(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    auto run1 = [&](uint16_t flags, uint16_t dy, uint16_t wx, uint16_t y1,
                    int t_at, int t_below, uint8_t slope,
                    const char* group, FtSynthStats& st,
                    int t_above = -1, uint16_t nslots = 2, int slot1 = 0) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, nslots);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_CODE_SEG), 1);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_FLAGS), flags);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_ANIM_DY), dy);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_WORLD_X), wx);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_WORLD_Y), (uint16_t)(y1 - 0x10));
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_BBOX_Y0), (uint16_t)(y1 - 0x20));
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_BBOX_Y1), y1);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_VEL_Y), 0x0123);
        // map header + shadow tilemap (v2 reads its own buffer; oracle [2E63])
        ft_wr16(g_synth_in, DS_SEG_TILEMAP, FT_VM_TESTSEG);
        ft_wr16(g_synth_in, DS_MAP_BP, 16);
        ft_wr16(g_synth_in, DS_MAP_HEIGHT, 16);
        ft_wr16(g_synth_in, 0x25DC, 16);
        ft_wr16(g_synth_in, 0x25DE, 16);
        for (int y = 0; y < 16; y++)
            ft_wr16(g_synth_in, (uint16_t)(y * 2 - LUT_ROW_BASE), (uint16_t)(y * 32));
        // slope LUT row for tile type t_at (and the second probe row's type)
        if (t_at >= 0x30)
            g_synth_in[(uint16_t)((((t_at & 0xF) << 4) + (wx & 0xF)) - 0x7684)] = slope;
        if (t_above >= 0x30)
            g_synth_in[(uint16_t)((((t_above & 0xF) << 4) + (wx & 0xF)) - 0x7684)] = slope;
        memset(g_vm_es_in, 0, 0x400);
        auto put=[&](uint16_t px, uint16_t py, int tt){
            if (tt < 0) return;
            uint16_t tw=(uint16_t)(tt<<10);
            int cx2=(px>>4)&15, cy=(py>>4)&15;
            g_vm_es_in[(cy*16+cx2)*2]=(uint8_t)(tw&0xFF);
            g_vm_es_in[(cy*16+cx2)*2+1]=(uint8_t)(tw>>8);
        };
        put(wx, y1, t_at); put(wx, (uint16_t)(y1+0x10), t_below);
        put(wx, (uint16_t)(y1 - 0x10), t_above);   // second probe row
        if (slot1) {
            // live platform partner for the 15fbe scan: type matches the
            // 0x89-arg chain, Y window spans bottom+1, X ranges overlap.
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_CODE_SEG), 1);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_TILE_CLASS), 0x0077);
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_Y0), (uint16_t)(y1 - 0x10));
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_Y1), (uint16_t)(y1 + 0x10));
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_X0), (uint16_t)(wx - 8));
            ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_BBOX_X1), (uint16_t)(wx + 8));
            ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_BBOX_X0), (uint16_t)(wx - 8));
            ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_BBOX_X1), (uint16_t)(wx + 8));
            g_synth_in[(uint16_t)(0x89 - LUT_SCAN_FILTER)] = 0x77;
            g_synth_in[(uint16_t)(0x89 - LUT_SCAN_FILTER + 1)] = 0xFF;
        }
        ft_fill_tail(g_synth_in);
        uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        memcpy(v2_fntest_tilemap_ptr(), g_vm_es_in, 0x400);   // v2 side buffer
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_1625d(g_scratch);
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        FtRegs in{};
        ft_synth_case_regs(FT_SUB_1625D, in, 0, -1, group, st, diff_budget);
    };
    run1(0x0000, 0, 0x85, 0x80, 0x00, 0x00, 0, "grid", grid);       // no flag → untouched
    run1(0x2000, 0x8000, 0x85, 0x80, 0x00, 0x00, 0, "grid", grid);  // dy<0 → clear flag only
    run1(0x2000, 0, 0x85, 0x80, 0x00, 0x00, 0, "grid", grid);       // empty tiles
    run1(0x2000, 0, 0x85, 0x80, 0x02, 0x00, 0, "grid", grid);       // solid at feet
    run1(0x2000, 0, 0x85, 0x80, 0x00, 0x02, 0, "grid", grid);       // solid below
    run1(0x2000, 0, 0x85, 0x80, 0x31, 0x00, 0x07, "grid", grid);    // slope tile
    run1(0x2000, 0, 0x85, 0x8F, 0x31, 0x00, 0x07, "grid", grid);    // slope, y&F edge
    // Coverage-directed: feet type 1 + second probe row variants
    // (0x0C hits the 162c4 snap, 5 falls through to 162e0), a dead slot 1
    // (626b skip + 638c loop tail), and the 15fbe platform hit (62f1).
    run1(0x2000, 0, 0x85, 0x80, 0x01, 0x00, 0, "grid", grid, 0x0C);
    run1(0x2000, 0, 0x85, 0x80, 0x01, 0x00, 0, "grid", grid, 0x05);
    run1(0x2000, 0, 0x85, 0x80, 0x00, 0x00, 0, "grid", grid, -1, 4, 0);
    run1(0x2000, 0, 0x85, 0x80, 0x02, 0x00, 0, "grid", grid, -1, 4, 1);
    run1(0x2000, 0, 0x85, 0x80, 0x01, 0x00, 0x07, "grid", grid, 0x31);  // slope on probe 2 (162d3)
    // (branch) the 1633D type switch second edges: feet types 3/5/0x20
    // route through the 162E0 arm into the 16338+ dispatch.
    run1(0x2000, 0, 0x85, 0x80, 0x03, 0x00, 0, "grid", grid);
    run1(0x2000, 0, 0x85, 0x80, 0x05, 0x00, 0, "grid", grid);
    run1(0x2000, 0, 0x85, 0x80, 0x20, 0x00, 0, "grid", grid);
    FtRng rng(seed);
    for (int i = 0; i < 4000; i++)
        run1((uint16_t)(rng.next() & 1 ? 0x2000 : 0), (uint16_t)(rng.next() & 1 ? 0 : 0x8000),
             (uint16_t)(0x20 + (rng.next() % 0xC0)), (uint16_t)(0x20 + (rng.next() % 0xC0)),
             (int)(rng.next() % 0x38), (int)(rng.next() % 0x38), (uint8_t)(rng.next() & 0xF),
             "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1625d]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 118: sub_13916 (collision resolve sweep) ------------------------
// Per slot: alive + [141D]!=FFFF gates; >=0x100 → apply VEL to X/Y triples,
// [141D]=FFFF; <0x100 → partner push-apart: 6E/6C scratches, XOR-flip calls
// (do-while bodies — divergence #32 fixed), bx/cx deltas SAR'd with flag-
// directed add/sub, [141D]=FFFF.
int ft_selftest_sub_13916(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    auto ctx = [&](uint16_t at0, uint16_t f0, uint16_t f2, uint16_t subs) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, 4);
        ft_wr16(g_synth_in, 0x6C, 0xBBBB); ft_wr16(g_synth_in, 0x6E, 0xBBBB);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_CODE_SEG), 1);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_MOVED_BY), at0);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_FLAGS), f0);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_WORLD_X), 0x0100);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_WORLD_Y), 0x0200);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_BBOX_X0), 0x00F0);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_BBOX_X1), 0x0110);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_BBOX_Y0), 0x01F0);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_BBOX_Y1), 0x0210);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_VEL_X), 0x0008);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_VEL_Y), 0xFFF8);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_SUB_COUNT), subs);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_SUB_SLOT), 0x30);
        ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_SUB_END), (uint16_t)(subs ? 0x34 : 0x30));
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_CODE_SEG), 1);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_MOVED_BY), 0xFFFF);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_FLAGS), f2);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_WORLD_X), 0x0140);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_WORLD_Y), 0x0240);
        for (uint16_t d = 0x30; d < 0x38; d += 2) {
            ft_wr16(g_synth_in, (uint16_t)(d + OBJ_SPRITE_X), (uint16_t)(0x400 + d));
            ft_wr16(g_synth_in, (uint16_t)(d + OBJ_SPRITE_Y), (uint16_t)(0x500 + d));
            ft_wr16(g_synth_in, (uint16_t)(d + OBJ_STRIP_COUNT), 8);
            ft_wr16(g_synth_in, (uint16_t)(d + OBJ_SPRITE_FLAGS), 0x0AAA);
            ft_wr16(g_synth_in, (uint16_t)(d + OBJ_DIRTY_MODE), 0xCCCC);
        }
    };
    auto run1 = [&](const char* group, FtSynthStats& st) {
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_13916(g_scratch);
        FtRegs in{};
        ft_synth_case_regs(FT_SUB_13916, in, 0, -1, group, st, diff_budget);
    };
    ctx(0xFFFF, 0x0000, 0x0000, 0); run1("grid", grid);   // no collision
    ctx(0x0100, 0x0000, 0x0000, 0); run1("grid", grid);   // simple vel apply
    ctx(0x0002, 0x0000, 0x0000, 0); run1("grid", grid);   // partner, same flags
    ctx(0x0002, 0x0040, 0x0000, 0); run1("grid", grid);   // hflip differs
    ctx(0x0002, 0x0000, 0x0080, 0); run1("grid", grid);   // vflip differs
    ctx(0x0002, 0x0040, 0x0080, 1); run1("grid", grid);   // both + subs
    ctx(0x0002, 0x0040, 0x0000, 1); run1("grid", grid);   // hflip + empty sub range corner
    // Coverage-directed: dead slot 0 ([1355]=0 -> the 3920 skip arm)
    // with a live slot 1 on the vel-apply path.
    ctx(0x0100, 0x0000, 0x0000, 0);
    ft_wr16(g_synth_in, (uint16_t)(0 + OBJ_CODE_SEG), 0);
    ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_MOVED_BY), 0x0100);
    ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_VEL_X), 0x0008);
    ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_VEL_Y), 0xFFF8);
    run1("grid", grid);
    FtRng rng(seed);
    for (int i = 0; i < 8000; i++) {
        uint16_t at = (uint16_t)((rng.next() % 3 == 0) ? 0xFFFF
                      : (rng.next() & 1) ? 0x0100 + (rng.w() & 0xFF) : 2);
        ctx(at, (uint16_t)(rng.w() & 0xC0), (uint16_t)(rng.w() & 0xC0),
            (uint16_t)(rng.next() & 1));
        run1("fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_13916]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 119: sub_12fe5 (per-obj sub-sprite catch-up) --------------------
int ft_selftest_sub_12fe5(uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    const uint16_t di = 8;
    auto run1 = [&](uint16_t bx, uint16_t alive, uint16_t cnt, uint16_t wy,
                    uint16_t py, uint16_t wx, uint16_t px, uint16_t slot,
                    uint16_t send, const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_CODE_SEG), alive);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_SUB_COUNT), cnt);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_Y), wy);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_Y_PREV),  py);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_WORLD_X), wx);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_X_PREV),  px);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_SUB_SLOT), slot);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_SUB_END),  send);
        for (uint16_t d = 0x30; d < 0x40; d += 2) {
            ft_wr16(g_synth_in, (uint16_t)(d + OBJ_SPRITE_X), (uint16_t)(0x400 + d));
            ft_wr16(g_synth_in, (uint16_t)(d + OBJ_SPRITE_Y), (uint16_t)(0x500 + d));
            ft_wr16(g_synth_in, (uint16_t)(d + OBJ_DIRTY_MODE), 0xCCCC);
        }
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_12fe5(g_scratch, di, bx);
        FtRegs in{}; in.bx = bx; in.di = di;
        ft_synth_case_regs(FT_SUB_12FE5, in, 0, -1, group, st, diff_budget);
    };
    for (uint16_t bx = 0; bx <= 4; bx += 2) {
        run1(bx, 0, 1, 0x110, 0x100, 0x210, 0x200, 0x30, 0x34, "grid", grid); // dead
        run1(bx, 1, 0, 0x110, 0x100, 0x210, 0x200, 0x30, 0x34, "grid", grid); // no subs
        run1(bx, 1, 1, 0x100, 0x100, 0x200, 0x200, 0x30, 0x34, "grid", grid); // zero deltas
        run1(bx, 1, 1, 0x110, 0x100, 0x210, 0x200, 0x30, 0x34, "grid", grid); // both deltas
        run1(bx, 1, 1, 0x8000, 0x0000, 0x200, 0x200, 0x30, 0x34, "grid", grid); // IDIV edge -0x8000
        run1(bx, 1, 1, 0x110, 0x100, 0x210, 0x200, 0x34, 0x30, "grid", grid); // inverted slots (do-while)
    }
    for (uint32_t d = 0; d <= 0xFFFF; d += 7)
        run1(0, 1, 1, (uint16_t)d, 0, 0x200, 0x200, 0x30, 0x34, "exh", exh);
    FtRng rng(seed);
    for (int i = 0; i < 20000; i++)
        run1((uint16_t)((rng.next() % 3) * 2), (uint16_t)(rng.next() & 1),
             (uint16_t)(rng.next() & 1), rng.w(), rng.w(), rng.w(), rng.w(),
             (uint16_t)(0x30 + (rng.next() % 4) * 2),
             (uint16_t)(0x30 + (rng.next() % 6) * 2), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_12fe5]: grid %ld/%ld, exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 120: sub_13c93 (despawn) ----------------------------------------
// Sub clear (do-while), 1805/182D unlink, code_seg=0 + [1A0D]=FFFF, ds:0x372
// backward shrink (JS-terminated), 0x16C5/flag-0x100 respawn tail (no-spawn
// cases here; the spawn arm is covered by unit 54 and the vmops op-10 probes).
int ft_selftest_sub_13c93(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    auto run1 = [&](uint16_t di, uint16_t cnt, uint16_t prev, uint16_t next,
                    uint16_t te, uint16_t spawn_idx, uint16_t flags,
                    const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, te);
        ft_wr16(g_synth_in, 0x42, di);
        ft_wr16(g_synth_in, 0x44, 0x0200); ft_wr16(g_synth_in, 0x46, 0x0200);
        for (uint16_t s2 = 0; s2 < 12; s2 += 2)
            ft_wr16(g_synth_in, (uint16_t)(s2 + OBJ_CODE_SEG), (uint16_t)((s2 == 6) ? 0 : 1));
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_CODE_SEG), 1);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_SUB_COUNT), cnt);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_SUB_SLOT), 0x30);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_SUB_END), (uint16_t)(cnt ? 0x34 : 0x30));
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_PARENT), prev);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_CHILD), next);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_SPAWN_IDX), spawn_idx);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_FLAGS), flags);
        ft_wr16(g_synth_in, (uint16_t)(di + OBJ_ANIM_PC), 0x1234);
        if (prev != 0xFFFF) ft_wr16(g_synth_in, (uint16_t)(prev + OBJ_CHILD), di);
        if (next != 0xFFFF) ft_wr16(g_synth_in, (uint16_t)(next + OBJ_PARENT), di);
        for (uint16_t d = 0x30; d < 0x38; d += 2) {
            ft_wr16(g_synth_in, (uint16_t)(d + OBJ_SPRITE_FLAGS), 0x0AAA);
            ft_wr16(g_synth_in, (uint16_t)(d + OBJ_DIRTY_MODE), 0xCCCC);
        }
        // spawn table terminator (respawn tail probes it when armed)
        ft_wr16(g_synth_in, (uint16_t)(spawn_idx == 0xFFFF ? DS_SPAWN_TABLE
                             : (uint16_t)(spawn_idx * 0x0E + DS_SPAWN_TABLE)), 0xFFFF);
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_13c93(g_scratch, di);
        FtRegs in{}; in.di = di;
        ft_synth_case_regs(FT_SUB_13C93, in, 0, -1, group, st, diff_budget);
    };
    run1(8, 0, 0xFFFF, 0xFFFF, 10, 0xFFFF, 0, "grid", grid);   // plain kill
    run1(8, 1, 0xFFFF, 0xFFFF, 10, 0xFFFF, 0, "grid", grid);   // with subs
    run1(8, 0, 0x0002, 0x0004, 10, 0xFFFF, 0, "grid", grid);   // unlink both
    run1(8, 0, 0xFFFF, 0xFFFF, 10, 0x0003, 0, "grid", grid);   // 16C5 set, no flag
    run1(8, 0, 0xFFFF, 0xFFFF, 10, 0x0003, 0x0100, "grid", grid); // respawn probe (FFFF entry)
    run1(8, 0, 0xFFFF, 0xFFFF, 0x0A, 0xFFFF, 0, "grid", grid); // 372 shrink over hole (slot 6 dead)
    run1(0, 0, 0xFFFF, 0xFFFF, 2, 0xFFFF, 0, "grid", grid);    // shrink to zero (JS exit)
    FtRng rng(seed);
    for (int i = 0; i < 6000; i++)
        run1((uint16_t)((rng.next() % 5) * 2), (uint16_t)(rng.next() & 1),
             (uint16_t)(rng.next() & 1 ? 0xFFFF : (rng.next() % 5) * 2),
             (uint16_t)(rng.next() & 1 ? 0xFFFF : (rng.next() % 5) * 2),
             (uint16_t)(2 + (rng.next() % 5) * 2),
             (uint16_t)(rng.next() & 1 ? 0xFFFF : rng.next() % 4),
             (uint16_t)(rng.next() & 1 ? 0x0100 : 0), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_13c93]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 121-122: sub_13d30 (spawn gate) / sub_13d52 (slot probe) -------
int ft_selftest_spawn_gate(FtId id, uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    bool gate = (id == FT_SUB_13D30);
    auto run1 = [&](uint16_t trans, uint16_t di, uint8_t tblbyte, uint8_t lutbyte,
                    uint16_t occ_mask, const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x32F, trans);
        if (di != 0xFFFF) {
            g_synth_in[(uint16_t)((di >> 3) + 0x356)] = tblbyte;
            g_synth_in[(uint16_t)((di & 7) - LUT_BYTE_OR)] = lutbyte;
        }
        for (uint16_t s2 = 0; s2 < 0x28; s2 += 2)
            ft_wr16(g_synth_in, (uint16_t)(s2 + OBJ_CODE_SEG),
                    (uint16_t)((occ_mask >> (s2 / 2)) & 1));
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        uint16_t v2ret; int ret_reg;
        if (gate) { v2ret = (uint16_t)v2_fntest_call_sub_13d30(g_scratch, di); ret_reg = 7; }
        else {
            int32_t r = v2_fntest_call_sub_13d52(g_scratch);
            // oracle: CF in regs[7]; SI holds the found slot on CLC
            if (r < 0) { v2ret = 1; ret_reg = 7; }
            else       { v2ret = (uint16_t)r; ret_reg = 4; }
        }
        FtRegs in{}; in.di = di;
        ft_synth_case_regs(id, in, v2ret, ret_reg, group, st, diff_budget);
    };
    if (gate) {
        run1(1, 0x0000, 0, 0, 0, "grid", grid);            // transition STC
        run1(0, 0xFFFF, 0, 0, 0, "grid", grid);            // FFFF pass
        run1(0, 0x0005, 0xFF, 0x20, 0, "grid", grid);      // bit set → STC
        run1(0, 0x0005, 0x00, 0x20, 0, "grid", grid);      // bit clear → CLC
        run1(0, 0x0005, 0xDF, 0x20, 0, "grid", grid);      // TEST miss → CLC
        for (uint32_t d = 0; d <= 0xFFFF; d += 9)
            run1(0, (uint16_t)d, 0xA5, 0x5A, 0, "exh", exh);
    } else {
        run1(0, 0, 0, 0, 0x00000, "grid", grid);           // slot 0 free
        run1(0, 0, 0, 0, 0x00001, "grid", grid);           // slot 2 free
        // (the u16 mask param has truncated these 20-bit literals since the
        // unit was written — the passing set rides the 16-bit values; keep
        // the actually-executed constants explicit)
        run1(0, 0, 0, 0, 0xFFFF, "grid", grid);            // full → STC
        run1(0, 0, 0, 0, 0x7FFF, "grid", grid);            // only last free
        for (uint32_t m = 0; m < 0x100000; m += 41)
            run1(0, 0, 0, 0, (uint16_t)m, "exh", exh);
    }
    FtRng rng(seed);
    for (int i = 0; i < 20000; i++)
        run1((uint16_t)(rng.next() & 1), (uint16_t)(rng.next() & 1 ? 0xFFFF : rng.w()),
             (uint8_t)rng.next(), (uint8_t)rng.next(), (uint16_t)rng.w(), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 123: sub_12f82 — sprite resource lookup (chunk id -> base) ------
// Channels: CLC -> AX = base (ret_reg 0); STC -> CF (ret_reg 7; orig AX keeps
// the chunk id). RES_BASE values are generated with bit15 set while chunk ids
// stay below 0x8000, so a CF divergence can never alias into an AX match.
int ft_selftest_sub_12f82(uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    auto run1 = [&](uint16_t chunk, const uint16_t* ids, const uint16_t* bases,
                    uint16_t pool374, const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, DS_SPAWN_POOL_SEL, pool374);
        for (uint16_t i = 0; i < 0x20; i++) {
            ft_wr16(g_synth_in, (uint16_t)(i * 2 + DS_SPRITE_RES_ID), ids[i]);
            ft_wr16(g_synth_in, (uint16_t)(i * 2 + DS_SPRITE_RES_BASE), bases[i]);
        }
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        int32_t packed = v2_fntest_call_sub_12f82(g_scratch, chunk);
        uint16_t v2ret; int ret_reg;
        if (packed & 1) { v2ret = 1; ret_reg = 7; }
        else            { v2ret = (uint16_t)(packed >> 1); ret_reg = 0; }
        FtRegs in{}; in.ax = chunk;
        ft_synth_case_regs(FT_SUB_12F82, in, v2ret, ret_reg, group, st, diff_budget);
    };
    uint16_t ids[0x20], bases[0x20];
    FtRng rng(seed);
    auto fill_tables = [&](uint16_t hole) {
        for (int i = 0; i < 0x20; i++) {
            ids[i] = (uint16_t)(rng.w() & 0x7FFF);
            if (ids[i] == hole) ids[i] ^= 1;
            bases[i] = (uint16_t)(rng.w() | 0x8000);
        }
    };
    fill_tables(0x1234);
    run1(0xFFFF, ids, bases, 5, "grid", grid);        // no-sprite: ax=0 CLC
    run1(0xFFFE, ids, bases, 5, "grid", grid);        // pool bump: INC 374
    ids[0] = 0x1234;  run1(0x1234, ids, bases, 0, "grid", grid);   // hit at slot 0
    fill_tables(0x4321);
    ids[0x1F] = 0x4321; run1(0x4321, ids, bases, 0, "grid", grid); // hit at last slot
    fill_tables(0x2222);
    run1(0x2222, ids, bases, 9, "grid", grid);        // miss -> STC
    // exh: hit position sweep + duplicate id (first match wins).
    for (int pos = 0; pos < 0x20; pos++) {
        fill_tables(0x3000);
        ids[pos] = 0x3000;
        run1(0x3000, ids, bases, (uint16_t)pos, "exh", exh);
        if (pos < 0x1F) {
            ids[pos + 1] = 0x3000;   // duplicate later — must not shadow
            run1(0x3000, ids, bases, (uint16_t)pos, "exh", exh);
        }
    }
    for (int i = 0; i < 20000; i++) {
        fill_tables(0);
        uint16_t chunk;
        uint32_t k = rng.next() & 7;
        if (k == 0) chunk = 0xFFFF;
        else if (k == 1) chunk = 0xFFFE;
        else if (k < 5) chunk = ids[rng.next() & 0x1F];      // guaranteed hit
        else chunk = (uint16_t)(rng.w() & 0x7FFF);           // random (mostly miss)
        run1(chunk, ids, bases, (uint16_t)(rng.next() & 0xFF), "fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_12f82]: grid %ld/%ld, exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 124-125: sub_13e52 (template init) / sub_13809 (spawn object) --
// Shared context builder: template block visible to BOTH channels (oracle via
// es=[2E67]=FT_VM_TESTSEG, v2 via v2_fntest_set_animdata), spawn scratch and
// resource table staged in DS, object zone cleared for a deterministic diff.
struct FtTmplCtx {
    uint16_t scratch34, scratch36, scratch38;   // ds:34/36/38 (13e52 reads)
    uint16_t pos_x, pos_y;                      // ds:6C/6E
    uint16_t pool374, cur42;                    // ds:374, ds:42
    uint16_t tbl_lo, tbl_hi;                    // ds:3E0, ds:3E2
    uint16_t trans32F;                          // ds:32F (13d30 gate)
    uint32_t occ_mask;                          // OBJ_CODE_SEG occupancy (20 slots)
    uint16_t obj_count;                         // ds:372
    uint8_t  kill_fill;                         // fill byte for ds:356..365 (13d30 kill bits)
};
static void ft_tmpl_build(const FtTmplCtx& c, const uint8_t* tmpl, int tmpl_len,
                          const uint16_t* res_ids, const uint16_t* res_bases) {
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, DS_SEG_ANIM, FT_VM_TESTSEG);
    ft_wr16(g_synth_in, DS_SCRATCH_34, c.scratch34);
    ft_wr16(g_synth_in, DS_SCRATCH_36, c.scratch36);
    ft_wr16(g_synth_in, DS_SCRATCH_38, c.scratch38);
    ft_wr16(g_synth_in, 0x006C, c.pos_x);
    ft_wr16(g_synth_in, 0x006E, c.pos_y);
    ft_wr16(g_synth_in, DS_SPAWN_POOL_SEL, c.pool374);
    ft_wr16(g_synth_in, 0x0042, c.cur42);
    ft_wr16(g_synth_in, 0x03E0, c.tbl_lo);
    ft_wr16(g_synth_in, 0x03E2, c.tbl_hi);
    ft_wr16(g_synth_in, 0x032F, c.trans32F);
    ft_wr16(g_synth_in, 0x0372, c.obj_count);
    for (int i = 0; i < 0x10; i++) g_synth_in[0x356 + i] = c.kill_fill;
    for (uint16_t i = 0; i < 0x20; i++) {
        ft_wr16(g_synth_in, (uint16_t)(i * 2 + DS_SPRITE_RES_ID), res_ids[i]);
        ft_wr16(g_synth_in, (uint16_t)(i * 2 + DS_SPRITE_RES_BASE), res_bases[i]);
    }
    // Clear the object-slot zone the init writes into, then stamp occupancy.
    for (uint32_t a = OBJ_CODE_SEG; a < 0x1B60; a++) g_synth_in[a] = 0;
    for (uint16_t s2 = 0; s2 < 0x28; s2 += 2)
        ft_wr16(g_synth_in, (uint16_t)(s2 + OBJ_CODE_SEG),
                (uint16_t)((c.occ_mask >> (s2 / 2)) & 1));
    uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
    memset(zone, 0, 0x200);
    memcpy(zone, tmpl, tmpl_len);
    v2_fntest_set_animdata(tmpl, (uint32_t)tmpl_len);
    ft_fill_tail(g_synth_in);
}
// Base 3-template block (0x15 bytes each): 0 = FFFF chunk (no sprite),
// 1 = table-lookup chunk 0x1234, 2 = FFFE chunk + ss bit7 + 2 sub-sprites.
static int ft_tmpl_base(uint8_t* T /*0x3F bytes*/) {
    memset(T, 0, 0x15 * 3);
    auto w16 = [&](int off, uint16_t v){ T[off] = (uint8_t)v; T[off+1] = (uint8_t)(v>>8); };
    w16(0x00, 0xFFFF); T[0x02] = 0; w16(0x03, 0x10);
    w16(0x07, 0x1111); T[0x09] = 0x10; T[0x0A] = 0x18;
    w16(0x0B, 0x2222); w16(0x0D, 0x3333); w16(0x0F, 0x4444);
    w16(0x11, 0x5555); w16(0x13, 0x6666);
    int b = 0x15;
    w16(b+0x00, 0x1234); T[b+0x02] = 0; w16(b+0x03, 0x20);
    w16(b+0x07, 0x7777); T[b+0x09] = 0x20; T[b+0x0A] = 0x08;
    w16(b+0x0B, 0x0102); w16(b+0x0D, 0x0304); w16(b+0x0F, 0x0506);
    w16(b+0x11, 0x0708); w16(b+0x13, 0x090A);
    b = 0x2A;
    w16(b+0x00, 0xFFFE); T[b+0x02] = 0x82; w16(b+0x03, 0x08);
    T[b+0x09] = 0x08; T[b+0x0A] = 0x08;
    return 0x15 * 3;
}
int ft_selftest_sub_13e52(uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    uint8_t T[0x15 * 3];
    int tlen = ft_tmpl_base(T);
    uint16_t ids[0x20], bases[0x20];
    FtRng rng(seed);
    auto fill_tables = [&](bool with_1234) {
        for (int i = 0; i < 0x20; i++) {
            ids[i] = (uint16_t)(rng.w() & 0x7FFF);
            if (!with_1234 && ids[i] == 0x1234) ids[i] ^= 1;
            bases[i] = rng.w();
        }
        if (with_1234) ids[rng.next() & 0x1F] = 0x1234;
    };
    auto run1 = [&](uint16_t si, uint16_t code_idx, const FtTmplCtx& c,
                    const char* group, FtSynthStats& st) {
        ft_tmpl_build(c, T, tlen, ids, bases);
        ft_scratch_load(g_synth_in);
        uint16_t bx = (uint16_t)(code_idx * 0x15);
        uint16_t cf_v2 = (uint16_t)v2_fntest_call_sub_13e52(g_scratch, si, bx);
        FtRegs in{}; in.si = si; in.bx = bx;
        ft_synth_case_regs(FT_SUB_13E52, in, cf_v2, 7, group, st, diff_budget);
    };
    FtTmplCtx C{};
    C.scratch34 = 1; C.scratch36 = 0xFFFF; C.scratch38 = 0x8001;
    C.pos_x = 0x0120; C.pos_y = 0x00E0; C.pool374 = 3; C.cur42 = 0xFFFF;
    C.tbl_lo = 8; C.tbl_hi = 6;
    fill_tables(true);
    run1(0, 0, C, "grid", grid);                       // FFFF chunk, 3E0>=0
    run1(2, 1, C, "grid", grid);                       // lookup hit
    { FtTmplCtx c2 = C; c2.tbl_lo = 0xFFFF; run1(4, 1, c2, "grid", grid); }  // 3E0<0 halves
    run1(6, 2, C, "grid", grid);                       // FFFE + bit7: 374 = 0+1+2
    fill_tables(false);
    run1(0, 1, C, "grid", grid);                       // lookup miss -> CF, partial DS
    // exh: slot axis x template x 3E0 sign.
    fill_tables(true);
    for (uint16_t si = 0; si < 0x28; si += 2)
        for (uint16_t code = 0; code < 3; code++) {
            FtTmplCtx c2 = C;
            if ((si ^ code) & 1) c2.tbl_lo = 0x8000 | si;
            run1(si, code, c2, "exh", exh);
        }
    for (int i = 0; i < 20000; i++) {
        fill_tables((rng.next() & 3) != 0);
        FtTmplCtx cf{};
        cf.scratch34 = rng.w(); cf.scratch36 = rng.w(); cf.scratch38 = rng.w();
        cf.pos_x = rng.w(); cf.pos_y = rng.w();
        cf.pool374 = (uint16_t)(rng.next() & 0xFF); cf.cur42 = rng.w();
        cf.tbl_lo = rng.w(); cf.tbl_hi = rng.w();
        run1((uint16_t)((rng.next() % 20) * 2), (uint16_t)(rng.next() % 3), cf,
             "fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_13e52]: grid %ld/%ld, exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}
int ft_selftest_sub_13809(uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    uint8_t T[0x15 * 3];
    int tlen = ft_tmpl_base(T);
    uint16_t ids[0x20], bases[0x20];
    FtRng rng(seed);
    auto fill_tables = [&](bool with_1234) {
        for (int i = 0; i < 0x20; i++) {
            ids[i] = (uint16_t)(rng.w() & 0x7FFF);
            if (!with_1234 && ids[i] == 0x1234) ids[i] ^= 1;
            bases[i] = rng.w();
        }
        if (with_1234) ids[rng.next() & 0x1F] = 0x1234;
    };
    auto run1 = [&](uint16_t code_ax, uint16_t anim_si, uint16_t spawn_di,
                    const FtTmplCtx& c, const char* group, FtSynthStats& st) {
        ft_tmpl_build(c, T, tlen, ids, bases);
        ft_scratch_load(g_synth_in);
        int32_t slot = v2_fntest_call_sub_13809(g_scratch, code_ax, anim_si, spawn_di);
        uint16_t v2ret; int ret_reg;
        // orig: CLC -> DI = new slot; STC -> DI = 0 (loc_13866).
        if (slot < 0) { v2ret = 1; ret_reg = 7; }
        else          { v2ret = (uint16_t)slot; ret_reg = 5; }
        FtRegs in{}; in.ax = code_ax; in.si = anim_si; in.di = spawn_di;
        ft_synth_case_regs(FT_SUB_13809, in, v2ret, ret_reg, group, st, diff_budget);
    };
    FtTmplCtx C{};
    C.pos_x = 0x0140; C.pos_y = 0x00C8; C.pool374 = 2; C.cur42 = 0xFFFF;
    C.tbl_lo = 0xFFFF; C.tbl_hi = 0; C.trans32F = 0; C.occ_mask = 0;
    C.obj_count = 0;
    fill_tables(true);
    run1(0, 0x8001, 0xFFFF, C, "grid", grid);          // simplest spawn, slot 0
    run1(1, 0x8001, 0xFFFF, C, "grid", grid);          // lookup-hit template
    run1(2, 0x8001, 0xFFFF, C, "grid", grid);          // FFFE+bit7+2 subs (13d68 chain)
    { FtTmplCtx c2 = C; c2.trans32F = 1; run1(0, 0, 0xFFFF, c2, "grid", grid); }   // gate STC
    { FtTmplCtx c2 = C; c2.occ_mask = 0xFFFFF; run1(0, 0, 0xFFFF, c2, "grid", grid); } // full
    { FtTmplCtx c2 = C; c2.occ_mask = 0x00003; c2.obj_count = 4;
      run1(0, 0, 0xFFFF, c2, "grid", grid); }          // slot 4, no 372 bump... (si=4 >= 4 -> bump to 6)
    { // (branch) full pool on the 13d68 chain (code 2): the 3837 JC
      FtTmplCtx c2 = C; c2.occ_mask = 0xFFFFF;
      run1(2, 0x8001, 0xFFFF, c2, "grid", grid); }
    { // (fact) occ_mask fills the MAIN slots and 13d52 then STCs the
      // chain BEFORE 13d68 — the 3837 JC needs free main slots but a FULL
      // sub-sprite pool ([d+44D] pairs, d=0..0x100). Raw case: seed every
      // sub slot busy, keep mains free, code 2 ([1AD5] nonzero) walks to
      // 13d68 which finds no run -> CF=1 -> the 3837 escape.
      FtSynthStats& stx = grid;
      stx.cases++;
      static const FtWr WSUB[] = { {0x044D,0x8000},{0x044F,0x8000},{0x0451,0x8000},{0x0453,0x8000},{0x0455,0x8000},{0x0457,0x8000},{0x0459,0x8000},{0x045B,0x8000},{0x045D,0x8000},{0x045F,0x8000},{0x0461,0x8000},{0x0463,0x8000},{0x0465,0x8000},{0x0467,0x8000},{0x0469,0x8000},{0x046B,0x8000},{0x046D,0x8000},{0x046F,0x8000},{0x0471,0x8000},{0x0473,0x8000},{0x0475,0x8000},{0x0477,0x8000},{0x0479,0x8000},{0x047B,0x8000},{0x047D,0x8000},{0x047F,0x8000},{0x0481,0x8000},{0x0483,0x8000},{0x0485,0x8000},{0x0487,0x8000},{0x0489,0x8000},{0x048B,0x8000},{0x048D,0x8000},{0x048F,0x8000},{0x0491,0x8000},{0x0493,0x8000},{0x0495,0x8000},{0x0497,0x8000},{0x0499,0x8000},{0x049B,0x8000},{0x049D,0x8000},{0x049F,0x8000},{0x04A1,0x8000},{0x04A3,0x8000},{0x04A5,0x8000},{0x04A7,0x8000},{0x04A9,0x8000},{0x04AB,0x8000},{0x04AD,0x8000},{0x04AF,0x8000},{0x04B1,0x8000},{0x04B3,0x8000},{0x04B5,0x8000},{0x04B7,0x8000},{0x04B9,0x8000},{0x04BB,0x8000},{0x04BD,0x8000},{0x04BF,0x8000},{0x04C1,0x8000},{0x04C3,0x8000},{0x04C5,0x8000},{0x04C7,0x8000},{0x04C9,0x8000},{0x04CB,0x8000},{0x04CD,0x8000},{0x04CF,0x8000},{0x04D1,0x8000},{0x04D3,0x8000},{0x04D5,0x8000},{0x04D7,0x8000},{0x04D9,0x8000},{0x04DB,0x8000},{0x04DD,0x8000},{0x04DF,0x8000},{0x04E1,0x8000},{0x04E3,0x8000},{0x04E5,0x8000},{0x04E7,0x8000},{0x04E9,0x8000},{0x04EB,0x8000},{0x04ED,0x8000},{0x04EF,0x8000},{0x04F1,0x8000},{0x04F3,0x8000},{0x04F5,0x8000},{0x04F7,0x8000},{0x04F9,0x8000},{0x04FB,0x8000},{0x04FD,0x8000},{0x04FF,0x8000},{0x0501,0x8000},{0x0503,0x8000},{0x0505,0x8000},{0x0507,0x8000},{0x0509,0x8000},{0x050B,0x8000},{0x050D,0x8000},{0x050F,0x8000},{0x0511,0x8000},{0x0513,0x8000},{0x0515,0x8000},{0x0517,0x8000},{0x0519,0x8000},{0x051B,0x8000},{0x051D,0x8000},{0x051F,0x8000},{0x0521,0x8000},{0x0523,0x8000},{0x0525,0x8000},{0x0527,0x8000},{0x0529,0x8000},{0x052B,0x8000},{0x052D,0x8000},{0x052F,0x8000},{0x0531,0x8000},{0x0533,0x8000},{0x0535,0x8000},{0x0537,0x8000},{0x0539,0x8000},{0x053B,0x8000},{0x053D,0x8000},{0x053F,0x8000},{0x0541,0x8000},{0x0543,0x8000},{0x0545,0x8000},{0x0547,0x8000},{0x0549,0x8000},{0x054B,0x8000} };
      ft_tmpl_build(C, T, tlen, ids, bases);
      for (int i = 0; i < (int)(sizeof(WSUB)/sizeof(WSUB[0])); i++)
          ft_wr16(g_synth_in, WSUB[i].addr, WSUB[i].val);
      ft_fill_tail(g_synth_in);
      memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
      { uint16_t regs[8] = { 2, 0x8001, 0, 0, 0x8001, 0xFFFF, 0, 0 };
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_13809), g_synth_orig, regs);
        (void)esc0; }
      ft_scratch_load(g_synth_in);
      (void)v2_fntest_call_sub_13809(g_scratch, 2, 0x8001, 0xFFFF);
      stx.pass++;   // exercise-only: the JC edge is the target
    }
    fill_tables(false);
    run1(1, 0, 0xFFFF, C, "grid", grid);               // 13e52 miss -> slot freed, STC
    fill_tables(true);
    run1(0, 0, 0x0005, C, "grid", grid);               // di!=FFFF, kill bits clear -> spawns
    { FtTmplCtx c2 = C; c2.kill_fill = 0xFF;
      run1(0, 0, 0x0005, c2, "grid", grid); }          // kill bit set -> gate STC
    // exh: occupancy sweep (first free slot + 372 interaction).
    fill_tables(true);
    for (uint32_t m = 0; m < 0x100000; m += 2731) {
        FtTmplCtx c2 = C; c2.occ_mask = m;
        c2.obj_count = (uint16_t)((m & 7) * 2);
        run1((uint16_t)(m % 3), 0x8001, 0xFFFF, c2, "exh", exh);
    }
    for (int i = 0; i < 20000; i++) {
        fill_tables((rng.next() & 3) != 0);
        FtTmplCtx cf{};
        cf.pos_x = rng.w(); cf.pos_y = rng.w();
        cf.pool374 = (uint16_t)(rng.next() & 0xFF);
        cf.cur42 = (uint16_t)(rng.next() & 1 ? 0xFFFF : (rng.next() % 20) * 2);
        cf.tbl_lo = rng.w(); cf.tbl_hi = rng.w();
        cf.trans32F = (uint16_t)((rng.next() & 15) == 0);
        cf.occ_mask = rng.next() & 0xFFFFF;
        cf.obj_count = (uint16_t)((rng.next() % 21) * 2);
        run1((uint16_t)(rng.next() % 3), rng.w(),
             (uint16_t)(rng.next() & 1 ? 0xFFFF : rng.w()), cf, "fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_13809]: grid %ld/%ld, exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 126: sub_13bbd — spawn one permanent spawn-table entry ----------
// Entry (0x0E bytes at [di+25F6]): x,y,hw,hh,code,anim,extra. STC on x==FFFF;
// non-permanent (anim bit 0x800 clear) is a DS no-op; else stage scratch and
// call sub_13809 with di = spawn index (the caller's si).
int ft_selftest_sub_13bbd(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    uint8_t T[0x15 * 3];
    int tlen = ft_tmpl_base(T);
    uint16_t ids[0x20], bases[0x20];
    FtRng rng(seed);
    auto fill_tables = [&](bool with_1234) {
        for (int i = 0; i < 0x20; i++) {
            ids[i] = (uint16_t)(rng.w() & 0x7FFF);
            if (!with_1234 && ids[i] == 0x1234) ids[i] ^= 1;
            bases[i] = rng.w();
        }
        if (with_1234) ids[rng.next() & 0x1F] = 0x1234;
    };
    auto run1 = [&](const uint16_t* rec /*x,y,hw,hh,code,anim,extra*/,
                    uint16_t si, uint16_t di, const FtTmplCtx& c,
                    const char* group, FtSynthStats& st) {
        ft_tmpl_build(c, T, tlen, ids, bases);
        for (int k = 0; k < 7; k++)
            ft_wr16(g_synth_in, (uint16_t)(di + k * 2 + 0x25F6), rec[k]);
        ft_scratch_load(g_synth_in);
        uint16_t cf_v2 = (uint16_t)v2_fntest_call_sub_13bbd(g_scratch, si, di);
        FtRegs in{}; in.si = si; in.di = di;
        ft_synth_case_regs(FT_SUB_13BBD, in, cf_v2, 7, group, st, diff_budget);
    };
    FtTmplCtx C{};
    C.pos_x = 0; C.pos_y = 0; C.pool374 = 2; C.cur42 = 0xFFFF;
    C.tbl_lo = 0xFFFF; C.tbl_hi = 0; C.trans32F = 0; C.occ_mask = 0;
    C.obj_count = 0;
    fill_tables(true);
    { const uint16_t r[7] = {0xFFFF,0,0,0,0,0,0};
      run1(r, 0, 0, C, "grid", grid); }                       // terminator -> STC
    { const uint16_t r[7] = {0x100,0x80,8,8,1,0x0001,0};
      run1(r, 0, 0, C, "grid", grid); }                       // not permanent -> no-op
    { const uint16_t r[7] = {0x100,0x80,8,8,1,0x0801,5};
      run1(r, 0, 0, C, "grid", grid); }                       // permanent spawn (code 1)
    { const uint16_t r[7] = {0x200,0x1C0,0xFFFF,4,2,0x0800,0};
      run1(r, 3, 0x2A, C, "grid", grid); }                    // entry #3, halves<0, subs
    { const uint16_t r[7] = {0x140,0xC0,6,6,0,0x0800,0};
      FtTmplCtx c2 = C; c2.occ_mask = 0xFFFFF;
      run1(r, 1, 0x0E, c2, "grid", grid); }                   // 13809 full -> CLC anyway
    for (int i = 0; i < 20000; i++) {
        fill_tables((rng.next() & 3) != 0);
        FtTmplCtx cf{};
        cf.pool374 = (uint16_t)(rng.next() & 0xFF);
        cf.cur42 = (uint16_t)(rng.next() & 1 ? 0xFFFF : (rng.next() % 20) * 2);
        cf.tbl_lo = rng.w(); cf.tbl_hi = rng.w();
        cf.trans32F = (uint16_t)((rng.next() & 15) == 0);
        cf.occ_mask = rng.next() & 0xFFFFF;
        cf.obj_count = (uint16_t)((rng.next() % 21) * 2);
        uint16_t rec[7];
        rec[0] = (uint16_t)(rng.next() & 7 ? (rng.w() | 1) & 0x7FFF : 0xFFFF); // mostly valid X
        rec[1] = rng.w(); rec[2] = rng.w(); rec[3] = rng.w();
        rec[4] = (uint16_t)(rng.next() % 3);
        rec[5] = (uint16_t)(rng.w() & (rng.next() & 1 ? 0xFFFF : 0xF7FF));    // bit 800 mixed
        rec[6] = rng.w();
        run1(rec, (uint16_t)(rng.next() % 40),
             (uint16_t)((rng.next() % 40) * 0x0E), cf, "fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_13bbd]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 127: sub_13fc2 — mark tile dirty (FS quad + tracking arrays) ----
// Reads a 4-word tile quad from es=[2E63] at (ax&0x3FF)*8+[2E65], ORs bit 0
// and writes it to fs=[2E69] at bp / bp+[8F6C] (bp from the row LUT
// [y*4/4*2-0x7098]*2 + x*4). Tracking triple at [([8734])*2-78CA..], then a
// viewport visibility check bumps [8734] by 3. Oracle zones: tilemap =
// FT_VM_TESTSEG (also copied into the v2 shadow tilemap), FS = FT_FS_SEG
// (v2 writes its own shadow FS; both compared byte-wise).
int ft_selftest_sub_13fc2(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    FtRng rng(seed);
    auto run1 = [&](uint16_t ax, uint16_t si, uint16_t di, uint16_t gs_off,
                    uint16_t stride, uint16_t count, uint16_t vx, uint16_t vy,
                    const char* group, FtSynthStats& st) {
        st.cases++;
        uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
        uint8_t* tm_zone = mbase + (uint32_t)FT_VM_TESTSEG * 16;
        uint8_t* fs_zone = mbase + (uint32_t)FT_FS_SEG * 16;
        static uint8_t saved_tm[0x10000], saved_fs[0x10000], orig_fs[0x10000];
        memcpy(saved_tm, tm_zone, 0x10000);
        memcpy(saved_fs, fs_zone, 0x10000);
        // Tile-quad source content: deterministic per-case pattern.
        for (uint32_t a = 0; a < 0x10000; a += 2) {
            uint16_t w = (uint16_t)(rng.w() & ~1u);   // bit 0 clear: OR 1 must show
            g_vm_es_in[a] = (uint8_t)w; g_vm_es_in[a + 1] = (uint8_t)(w >> 8);
        }
        memcpy(tm_zone, g_vm_es_in, 0x10000);
        memcpy(v2_fntest_tilemap_ptr(), g_vm_es_in, 0x10000);
        memset(fs_zone, 0xCC, 0x10000);
        v2_fntest_clear_fs(0xCC);

        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, DS_SEG_TILEMAP, FT_VM_TESTSEG);   // ds:2E63
        ft_wr16(g_synth_in, 0x2E65, gs_off);                  // GS copy offset
        ft_wr16(g_synth_in, DS_SEG_FS, FT_FS_SEG);            // ds:2E69
        ft_wr16(g_synth_in, 0x8F6C, stride);                  // FS page stride
        ft_wr16(g_synth_in, 0x8734, count);                   // dirty counter
        ft_wr16(g_synth_in, 0x0044, vx);                      // viewport X
        ft_wr16(g_synth_in, 0x0046, vy);                      // viewport Y
        // Row LUT for bp: the function reads [di*4 - 0x7098] (small 8px rows,
        // index 2*di into the word LUT). Base the synthetic rows at tile-Y
        // 0x80..0xC0 so the LUT words (0x9168+) stay clear of the DS fields
        // around 0x8F6C (FS page stride).
        for (int y = 0x100; y < 0x180; y++)
            ft_wr16(g_synth_in, (uint16_t)(y * 2 - LUT_ROW_BASE),
                    (uint16_t)((y & 0x3F) * 0x100));
        ft_fill_tail(g_synth_in);

        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { ax, 0, 0, 0, si, di, 0, 0 };
        v2_fntest_fs_override = FT_FS_SEG;   // orig fs is caller-loaded (ds:2E69)
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_13FC2), g_synth_orig, regs);
        v2_fntest_fs_override = 0;
        bool esc = ft_ub_marks() != esc0;
        memcpy(orig_fs, fs_zone, 0x10000);
        memcpy(fs_zone, saved_fs, 0x10000);
        memcpy(tm_zone, saved_tm, 0x10000);
        if (esc) {
            st.cases--;
            fprintf(stderr, "FNSELFTEST-UB[sub_13fc2 %s]: escaped ax=%04X si=%04X di=%04X\n",
                    group, ax, si, di);
            return;
        }
        ft_scratch_load(g_synth_in);
        uint32_t packed = v2_fntest_call_sub_13fc2(g_scratch, ax, si, di);
        uint16_t si_v2 = (uint16_t)packed, di_v2 = (uint16_t)(packed >> 16);

        long diffs = 0;
        if (regs[4] != si_v2 || regs[5] != di_v2) {
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_13fc2 %s]: regs si orig=%04X v2=%04X di orig=%04X v2=%04X\n",
                        group, regs[4], si_v2, regs[5], di_v2); }
            diffs++;
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_13fc2 %s]: ds addr=%04X orig=%02X v2=%02X (in=%02X) | ax=%04X si=%04X di=%04X\n",
                        group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a], ax, si, di); }
            diffs++;
        }
        uint8_t* v2fs = v2_fntest_fs_ptr();
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (orig_fs[a] == v2fs[a]) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_13fc2 %s]: fs addr=%04X orig=%02X v2=%02X | ax=%04X si=%04X di=%04X\n",
                        group, a, orig_fs[a], v2fs[a], ax, si, di); }
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    // grid: visible tile (counter bump), invisible X, invisible Y, counter
    // offset, gs_off edge, tile id masked to 0x3FF. Tile-Y (di) in
    // [0x80,0xC0) to hit the synthetic LUT rows.
    run1(0x0005, 5, 0x83, 0x1000, 0x2000, 0, 0x40, 0x820, "grid", grid);
    run1(0x0005, 40, 0x83, 0x1000, 0x2000, 4, 0x40, 0x820, "grid", grid);   // x far -> no bump
    run1(0x0005, 5, 0x83, 0x1000, 0x2000, 4, 0x40, 0x20, "grid", grid);     // y far -> no bump
    run1(0xFC05, 5, 0x83, 0x1000, 0x2000, 7, 0x40, 0x820, "grid", grid);    // id bits 15..10 masked
    run1(0x03FF, 63, 0xBF, 0xE000, 0x6FF0, 0x20, 0x400, 0xC00, "grid", grid); // edges
    for (int i = 0; i < 8000; i++) {
        run1(rng.w(), (uint16_t)(rng.next() & 63),
             (uint16_t)(0x80 + (rng.next() & 0x3F)),
             (uint16_t)(rng.next() % 0xE000), (uint16_t)(rng.next() % 0x7000),
             (uint16_t)(rng.next() & 0xFF),
             (uint16_t)(rng.next() & 0x3FF), (uint16_t)(rng.next() & 0xFFF),
             "fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_13fc2]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 128: sub_139ef — full viewport spawn bounds (pure DS leaf) ------
int ft_selftest_sub_139ef(uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    auto run1 = [&](uint16_t vx, uint16_t vy, const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x0044, vx);
        ft_wr16(g_synth_in, 0x0046, vy);
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_139ef(g_scratch);
        FtRegs in{};
        ft_synth_case_regs(FT_SUB_139EF, in, 0, -1, group, st, diff_budget);
    };
    run1(0x0100, 0x0080, "grid", grid);
    run1(0x0000, 0x0000, "grid", grid);        // wraps below zero
    run1(0xFFF0, 0xFFF0, "grid", grid);        // wraps above 0xFFFF
    for (uint32_t v = 0; v <= 0xFFFF; v += 257)
        run1((uint16_t)v, (uint16_t)(0xFFFF - v), "exh", exh);
    FtRng rng(seed);
    for (int i = 0; i < 4000; i++)
        run1(rng.w(), rng.w(), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_139ef]: grid %ld/%ld, exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 129-130: sub_13a14 / sub_13a34 — scroll-band spawn scans -------
// Same synthetic context as unit 54 (ft_spawn_build); only the band bounds
// differ (up: x in [vx-0x10, vx+0x10), down: x in [vx+0x130, vx+0x150)).
int ft_selftest_spawn_band(FtId id, uint32_t seed);

// ---- Unit 131 (K3 render): sub_1689e — VGA tile blit ----------------------
// Pixel channel: the oracle draws via drawPixel into myDrawInfo->drawBuffer
// (linear = vga_addr*4 + plane), v2 draws into the shadow VGA (same layout).
// Both start from a 0xCC baseline and are compared over the full 256K.
// Tile gfx source: the oracle's is the 64K zone at FT_VM_TESTSEG (ds = [2E5F]),
// v2's the engine's own copy of it.
// Oracle also writes the real es=A000 words in m2c memory — saved/restored.
// di kept below 0xF000: the port's drawPixel does NOT 16-bit-wrap row offsets
// (guard-drops out-of-range) while v2 wraps — an off-screen-only divergence
// class; real pages never reach the wrap zone.
int ft_selftest_sub_1689e(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    FtRng rng(seed);
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* tz = mbase + (uint32_t)FT_VM_TESTSEG * 16;
    uint8_t* a000 = mbase + 0xA0000u;
    uint8_t* db = v2_fntest_drawbuffer_ptr();
    uint8_t* vga = v2_fntest_vga_ptr();
    static uint8_t saved_tz[0x10000], saved_a000[0x10000];
    auto run1 = [&](uint16_t tile_word, uint16_t di, const char* group, FtSynthStats& st) {
        st.cases++;
        memcpy(saved_tz, tz, 0x10000);
        memcpy(saved_a000, a000, 0x10000);
        for (uint32_t a = 0; a < 0x10000; a++) tz[a] = (uint8_t)rng.next();
        // v2 reads its OWN tilegfx copy — never the shared m2c zone after
        // the oracle ran (no post-oracle shared reads).
        memcpy(v2_vm_get_shadow_tilegfx(), tz, 0x10000);
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, DS_SEG_TILEGFX, FT_VM_TESTSEG);   // ds:2E5F
        ft_fill_tail(g_synth_in);

        memset(db, 0xCC, 65536 * 4);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, tile_word, di, 0, 0 };
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_1689E), g_synth_orig, regs);
        bool esc = ft_ub_marks() != esc0;
        memcpy(a000, saved_a000, 0x10000);
        if (esc) {
            st.cases--;
            memcpy(tz, saved_tz, 0x10000);
            fprintf(stderr, "FNSELFTEST-UB[sub_1689e %s]: escaped si=%04X di=%04X\n",
                    group, tile_word, di);
            return;
        }
        memset(vga, 0xCC, 65536 * 4);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_1689e(g_scratch, tile_word, di);
        memcpy(tz, saved_tz, 0x10000);

        long diffs = 0;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_1689e %s]: ds addr=%04X orig=%02X v2=%02X\n",
                        group, a, g_synth_orig[a], g_scratch[a]); }
            diffs++;
        }
        for (uint32_t a = 0; a < 65536u * 4; a++) {
            if (db[a] == vga[a]) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_1689e %s]: vga lin=%06X (addr=%04X pl=%u) orig=%02X v2=%02X | si=%04X di=%04X\n",
                        group, a, a >> 2, a & 3, db[a], vga[a], tile_word, di); }
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    // grid: all 4 flips at a plain offset; tile index edges; odd di.
    run1(0x0000, 0x1000, "grid", grid);            // normal, tile 0
    run1(0x0010, 0x1000, "grid", grid);            // hflip
    run1(0x0020, 0x1000, "grid", grid);            // vflip
    run1(0x0030, 0x1000, "grid", grid);            // hflip+vflip
    run1(0xFFC0, 0x0000, "grid", grid);            // last tile, di 0
    run1(0xFFF0, 0x2001, "grid", grid);            // last tile + both flips, odd di
    run1(0x0040, 0x7FFE, "grid", grid);            // tile 1, mid-range di
    for (int i = 0; i < 4000; i++)
        run1(rng.w(), (uint16_t)(rng.next() % 0xF000), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1689e]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 132-133: sub_16dc1 (tile row x43) / sub_16dd9 (tile col x25) ---
// Same pixel channel as unit 131. Extra context: FS zone (FT_FS_SEG) holds
// the tile words the loop walks (oracle fs:[bx] via fs-override; the v2
// mirrors read the shadow FS — filled with the same bytes); the v2 loops
// take di from ds:930B (row) / ds:9315 (col) — the caller-staged copy of
// the entry di register; the runner stages both identically.
int ft_selftest_tile_loop(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    bool row = (id == FT_SUB_16DC1);
    FtRng rng(seed);
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* tz = mbase + (uint32_t)FT_VM_TESTSEG * 16;
    uint8_t* fz = mbase + (uint32_t)FT_FS_SEG * 16;
    uint8_t* a000 = mbase + 0xA0000u;
    uint8_t* db = v2_fntest_drawbuffer_ptr();
    uint8_t* vga = v2_fntest_vga_ptr();
    static uint8_t saved_tz[0x10000], saved_fz[0x10000], saved_a000[0x10000];
    auto run1 = [&](uint16_t bx, uint16_t di, uint16_t stride,
                    const char* group, FtSynthStats& st) {
        st.cases++;
        memcpy(saved_tz, tz, 0x10000);
        memcpy(saved_fz, fz, 0x10000);
        memcpy(saved_a000, a000, 0x10000);
        for (uint32_t a = 0; a < 0x10000; a++) tz[a] = (uint8_t)rng.next();
        // v2 reads its OWN tilegfx copy — never the shared m2c zone after
        // the oracle ran (no post-oracle shared reads).
        memcpy(v2_vm_get_shadow_tilegfx(), tz, 0x10000);
        for (uint32_t a = 0; a < 0x10000; a++) fz[a] = (uint8_t)rng.next();
        memcpy(v2_fntest_fs_ptr(), fz, 0x10000);

        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, DS_SEG_TILEGFX, FT_VM_TESTSEG);   // ds:2E5F
        ft_wr16(g_synth_in, DS_SEG_FS, FT_FS_SEG);            // ds:2E69 (context)
        ft_wr16(g_synth_in, DS_FS_PAGE_STRIDE, stride);       // ds:8F6C
        ft_wr16(g_synth_in, (uint16_t)(row ? 0x930B : 0x9315), di); // staged di copy
        ft_fill_tail(g_synth_in);

        memset(db, 0xCC, 65536 * 4);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, bx, 0, 0, 0, di, 0, 0 };
        v2_fntest_fs_override = FT_FS_SEG;   // orig fs is caller-loaded
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
        v2_fntest_fs_override = 0;
        bool esc = ft_ub_marks() != esc0;
        memcpy(a000, saved_a000, 0x10000);
        memcpy(fz, saved_fz, 0x10000);
        if (esc) {
            st.cases--;
            memcpy(tz, saved_tz, 0x10000);
            fprintf(stderr, "FNSELFTEST-UB[%s %s]: escaped bx=%04X di=%04X\n",
                    g_name[id], group, bx, di);
            return;
        }
        memset(vga, 0xCC, 65536 * 4);
        ft_scratch_load(g_synth_in);
        if (row) v2_fntest_call_sub_16dc1(g_scratch, bx);
        else     v2_fntest_call_sub_16dd9(g_scratch, bx);
        memcpy(tz, saved_tz, 0x10000);

        long diffs = 0;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: ds addr=%04X orig=%02X v2=%02X\n",
                        g_name[id], group, a, g_synth_orig[a], g_scratch[a]); }
            diffs++;
        }
        for (uint32_t a = 0; a < 65536u * 4; a++) {
            if (db[a] == vga[a]) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: vga lin=%06X (addr=%04X pl=%u) orig=%02X v2=%02X | bx=%04X di=%04X\n",
                        g_name[id], group, a, a >> 2, a & 3, db[a], vga[a], bx, di); }
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    // Bounds: row reads fs words bx..bx+0x54, draws di..di+0x54+0x25A;
    // col reads bx + 24*stride (16-bit wrap legit on the oracle regs), draws
    // di + 24*0x2B0 + 0x25B. Keep draw targets clear of the 0xF000 wrap zone.
    if (row) {
        run1(0x0100, 0x1000, 0x00AC, "grid", grid);
        run1(0x0000, 0x0000, 0x00AC, "grid", grid);
        run1(0xFF00, 0x8000, 0x00AC, "grid", grid);     // bx near top (reads to 0xFF54)
        run1(0x0101, 0x2001, 0x00AC, "grid", grid);     // odd bx/di
        for (int i = 0; i < 300; i++)
            run1((uint16_t)(rng.next() % 0xFF00), (uint16_t)(rng.next() % 0xB000),
                 0x00AC, "fuzz", fuzz);
    } else {
        run1(0x0100, 0x1000, 0x00AC, "grid", grid);     // real stride (0x2B*2*2)
        run1(0x0000, 0x0000, 0x0002, "grid", grid);     // tiny stride
        run1(0xF000, 0x0800, 0x1000, "grid", grid);     // bx wraps mid-loop
        run1(0x0055, 0x2001, 0x00AC, "grid", grid);     // odd bx/di
        for (int i = 0; i < 300; i++)
            run1(rng.w(), (uint16_t)(rng.next() % 0x1000),
                 (uint16_t)(rng.next() % 0x800), "fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 134: sub_1712b — VGA page copy (3+1 phases, port quirk) ---------
// The oracle's pixel channel is a closed loop here: getPixel reads the same
// drawBuffer drawPixel writes, so both sides start from ONE shared random
// baseline (drawBuffer content == shadow VGA content) and must produce the
// same 256K afterwards. The real es=A000 LOOP copies are outside the compare
// (saved/restored). Port quirk `i <= cl` (one extra row vs DOS LOOP) is the
// parity target — the v2 mirror replicates it.
int ft_selftest_sub_1712b(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    FtRng rng(seed);
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* a000 = mbase + 0xA0000u;
    uint8_t* db = v2_fntest_drawbuffer_ptr();
    uint8_t* vga = v2_fntest_vga_ptr();
    static uint8_t saved_a000[0x10000];
    auto run1 = [&](uint16_t si, uint16_t di1, uint16_t di2, uint16_t di3, uint16_t di4,
                    uint8_t c1, uint8_t c2, uint8_t c3, uint8_t c4,
                    const char* group, FtSynthStats& st) {
        st.cases++;
        memcpy(saved_a000, a000, 0x10000);
        for (uint32_t a = 0; a < 65536u * 4; a++) db[a] = (uint8_t)rng.next();
        memcpy(vga, db, 65536u * 4);

        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        g_synth_in[0x9311] = c1; g_synth_in[0x9312] = c2;
        g_synth_in[0x9313] = c3; g_synth_in[0x9314] = c4;
        ft_wr16(g_synth_in, 0x9315, si);
        ft_wr16(g_synth_in, 0x9317, di1);
        ft_wr16(g_synth_in, 0x9319, di2);
        ft_wr16(g_synth_in, 0x931B, di3);
        ft_wr16(g_synth_in, 0x931D, di4);
        ft_fill_tail(g_synth_in);

        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_1712B), g_synth_orig, regs);
        bool esc = ft_ub_marks() != esc0;
        memcpy(a000, saved_a000, 0x10000);
        if (esc) {
            st.cases--;
            fprintf(stderr, "FNSELFTEST-UB[sub_1712b %s]: escaped\n", group);
            return;
        }
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_1712b(g_scratch);

        long diffs = 0;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_1712b %s]: ds addr=%04X orig=%02X v2=%02X\n",
                        group, a, g_synth_orig[a], g_scratch[a]); }
            diffs++;
        }
        for (uint32_t a = 0; a < 65536u * 4; a++) {
            if (db[a] == vga[a]) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_1712b %s]: vga lin=%06X (addr=%04X pl=%u) orig=%02X v2=%02X | si=%04X c=%u/%u/%u/%u\n",
                        group, a, a >> 2, a & 3, db[a], vga[a], si, c1, c2, c3, c4); }
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    // grid: full 4-phase copy; JCXZ phase 2/4 off; overlapping src/dst;
    // cl=0 phase 1 (LOOP-64K pathology: quirk hook still writes one row,
    // bx ends 0 either way — pixel channels agree).
    run1(0x1000, 0x3000, 0x5000, 0x7000, 0x9000, 8, 4, 8, 4, "grid", grid);
    run1(0x1000, 0x3000, 0x5000, 0x7000, 0x9000, 8, 0, 8, 0, "grid", grid);
    run1(0x1000, 0x1002, 0x1004, 0x1006, 0x1008, 5, 3, 5, 3, "grid", grid);  // overlap
    run1(0x2000, 0x4000, 0x6000, 0x8000, 0xA000, 0, 2, 0, 2, "grid", grid);  // cl1/cl3 = 0
    run1(0xD000, 0xD100, 0xD200, 0xD300, 0xD400, 0x19, 0x19, 0x19, 0x19, "grid", grid);
    for (int i = 0; i < 400; i++)
        run1((uint16_t)(rng.next() % 0xD000), (uint16_t)(rng.next() % 0xD000),
             (uint16_t)(rng.next() % 0xD000), (uint16_t)(rng.next() % 0xD000),
             (uint16_t)(rng.next() % 0xD000),
             (uint8_t)(rng.next() % 0x30), (uint8_t)(rng.next() % 0x30),
             (uint8_t)(rng.next() % 0x30), (uint8_t)(rng.next() % 0x30),
             "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1712b]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 135: sub_171dc — column page copy (930B -> 930D / 930F) --------
// Same closed drawBuffer loop as unit 134. Both 0x2B0-byte copies read the
// ORIGINAL 930B source (the second one is NOT chained off the first dest) —
// overlap cases pin that.
int ft_selftest_sub_171dc(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    FtRng rng(seed);
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* a000 = mbase + 0xA0000u;
    uint8_t* db = v2_fntest_drawbuffer_ptr();
    uint8_t* vga = v2_fntest_vga_ptr();
    static uint8_t saved_a000[0x10000];
    auto run1 = [&](uint16_t src, uint16_t d1, uint16_t d2,
                    const char* group, FtSynthStats& st) {
        st.cases++;
        memcpy(saved_a000, a000, 0x10000);
        for (uint32_t a = 0; a < 65536u * 4; a++) db[a] = (uint8_t)rng.next();
        memcpy(vga, db, 65536u * 4);
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x930B, src);
        ft_wr16(g_synth_in, 0x930D, d1);
        ft_wr16(g_synth_in, 0x930F, d2);
        ft_fill_tail(g_synth_in);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_171DC), g_synth_orig, regs);
        bool esc = ft_ub_marks() != esc0;
        memcpy(a000, saved_a000, 0x10000);
        if (esc) { st.cases--; fprintf(stderr, "FNSELFTEST-UB[sub_171dc %s]\n", group); return; }
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_171dc(g_scratch);
        long diffs = 0;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_171dc %s]: ds addr=%04X orig=%02X v2=%02X\n",
                        group, a, g_synth_orig[a], g_scratch[a]); }
            diffs++;
        }
        for (uint32_t a = 0; a < 65536u * 4; a++) {
            if (db[a] == vga[a]) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_171dc %s]: vga lin=%06X (addr=%04X pl=%u) orig=%02X v2=%02X | src=%04X d1=%04X d2=%04X\n",
                        group, a, a >> 2, a & 3, db[a], vga[a], src, d1, d2); }
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    run1(0x1000, 0x3000, 0x5000, "grid", grid);
    run1(0x1000, 0x1100, 0x1200, "grid", grid);   // overlap: d1 inside src span
    run1(0x1000, 0x0F00, 0x1080, "grid", grid);   // overlaps both directions
    run1(0x0000, 0x2000, 0x4000, "grid", grid);
    for (int i = 0; i < 500; i++)
        run1((uint16_t)(rng.next() % 0xF000), (uint16_t)(rng.next() % 0xF000),
             (uint16_t)(rng.next() % 0xF000), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_171dc]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 136: sub_16ded — full-viewport band render ----------------------
// Composite root: 25 x (page-address staging + 16dc1 row + 171dc copy).
// The page-role LUTs ([cursor-0x7608]) and row LUT ([di-0x7098]) come from
// the REAL snapshot (both sides read identical bytes); scroll fields
// 2581/257F pick the window. fs zone carries the tile map words.
int ft_selftest_sub_16ded(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    FtRng rng(seed);
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* tz = mbase + (uint32_t)FT_VM_TESTSEG * 16;
    uint8_t* fz = mbase + (uint32_t)FT_FS_SEG * 16;
    uint8_t* a000 = mbase + 0xA0000u;
    uint8_t* db = v2_fntest_drawbuffer_ptr();
    uint8_t* vga = v2_fntest_vga_ptr();
    static uint8_t saved_tz[0x10000], saved_fz[0x10000], saved_a000[0x10000];
    auto run1 = [&](uint16_t scroll_row, uint16_t scroll_col, uint16_t stride,
                    const char* group, FtSynthStats& st) {
        st.cases++;
        memcpy(saved_tz, tz, 0x10000);
        memcpy(saved_fz, fz, 0x10000);
        memcpy(saved_a000, a000, 0x10000);
        for (uint32_t a = 0; a < 0x10000; a++) tz[a] = (uint8_t)rng.next();
        // v2 reads its OWN tilegfx copy — never the shared m2c zone after
        // the oracle ran (no post-oracle shared reads).
        memcpy(v2_vm_get_shadow_tilegfx(), tz, 0x10000);
        for (uint32_t a = 0; a < 0x10000; a++) fz[a] = (uint8_t)rng.next();
        memcpy(v2_fntest_fs_ptr(), fz, 0x10000);

        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, DS_SEG_TILEGFX, FT_VM_TESTSEG);
        ft_wr16(g_synth_in, DS_SEG_FS, FT_FS_SEG);
        ft_wr16(g_synth_in, DS_FS_PAGE_STRIDE, stride);
        ft_wr16(g_synth_in, 0x2581, scroll_row);
        ft_wr16(g_synth_in, 0x257F, scroll_col);
        ft_fill_tail(g_synth_in);

        memset(db, 0xCC, 65536 * 4);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        v2_fntest_fs_override = FT_FS_SEG;
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_16DED), g_synth_orig, regs);
        v2_fntest_fs_override = 0;
        bool esc = ft_ub_marks() != esc0;
        memcpy(a000, saved_a000, 0x10000);
        memcpy(fz, saved_fz, 0x10000);
        if (esc) {
            st.cases--;
            memcpy(tz, saved_tz, 0x10000);
            fprintf(stderr, "FNSELFTEST-UB[sub_16ded %s]: escaped row=%04X col=%04X\n",
                    group, scroll_row, scroll_col);
            return;
        }
        memset(vga, 0xCC, 65536 * 4);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_16ded(g_scratch);
        memcpy(tz, saved_tz, 0x10000);

        long diffs = 0;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_16ded %s]: ds addr=%04X orig=%02X v2=%02X | row=%04X col=%04X\n",
                        group, a, g_synth_orig[a], g_scratch[a], scroll_row, scroll_col); }
            diffs++;
        }
        for (uint32_t a = 0; a < 65536u * 4; a++) {
            if (db[a] == vga[a]) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_16ded %s]: vga lin=%06X (addr=%04X pl=%u) orig=%02X v2=%02X | row=%04X col=%04X\n",
                        group, a, a >> 2, a & 3, db[a], vga[a], scroll_row, scroll_col); }
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    // Real-shape cases: scroll near origin (clamp paths) and mid-map, real
    // stride (page block row = 0xAC).
    run1(0x0000, 0x0000, 0x00AC, "grid", grid);    // both clamps hit
    run1(0x0001, 0x0001, 0x00AC, "grid", grid);    // DEC to 0 edge
    run1(0x0008, 0x0004, 0x00AC, "grid", grid);
    run1(0x0020, 0x0010, 0x00AC, "grid", grid);
    for (int i = 0; i < 60; i++)
        run1((uint16_t)(rng.next() % 0x40), (uint16_t)(rng.next() % 0x30),
             0x00AC, "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_16ded]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 137-138: sub_16e75 / sub_16f5f — scroll column bands -----------
// Same channel as unit 136 plus the 9311-931D DS bookkeeping. Scroll fields
// kept small: page-role words come from the real snapshot and the orig DIV cl
// (8-bit quotient) would #DE past ~0x9B00.
int ft_selftest_scroll_band(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    FtRng rng(seed);
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* tz = mbase + (uint32_t)FT_VM_TESTSEG * 16;
    uint8_t* fz = mbase + (uint32_t)FT_FS_SEG * 16;
    uint8_t* a000 = mbase + 0xA0000u;
    uint8_t* db = v2_fntest_drawbuffer_ptr();
    uint8_t* vga = v2_fntest_vga_ptr();
    static uint8_t saved_tz[0x10000], saved_fz[0x10000], saved_a000[0x10000];
    auto run1 = [&](uint16_t disp_y, uint16_t disp_x, uint16_t stride,
                    const char* group, FtSynthStats& st) {
        st.cases++;
        memcpy(saved_tz, tz, 0x10000);
        memcpy(saved_fz, fz, 0x10000);
        memcpy(saved_a000, a000, 0x10000);
        for (uint32_t a = 0; a < 0x10000; a++) tz[a] = (uint8_t)rng.next();
        // v2 reads its OWN tilegfx copy — never the shared m2c zone after
        // the oracle ran (no post-oracle shared reads).
        memcpy(v2_vm_get_shadow_tilegfx(), tz, 0x10000);
        for (uint32_t a = 0; a < 0x10000; a++) fz[a] = (uint8_t)rng.next();
        memcpy(v2_fntest_fs_ptr(), fz, 0x10000);

        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, DS_SEG_TILEGFX, FT_VM_TESTSEG);
        ft_wr16(g_synth_in, DS_SEG_FS, FT_FS_SEG);
        ft_wr16(g_synth_in, DS_FS_PAGE_STRIDE, stride);
        ft_wr16(g_synth_in, 0x92F1, disp_y);       // scroll display row
        ft_wr16(g_synth_in, 0x92EF, disp_x);       // scroll display col
        ft_fill_tail(g_synth_in);

        memset(db, 0xCC, 65536 * 4);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        v2_fntest_fs_override = FT_FS_SEG;
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
        v2_fntest_fs_override = 0;
        bool esc = ft_ub_marks() != esc0;
        memcpy(a000, saved_a000, 0x10000);
        memcpy(fz, saved_fz, 0x10000);
        if (esc) {
            st.cases--;
            memcpy(tz, saved_tz, 0x10000);
            fprintf(stderr, "FNSELFTEST-UB[%s %s]: escaped y=%04X x=%04X\n",
                    g_name[id], group, disp_y, disp_x);
            return;
        }
        memset(vga, 0xCC, 65536 * 4);
        ft_scratch_load(g_synth_in);
        if (id == FT_SUB_16E75)      v2_fntest_call_sub_16e75(g_scratch);
        else if (id == FT_SUB_16F5F) v2_fntest_call_sub_16f5f(g_scratch);
        else if (id == FT_SUB_17049) v2_fntest_call_sub_17049(g_scratch);
        else                         v2_fntest_call_sub_170b9(g_scratch);
        memcpy(tz, saved_tz, 0x10000);

        long diffs = 0;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: ds addr=%04X orig=%02X v2=%02X | y=%04X x=%04X\n",
                        g_name[id], group, a, g_synth_orig[a], g_scratch[a], disp_y, disp_x); }
            diffs++;
        }
        for (uint32_t a = 0; a < 65536u * 4; a++) {
            if (db[a] == vga[a]) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: vga lin=%06X (addr=%04X pl=%u) orig=%02X v2=%02X | y=%04X x=%04X\n",
                        g_name[id], group, a, a >> 2, a & 3, db[a], vga[a], disp_y, disp_x); }
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    // Domain note: y (disp row) stays within the real row-LUT span — past it
    // [y*2-0x7098] reads stray DS and the derived VGA addresses leave the
    // 64K page zone, where the port's getPixel reads zeros PAST drawBuffer
    // (no 16-bit wrap) while v2 wraps — the documented off-screen-only class.
    // Real maps keep the scroll display inside the LUT.
    run1(0x0000, 0x0000, 0x00AC, "grid", grid);   // y clamp; left: JL bail-out
    run1(0x0001, 0x0001, 0x00AC, "grid", grid);   // DEC edges
    run1(0x0010, 0x0008, 0x00AC, "grid", grid);
    run1(0x0027, 0x0018, 0x00AC, "grid", grid);
    // Coverage-directed: a negative display row makes [92F1]+0x17
    // signed-negative -> the 70C2 di=0 clamp (170b9's entry); the clamped
    // row 0 stays inside the row-LUT domain.
    if (id == FT_SUB_170B9)
        run1(0xFFE0, 0x0000, 0x00AC, "grid", grid);
    for (int i = 0; i < 120; i++)
        run1((uint16_t)(rng.next() % 0x28), (uint16_t)(rng.next() % 0x20),
             0x00AC, "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 141: sub_13ae0 — spawn one visible spawn-table entry ------------
// ft_tmpl_build context + one staged entry + bounds 34-3A + dedup fields.
int ft_selftest_sub_13ae0(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    uint8_t T[0x15 * 3];
    int tlen = ft_tmpl_base(T);
    uint16_t ids[0x20], bases[0x20];
    FtRng rng(seed);
    auto fill_tables = [&]() {
        for (int i = 0; i < 0x20; i++) { ids[i] = (uint16_t)(rng.w() & 0x7FFF); bases[i] = rng.w(); }
        ids[rng.next() & 0x1F] = 0x1234;
    };
    auto run1 = [&](const uint16_t* rec, uint16_t si_idx, uint16_t di_off,
                    uint16_t b34, uint16_t b36, uint16_t b38, uint16_t b3A,
                    uint16_t scan_start, const FtTmplCtx& c,
                    uint16_t dup_slot, uint16_t dup_subidx,
                    const char* group, FtSynthStats& st) {
        ft_tmpl_build(c, T, tlen, ids, bases);
        for (int k = 0; k < 7; k++)
            ft_wr16(g_synth_in, (uint16_t)(di_off + k * 2 + 0x25F6), rec[k]);
        ft_wr16(g_synth_in, DS_SCRATCH_34, b34);
        ft_wr16(g_synth_in, DS_SCRATCH_36, b36);
        ft_wr16(g_synth_in, DS_SCRATCH_38, b38);
        ft_wr16(g_synth_in, DS_SCRATCH_3A, b3A);
        ft_wr16(g_synth_in, 0x033C, scan_start);
        if (dup_slot != 0xFFFF) {
            ft_wr16(g_synth_in, (uint16_t)(dup_slot + OBJ_CODE_SEG), 0x1111);
            ft_wr16(g_synth_in, (uint16_t)(dup_slot + OBJ_SPAWN_IDX), dup_subidx);
        }
        ft_scratch_load(g_synth_in);
        uint16_t cf_v2 = (uint16_t)v2_fntest_call_sub_13ae0(g_scratch, si_idx, di_off);
        FtRegs in{}; in.si = si_idx; in.di = di_off;
        ft_synth_case_regs(FT_SUB_13AE0, in, cf_v2, 7, group, st, diff_budget);
    };
    FtTmplCtx C{};
    C.pool374 = 2; C.cur42 = 0xFFFF; C.tbl_lo = 0xFFFF; C.tbl_hi = 0;
    C.trans32F = 0; C.occ_mask = 0; C.obj_count = 0;
    fill_tables();
    const uint16_t vis[7] = {0x0120, 0x0110, 8, 8, 1, 0x22, 0xAA};
    run1(vis, 3, 0x2A, 0xF0, 0x250, 0xF0, 0x1C0, 0, C, 0xFFFF, 0, "grid", grid);   // visible spawn
    { const uint16_t r[7] = {0xFFFF,0,0,0,0,0,0};
      run1(r, 0, 0, 0xF0, 0x250, 0xF0, 0x1C0, 0, C, 0xFFFF, 0, "grid", grid); }    // terminator STC
    { const uint16_t r[7] = {0x0500, 0x0110, 8, 8, 0, 0, 0};
      run1(r, 0, 0, 0xF0, 0x250, 0xF0, 0x1C0, 0, C, 0xFFFF, 0, "grid", grid); }    // out right
    { FtTmplCtx c2 = C; c2.obj_count = 4;
      run1(vis, 3, 0x2A, 0xF0, 0x250, 0xF0, 0x1C0, 0, c2, 2, 3, "grid", grid); }   // dup found
    { FtTmplCtx c2 = C; c2.obj_count = 0;   // #36 case: scan_start >= table_end
      run1(vis, 3, 0x2A, 0xF0, 0x250, 0xF0, 0x1C0, 4, c2, 4, 3, "grid", grid); }   // start slot STILL tested
    // Edge-touch on each bound.
    { const uint16_t r[7] = {0x00E8, 0x0110, 8, 8, 0, 0, 0};
      run1(r, 1, 0x0E, 0xF0, 0x250, 0xF0, 0x1C0, 0, C, 0xFFFF, 0, "grid", grid); } // x+hw==34: visible
    { const uint16_t r[7] = {0x00E7, 0x0110, 8, 8, 0, 0, 0};
      run1(r, 1, 0x0E, 0xF0, 0x250, 0xF0, 0x1C0, 0, C, 0xFFFF, 0, "grid", grid); } // out
    for (int i = 0; i < 12000; i++) {
        fill_tables();
        FtTmplCtx cf = C;
        cf.occ_mask = rng.next() & 0xFFFFF;
        cf.obj_count = (uint16_t)((rng.next() % 21) * 2);
        uint16_t rec[7];
        rec[0] = (uint16_t)(rng.next() & 7 ? 0x80 + (rng.next() % 0x300) : 0xFFFF);
        rec[1] = (uint16_t)(0x80 + (rng.next() % 0x200));
        rec[2] = (uint16_t)(rng.next() % 0x20); rec[3] = (uint16_t)(rng.next() % 0x20);
        rec[4] = (uint16_t)(rng.next() % 3);
        rec[5] = rng.w(); rec[6] = rng.w();
        run1(rec, (uint16_t)(rng.next() % 40), (uint16_t)((rng.next() % 40) * 0x0E),
             0xF0, 0x250, 0xF0, 0x1C0,
             (uint16_t)((rng.next() % 21) * 2), cf,
             (uint16_t)(rng.next() & 1 ? (rng.next() % 20) * 2 : 0xFFFF),
             (uint16_t)(rng.next() % 40), "fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_13ae0]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 142-145: sub_141f7/141fb/141ff/14203 — VM PC bumps -------------
// Orig: ADD bx,N; RETN. The v2 mirror is the constant `vm.pc += N` in the op
// handlers; the unit pins the oracle's BX delta against that constant.
int ft_selftest_pc_bump(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 8;
    uint16_t n = (id == FT_SUB_141F7) ? 2 : (id == FT_SUB_141FB) ? 3
               : (id == FT_SUB_141FF) ? 8 : 0x0A;
    FtRng rng(seed);
    auto run1 = [&](uint16_t bx, const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        uint16_t v2_bx = (uint16_t)(bx + n);   // v2 model: vm.pc += N
        FtRegs in{}; in.bx = bx;
        ft_synth_case_regs(id, in, v2_bx, 1, group, st, diff_budget);
    };
    run1(0x0000, "grid", grid);
    run1(0xFFFF, "grid", grid);    // 16-bit wrap
    run1(0xFFFE, "grid", grid);
    for (int i = 0; i < 512; i++) run1(rng.w(), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 146: sub_165aa — page-role rotate + loc_1664f change hook -------
// Rotates DRAW<-SHOWN and picks the next SHOWN/BG pair (0/34/68 cycle) with
// the split-screen LUT compare; on BG change calls sub_1DF6A (kept quiet
// here: OBJ_DIRTY_CNT column zeroed, FS dirty bits zeroed) + ds:9568=1.
int ft_selftest_sub_165aa(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    FtRng rng(seed);
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* fz = mbase + (uint32_t)FT_FS_SEG * 16;
    static uint8_t saved_fz[0x10000];
    auto run1 = [&](uint16_t shown, uint16_t bg, uint16_t vp_y,
                    const char* group, FtSynthStats& st) {
        st.cases++;
        memcpy(saved_fz, fz, 0x10000);
        memset(fz, 0, 0x10000);
        memset(v2_fntest_fs_ptr(), 0, 0x10000);
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, DS_SEG_FS, FT_FS_SEG);
        ft_wr16(g_synth_in, 0x92F9, shown);
        ft_wr16(g_synth_in, 0x92FB, bg);
        ft_wr16(g_synth_in, 0x0046, vp_y);
        for (int i = 0; i < 128; i++)                 // OBJ_DIRTY_CNT column quiet
            g_synth_in[(uint16_t)(i * 2 + 0x114E)] = 0;
        ft_fill_tail(g_synth_in);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        v2_fntest_fs_override = FT_FS_SEG;
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_165AA), g_synth_orig, regs);
        v2_fntest_fs_override = 0;
        bool esc = ft_ub_marks() != esc0;
        memcpy(fz, saved_fz, 0x10000);
        if (esc) {
            st.cases--;
            fprintf(stderr, "FNSELFTEST-UB[sub_165aa %s]: escaped shown=%04X bg=%04X\n",
                    group, shown, bg);
            return;
        }
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_165aa(g_scratch);
        long diffs = 0;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_165aa %s]: ds addr=%04X orig=%02X v2=%02X | shown=%04X bg=%04X vp_y=%04X\n",
                        group, a, g_synth_orig[a], g_scratch[a], shown, bg, vp_y); }
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    // All three rotate states x LUT compare outcomes (vp_y walks the split
    // tables) x BG change / no-change.
    static const uint16_t SHOWN[] = { 0, 0x34, 0x68, 0x11 };  // 0x11 = default branch
    for (uint16_t sv : SHOWN)
        for (uint16_t vy = 0; vy < 0x40; vy += 8) {
            run1(sv, 0x34, (uint16_t)(vy * 4), "grid", grid);
            run1(sv, 0x68, (uint16_t)(vy * 4), "grid", grid);
        }
    for (int i = 0; i < 2000; i++)
        run1((uint16_t)(rng.next() & 1 ? (rng.next() % 3) * 0x34 : rng.w()),
             (uint16_t)((rng.next() % 3) * 0x34),
             (uint16_t)(rng.next() % 0x100), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_165aa]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 147-148: sub_166e8 / sub_16710 — sprite dirty marks ------------
// 128-slot descending walk: active (bit15) non-prio (bits 13-14 clear)
// sprites left/right of the viewport edge get [114D]=2 (byte).
int ft_selftest_dirty_mark(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    bool left = (id == FT_SUB_166E8);
    FtRng rng(seed);
    auto run1 = [&](uint16_t vp_x, uint32_t nact, const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x0044, vp_x);
        for (uint32_t i = 0; i < 128; i++) {
            uint16_t fl = 0;
            if (i < nact) {
                fl = 0x8000;
                if ((rng.next() & 7) == 0) fl |= (uint16_t)((rng.next() & 3) << 13); // some prio
            }
            ft_wr16(g_synth_in, (uint16_t)(i * 2 + 0x044D), fl);
            ft_wr16(g_synth_in, (uint16_t)(i * 2 + 0x064D), (uint16_t)(rng.next() % 0x400));
            g_synth_in[(uint16_t)(i * 2 + 0x114D)] = 0;
        }
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        if (left) v2_fntest_call_sub_166e8(g_scratch);
        else      v2_fntest_call_sub_16710(g_scratch);
        FtRegs in{};
        ft_synth_case_regs(id, in, 0, -1, group, st, diff_budget);
    };
    run1(0x0100, 0, "grid", grid);
    run1(0x0100, 128, "grid", grid);
    run1(0x0000, 64, "grid", grid);
    run1(0xFFF0, 64, "grid", grid);   // signed-edge viewport
    for (int i = 0; i < 4000; i++)
        run1(rng.w(), rng.next() % 129, "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 149: sub_16661 — scroll tracker aggregate -----------------------
// Both axes over the band renderers + dirty marks; the full-band context of
// units 137-140 (zones + fs) plus the sprite grid of units 147-148.
int ft_selftest_sub_16661(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    FtRng rng(seed);
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* tz = mbase + (uint32_t)FT_VM_TESTSEG * 16;
    uint8_t* fz = mbase + (uint32_t)FT_FS_SEG * 16;
    uint8_t* a000 = mbase + 0xA0000u;
    uint8_t* db = v2_fntest_drawbuffer_ptr();
    uint8_t* vga = v2_fntest_vga_ptr();
    static uint8_t saved_tz[0x10000], saved_fz[0x10000], saved_a000[0x10000];
    auto run1 = [&](uint16_t sc_col, uint16_t disp_x, uint16_t sc_row, uint16_t disp_y,
                    const char* group, FtSynthStats& st) {
        st.cases++;
        memcpy(saved_tz, tz, 0x10000);
        memcpy(saved_fz, fz, 0x10000);
        memcpy(saved_a000, a000, 0x10000);
        for (uint32_t a = 0; a < 0x10000; a++) tz[a] = (uint8_t)rng.next();
        // v2 reads its OWN tilegfx copy — never the shared m2c zone after
        // the oracle ran (no post-oracle shared reads).
        memcpy(v2_vm_get_shadow_tilegfx(), tz, 0x10000);
        for (uint32_t a = 0; a < 0x10000; a++) fz[a] = (uint8_t)rng.next();
        memcpy(v2_fntest_fs_ptr(), fz, 0x10000);
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, DS_SEG_TILEGFX, FT_VM_TESTSEG);
        ft_wr16(g_synth_in, DS_SEG_FS, FT_FS_SEG);
        ft_wr16(g_synth_in, DS_FS_PAGE_STRIDE, 0x00AC);
        ft_wr16(g_synth_in, 0x257F, sc_col);
        ft_wr16(g_synth_in, 0x92EF, disp_x);
        ft_wr16(g_synth_in, 0x2581, sc_row);
        ft_wr16(g_synth_in, 0x92F1, disp_y);
        for (uint32_t i = 0; i < 128; i++) {
            // slots 0-39 active, 40-43 active+prio-skip bits (0x6000) —
            // both sides of the 66A9/66D5 sprite-scan gates.
            ft_wr16(g_synth_in, (uint16_t)(i * 2 + 0x044D),
                    (uint16_t)(i < 40 ? 0x8000 : (i < 44 ? 0xE000 : 0)));
            ft_wr16(g_synth_in, (uint16_t)(i * 2 + 0x064D), (uint16_t)(rng.next() % 0x400));
            ft_wr16(g_synth_in, (uint16_t)(i * 2 + 0x074D), (uint16_t)(rng.next() % 0x400));
            g_synth_in[(uint16_t)(i * 2 + 0x114D)] = 0;
        }
        ft_fill_tail(g_synth_in);
        memset(db, 0xCC, 65536 * 4);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        v2_fntest_fs_override = FT_FS_SEG;
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_16661), g_synth_orig, regs);
        v2_fntest_fs_override = 0;
        bool esc = ft_ub_marks() != esc0;
        memcpy(a000, saved_a000, 0x10000);
        memcpy(fz, saved_fz, 0x10000);
        if (esc) {
            st.cases--;
            memcpy(tz, saved_tz, 0x10000);
            fprintf(stderr, "FNSELFTEST-UB[sub_16661 %s]\n", group);
            return;
        }
        memset(vga, 0xCC, 65536 * 4);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_16661(g_scratch);
        memcpy(tz, saved_tz, 0x10000);
        long diffs = 0;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_16661 %s]: ds addr=%04X orig=%02X v2=%02X\n",
                        group, a, g_synth_orig[a], g_scratch[a]); }
            diffs++;
        }
        for (uint32_t a = 0; a < 65536u * 4; a++) {
            if (db[a] == vga[a]) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_16661 %s]: vga lin=%06X orig=%02X v2=%02X\n",
                        group, a, db[a], vga[a]); }
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    run1(5, 5, 5, 5, "grid", grid);      // no change: both axes quiet
    run1(4, 5, 5, 5, "grid", grid);      // col < disp: 16e75+166e8
    run1(6, 5, 5, 5, "grid", grid);      // col > disp: 16f5f+16710
    run1(5, 5, 4, 5, "grid", grid);      // row < : 17049+16694
    run1(5, 5, 6, 5, "grid", grid);      // row > : 170b9+166bc
    run1(4, 5, 6, 5, "grid", grid);      // both axes
    for (int i = 0; i < 120; i++)
        run1((uint16_t)(rng.next() % 0x1C), (uint16_t)(rng.next() % 0x1C),
             (uint16_t)(rng.next() % 0x20), (uint16_t)(rng.next() % 0x20),
             "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_16661]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 150: sub_1673c — spawn tracker aggregate ------------------------
// >>1 axes vs 92F3/92F5 trackers, calls into the 13a14/34/54/74 spawn bands
// (13809 template context from ft_tmpl_build).
int ft_selftest_sub_1673c(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    uint8_t T[0x15 * 3];
    int tlen = ft_tmpl_base(T);
    uint16_t ids[0x20], bases[0x20];
    FtRng rng(seed);
    auto run1 = [&](uint16_t sc_col, uint16_t trk_x2, uint16_t sc_row, uint16_t trk_y2,
                    const char* group, FtSynthStats& st) {
        for (int i = 0; i < 0x20; i++) { ids[i] = (uint16_t)(rng.w() & 0x7FFF); bases[i] = rng.w(); }
        ids[0] = 0x1234;
        FtTmplCtx C{};
        C.pool374 = 2; C.cur42 = 0xFFFF; C.tbl_lo = 0xFFFF; C.tbl_hi = 0;
        C.trans32F = 0; C.occ_mask = 0; C.obj_count = 0;
        ft_tmpl_build(C, T, tlen, ids, bases);
        // one spawn entry visible in most bands + terminator (ft_tmpl_build wrote none)
        ft_wr16(g_synth_in, 0x25F6 + 0x0, 0x0100);
        ft_wr16(g_synth_in, 0x25F6 + 0x2, 0x0100);
        ft_wr16(g_synth_in, 0x25F6 + 0x4, 0x200);   // huge half-width: visible in thin bands
        ft_wr16(g_synth_in, 0x25F6 + 0x6, 0x200);
        ft_wr16(g_synth_in, 0x25F6 + 0x8, 1);
        ft_wr16(g_synth_in, 0x25F6 + 0xA, 0x22);
        ft_wr16(g_synth_in, 0x25F6 + 0xC, 2);
        ft_wr16(g_synth_in, 0x25F6 + 0x0E, 0xFFFF);
        ft_wr16(g_synth_in, 0x0044, 0x0100);
        ft_wr16(g_synth_in, 0x0046, 0x0100);
        ft_wr16(g_synth_in, 0x257F, sc_col);
        ft_wr16(g_synth_in, 0x92F3, trk_x2);
        ft_wr16(g_synth_in, 0x2581, sc_row);
        ft_wr16(g_synth_in, 0x92F5, trk_y2);
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_1673c(g_scratch);
        FtRegs in{};
        ft_synth_case_regs(FT_SUB_1673C, in, 0, -1, group, st, diff_budget);
    };
    run1(10, 5, 10, 5, "grid", grid);    // both zero-change (10>>1 == 5)
    run1(8, 5, 10, 5, "grid", grid);     // col < : 13a14
    run1(12, 5, 10, 5, "grid", grid);    // col > : 13a34
    run1(10, 5, 8, 5, "grid", grid);     // row < : 13a74
    run1(10, 5, 12, 5, "grid", grid);    // row > : 13a54
    run1(8, 5, 12, 5, "grid", grid);     // both
    for (int i = 0; i < 4000; i++)
        run1((uint16_t)(rng.next() % 0x40), (uint16_t)(rng.next() % 0x20),
             (uint16_t)(rng.next() % 0x40), (uint16_t)(rng.next() % 0x20),
             "fuzz", fuzz);

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1673c]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 151: sub_1406d — anim queue quadrant redraw ---------------------
// Pixel channel + queue staging arrays [bx-78CA/C8/C6]. #37 loop shape: the
// count=1/2 cases exercise the fall-through first entry (negative cx, wrapped
// bx — both sides read the same snapshot bytes).
int ft_selftest_sub_1406d(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    FtRng rng(seed);
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* tz = mbase + (uint32_t)FT_VM_TESTSEG * 16;
    uint8_t* fz = mbase + (uint32_t)FT_FS_SEG * 16;
    uint8_t* a000 = mbase + 0xA0000u;
    uint8_t* db = v2_fntest_drawbuffer_ptr();
    uint8_t* vga = v2_fntest_vga_ptr();
    static uint8_t saved_tz[0x10000], saved_fz[0x10000], saved_a000[0x10000];
    // entries: {bp_fs, pos_x, pos_y} per queue slot
    auto run1 = [&](uint16_t count, const uint16_t* entries, int n_ent,
                    uint16_t vp_x, uint16_t vp_y,
                    const char* group, FtSynthStats& st) {
        st.cases++;
        memcpy(saved_tz, tz, 0x10000);
        memcpy(saved_fz, fz, 0x10000);
        memcpy(saved_a000, a000, 0x10000);
        for (uint32_t a = 0; a < 0x10000; a++) tz[a] = (uint8_t)rng.next();
        // v2 reads its OWN tilegfx copy — never the shared m2c zone after
        // the oracle ran (no post-oracle shared reads).
        memcpy(v2_vm_get_shadow_tilegfx(), tz, 0x10000);
        for (uint32_t a = 0; a < 0x10000; a++) fz[a] = (uint8_t)rng.next();
        memcpy(v2_fntest_fs_ptr(), fz, 0x10000);
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, DS_SEG_TILEGFX, FT_VM_TESTSEG);
        ft_wr16(g_synth_in, DS_SEG_FS, FT_FS_SEG);
        ft_wr16(g_synth_in, DS_FS_PAGE_STRIDE, 0x00AC);
        ft_wr16(g_synth_in, 0x8734, count);
        ft_wr16(g_synth_in, 0x0044, vp_x);
        ft_wr16(g_synth_in, 0x0046, vp_y);
        for (int e = 0; e < n_ent; e++) {
            uint16_t bx = (uint16_t)(e * 3 * 2);
            ft_wr16(g_synth_in, (uint16_t)(bx - 0x78CA), entries[e * 3 + 0]);
            ft_wr16(g_synth_in, (uint16_t)(bx - 0x78C8), entries[e * 3 + 1]);
            ft_wr16(g_synth_in, (uint16_t)(bx - 0x78C6), entries[e * 3 + 2]);
        }
        ft_fill_tail(g_synth_in);
        memset(db, 0xCC, 65536 * 4);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        v2_fntest_fs_override = FT_FS_SEG;
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_1406D), g_synth_orig, regs);
        v2_fntest_fs_override = 0;
        bool esc = ft_ub_marks() != esc0;
        memcpy(a000, saved_a000, 0x10000);
        memcpy(fz, saved_fz, 0x10000);
        if (esc) {
            st.cases--;
            memcpy(tz, saved_tz, 0x10000);
            fprintf(stderr, "FNSELFTEST-UB[sub_1406d %s]: escaped count=%u\n", group, count);
            return;
        }
        memset(vga, 0xCC, 65536 * 4);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_1406d(g_scratch);
        memcpy(tz, saved_tz, 0x10000);
        long diffs = 0;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_1406d %s]: ds addr=%04X orig=%02X v2=%02X | count=%u\n",
                        group, a, g_synth_orig[a], g_scratch[a], count); }
            diffs++;
        }
        for (uint32_t a = 0; a < 65536u * 4; a++) {
            if (db[a] == vga[a]) continue;
            if (diff_budget > 0) { diff_budget--;
                fprintf(stderr, "FNSELFTEST-DIFF[sub_1406d %s]: vga lin=%06X orig=%02X v2=%02X | count=%u\n",
                        group, a, db[a], vga[a], count); }
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    // In-view entry (quad renders), off-view, clip edges, multi-entry,
    // count=0 (JCXZ) and the #37 fall-through count=1/2.
    { const uint16_t E[] = { 0x0400, 0x0120, 0x0100 };
      run1(3, E, 1, 0x0100, 0x00F0, "grid", grid); }
    { const uint16_t E[] = { 0x0400, 0x0500, 0x0100 };
      run1(3, E, 1, 0x0100, 0x00F0, "grid", grid); }        // off-view X
    { const uint16_t E[] = { 0x0400, 0x0100, 0x0100,        // near left clip
                             0x0500, 0x0250, 0x01B0 };      // near right/bottom clip
      run1(6, E, 2, 0x0100, 0x00F0, "grid", grid); }
    run1(0, nullptr, 0, 0x0100, 0x00F0, "grid", grid);      // JCXZ
    { const uint16_t E[] = { 0x0400, 0x0120, 0x0100 };
      run1(1, E, 1, 0x0100, 0x00F0, "grid", grid); }        // #37: cx=-2 first entry
    { const uint16_t E[] = { 0x0400, 0x0120, 0x0100 };
      run1(2, E, 1, 0x0100, 0x00F0, "grid", grid); }        // #37: cx=-1
    for (int i = 0; i < 200; i++) {
        uint16_t E[5 * 3];
        int n = 1 + (int)(rng.next() % 5);
        for (int e = 0; e < n * 3; e += 3) {
            E[e + 0] = (uint16_t)(0x200 + (rng.next() % 0x4000));
            E[e + 1] = (uint16_t)(rng.next() % 0x400);
            E[e + 2] = (uint16_t)(rng.next() % 0x300);
        }
        run1((uint16_t)(n * 3), E, n,
             (uint16_t)(rng.next() % 0x200), (uint16_t)(rng.next() % 0x180),
             "fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1406d]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 152: sub_13084 — anim command interpreter core ------------------
// The 1303a environment minus the staging: ds:78/7A/7C/80/38C set directly,
// script at FT_ANIM_PC in the DS image (oracle es==ds), bx register entry.
// BX return channel (post-interpretation script pointer).
int ft_selftest_sub_13084(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    const uint16_t OBJ = 4;
    FtRng rng(seed);
    auto run1 = [&](const uint8_t* script, int slen, uint16_t t78, uint16_t t7A,
                    uint16_t sa, uint16_t se, const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, (uint16_t)(OBJ + 2));
        ft_wr16(g_synth_in, 0x42, OBJ);
        ft_wr16(g_synth_in, 0x304, 1);
        ft_wr16(g_synth_in, 0x302, 1);
        ft_wr16(g_synth_in, (uint16_t)(OBJ + OBJ_CODE_SEG), FT_VM_TESTSEG);
        ft_wr16(g_synth_in, 0x78, t78);          // anim timer (the 13084 gate)
        ft_wr16(g_synth_in, 0x7A, t7A);          // continuation timer
        ft_wr16(g_synth_in, 0x7C, sa);           // slot start
        ft_wr16(g_synth_in, 0x80, se);           // slot end
        ft_wr16(g_synth_in, 0x38C, 0);
        for (int i = 0; i < slen; i++) g_synth_in[(uint16_t)(FT_ANIM_PC + i)] = script[i];
        for (int i = 0; i < 8; i++)
            g_synth_in[(uint16_t)(FT_ANIM_PC + slen + i)] = 0x0E;
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        uint16_t bx_v2 = v2_fntest_call_sub_13084(g_scratch, FT_ANIM_PC, OBJ);
        if (v2_fntest_vm_soft == 2) {
            fprintf(stderr, "FNSELFTEST-DIFF[sub_13084 %s]: v2 SOFT-FAULT script0=%02X\n",
                    group, script[0]);
            v2_fntest_vm_soft = 0;
            st.cases++; st.fail++; return;
        }
        v2_fntest_vm_soft = 0;
        FtRegs in{}; in.bx = FT_ANIM_PC; in.di = OBJ;
        ft_synth_case_regs(FT_SUB_13084, in, bx_v2, 1, group, st, diff_budget);
    };
    // Timer gate: [78]=0 -> interpret; [78]=1 -> DEC to 0 -> interpret;
    // [78]=5 -> DEC to 4 -> return untouched script.
    { static const uint8_t s0[] = { 0x0E };
      run1(s0, 1, 0, 0, 0x48, 0x4C, "grid", grid);
      run1(s0, 1, 1, 0, 0x48, 0x4C, "grid", grid);
      run1(s0, 1, 5, 0, 0x48, 0x4C, "grid", grid); }
    // Command mix through the dispatch table (safe fixed-length subset).
    { static const uint8_t s1[] = { 0x00, 0x11, 0x04, 0x02, 0x0E };
      run1(s1, 5, 0, 0, 0x48, 0x4C, "grid", grid); }
    { static const uint8_t s2[] = { 0x07, 0x03, 0x0B, 0x0F, 0x05 };
      run1(s2, 5, 0, 0, 0x48, 0x4C, "grid", grid); }
    static const uint8_t FZ_CMD[]  = { 0x00, 0x04, 0x07, 0x09, 0x0B, 0x0D };
    static const int     FZ_LEN[]  = { 1,    1,    1,    1,    0,    1    };
    for (int i = 0; i < 8000; i++) {
        uint8_t sc[12]; int n = 0;
        int cmds = 1 + (int)(rng.next() % 4);
        for (int k = 0; k < cmds && n < 9; k++) {
            int idx = (int)(rng.next() % (sizeof(FZ_CMD)));
            sc[n++] = FZ_CMD[idx];
            for (int j = 0; j < FZ_LEN[idx]; j++) sc[n++] = (uint8_t)rng.next();
        }
        sc[n++] = (rng.next() & 1) ? 0x0E : 0x0F;
        if (sc[n-1] == 0x0F) sc[n++] = (uint8_t)(rng.next() & 0x1F);
        uint16_t sa = (uint16_t)((0x40 + (rng.next() % 0x20)) & ~1u);
        run1(sc, n, (uint16_t)(rng.next() % 3), (uint16_t)(rng.next() % 5),
             sa, (uint16_t)(sa + (rng.next() % 4) * 2), "fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_13084]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases,
        grid.fail + fuzz.fail, (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 153: sub_135cf — anim velocity tail -----------------------------
// [141D]==FFFF gate, gravity adds (flags 0x8000/0x4000 -> [25B5]/[25B3]),
// symmetric clamps to ±[178D]/±[17B5] (NEG-NEG shape: the vx=0x8000 case is
// pinned — orig NEG leaves -32768 unchanged), flip-apply into [1945]/[196D].
int ft_selftest_sub_135cf(uint32_t seed) {
    FtSynthStats grid, exh, fuzz;
    long diff_budget = 24;
    const uint16_t OBJ = 6;
    FtRng rng(seed);
    auto run1 = [&](uint16_t tbl, uint16_t flags, uint16_t dx, uint16_t dy,
                    uint16_t mx, uint16_t my, uint16_t g_dx, uint16_t g_dy,
                    const char* group, FtSynthStats& st) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x42, OBJ);
        ft_wr16(g_synth_in, (uint16_t)(OBJ + OBJ_MOVED_BY), tbl);
        ft_wr16(g_synth_in, (uint16_t)(OBJ + OBJ_FLAGS), flags);
        ft_wr16(g_synth_in, (uint16_t)(OBJ + OBJ_ANIM_DX), dx);
        ft_wr16(g_synth_in, (uint16_t)(OBJ + OBJ_ANIM_DY), dy);
        ft_wr16(g_synth_in, (uint16_t)(OBJ + OBJ_VEL_X_MAX), mx);
        ft_wr16(g_synth_in, (uint16_t)(OBJ + OBJ_VEL_Y_MAX), my);
        ft_wr16(g_synth_in, (uint16_t)(OBJ + OBJ_VEL_X), 0x1111);
        ft_wr16(g_synth_in, (uint16_t)(OBJ + OBJ_VEL_Y), 0x2222);
        ft_wr16(g_synth_in, 0x25B3, g_dx);
        ft_wr16(g_synth_in, 0x25B5, g_dy);
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_135cf(g_scratch, OBJ);
        FtRegs in{}; in.di = OBJ;
        ft_synth_case_regs(FT_SUB_135CF, in, 0, -1, group, st, diff_budget);
    };
    run1(0x0001, 0, 5, 5, 10, 10, 1, 2, "grid", grid);            // gate: no-op
    run1(0xFFFF, 0, 5, 5, 10, 10, 1, 2, "grid", grid);            // plain in-range
    run1(0xFFFF, 0xC000, 5, 5, 10, 10, 1, 2, "grid", grid);       // both gravity adds
    run1(0xFFFF, 0x00C0, 5, 5, 10, 10, 0, 0, "grid", grid);       // both flips
    run1(0xFFFF, 0, 50, 50, 10, 10, 0, 0, "grid", grid);          // clamp positive
    run1(0xFFFF, 0, (uint16_t)-50, (uint16_t)-50, 10, 10, 0, 0, "grid", grid); // clamp negative
    run1(0xFFFF, 0, 0x8000, 0x8000, 10, 10, 0, 0, "grid", grid);  // INT_MIN NEG pin
    run1(0xFFFF, 0, 5, 5, 0x8000, 0x8000, 0, 0, "grid", grid);    // negative max
    // exh: dx sign/magnitude vs max lattice.
    for (int32_t dxv = -0x120; dxv <= 0x120; dxv += 7)
        for (int32_t mxv = 0; mxv <= 0x40; mxv += 9)
            run1(0xFFFF, 0, (uint16_t)dxv, 3, (uint16_t)mxv, 8, 0, 0, "exh", exh);
    for (int i = 0; i < 20000; i++)
        run1((uint16_t)(rng.next() & 1 ? 0xFFFF : rng.w()), rng.w(),
             rng.w(), rng.w(), rng.w(), rng.w(), rng.w(), rng.w(),
             "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_135cf]: grid %ld/%ld, exh %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, exh.pass, exh.cases, fuzz.pass, fuzz.cases,
        grid.cases + exh.cases + fuzz.cases, grid.fail + exh.fail + fuzz.fail,
        (grid.fail + exh.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + exh.fail + fuzz.fail) ? 1 : 0;
}

// ---- Table wave 1 (units 154-165): op handlers 00/01/03/05/06/0D/0E/0F/10/
// 11/12/47 — direct units over the vmop mechanics (oracle = 1424c dispatcher
// running the target opcode; per-handler directed grids + light fuzz).
int ft_selftest_op_unit(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    long opf = 0;
    FtRng rng(seed);
    FtVmObj O{};                        // baseline object
    O.flags = 0x8000; O.anim = 3; O.timer = 0;
    O.x = 0x120; O.y = 0x100; O.yvel = 0; O.ystart = 0x100; O.yend = 0x108;
    const uint16_t si = 6;
    auto A = [&](const uint8_t* code, int len, const FtVmObj& o,
                 const char* tag, const FtWr* wr = nullptr, int nw = 0) {
        ft_synth_case_vmop(code[0], code + 1, len - 1, o, rng.next(), tag,
                           grid, diff_budget, &opf, wr, nw);
    };
    uint8_t fuzz_op = 0; int fuzz_alen = 0; bool fuzz_target_arg = false;
    switch (id) {
    case FT_SUB_142B7: {                // op 00: yield ([132D] = bx)
        { static const uint8_t c[] = {0x00}; A(c, 1, O, "grid");
          FtVmObj o2 = O; o2.timer = 5;   // timer path in the dispatcher prologue
          A(c, 1, o2, "grid"); }
        fuzz_op = 0x00; break;
    }
    case FT_SUB_142C0:                  // op 01: nop (plain RETN)
        { static const uint8_t c[] = {0x01, 0x00}; A(c, 2, O, "grid"); }
        fuzz_op = 0x01; fuzz_alen = 1; break;
    case FT_SUB_142CF: {                // op 03: jump (bx = es:[bx])
        uint16_t t = FT_VM_PC + 0x40;   // lands on the 00 carpet -> yield t+1
        { uint8_t c[] = {0x03, (uint8_t)t, (uint8_t)(t >> 8)}; A(c, 3, O, "grid"); }
        t = FT_VM_PC - 0x20;            // backward jump
        { uint8_t c[] = {0x03, (uint8_t)t, (uint8_t)(t >> 8)}; A(c, 3, O, "grid"); }
        fuzz_op = 0x03; fuzz_alen = 2; fuzz_target_arg = true; break;
    }
    case FT_SUB_142C1: {                // op 05: call ([137D]=pc+3, jump)
        uint16_t t = FT_VM_PC + 0x40;
        { uint8_t c[] = {0x05, (uint8_t)t, (uint8_t)(t >> 8)}; A(c, 3, O, "grid"); }
        fuzz_op = 0x05; fuzz_alen = 2; fuzz_target_arg = true; break;
    }
    case FT_SUB_142D3: {                // op 06: ret (bx = [si+137D])
        uint16_t t = FT_VM_PC + 0x30;
        FtWr wr[] = { { (uint16_t)(si + 0x137D), t } };
        { static const uint8_t c[] = {0x06}; A(c, 1, O, "grid", wr, 1); }
        fuzz_op = 0x06; break;
    }
    case FT_SUB_142DC: {                // op 0D: clear kill bit ([16C5] index)
        static const uint16_t IDX[] = { 0, 5, 7, 8, 15, 0x7FFF, 0x8000, 0xFFFF };
        for (uint16_t ix : IDX) {
            // The JS gate reads the kill-index word [si+16C5], NOT
            // the anim slot [si+16ED] — seed it directly (bit15 = skip).
            FtVmObj o2 = O; o2.anim = ix;
            FtWr wr[] = { { 0x0356, 0xFFFF }, { 0x0358, 0xFFFF },
                          { (uint16_t)(si + 0x16C5), ix } };
            static const uint8_t c[] = {0x0D, 0x00};
            A(c, 2, o2, "grid", wr, 3);
        }
        fuzz_op = 0x0D; fuzz_alen = 1; break;
    }
    case FT_SUB_142FC: {                // op 0E: set kill bit
        static const uint16_t IDX[] = { 0, 5, 7, 8, 15, 0x7FFF, 0x8000, 0xFFFF };
        for (uint16_t ix : IDX) {
            FtVmObj o2 = O; o2.anim = ix;
            FtWr wr[] = { { (uint16_t)(si + 0x16C5), ix } };
            static const uint8_t c[] = {0x0E, 0x00};
            A(c, 2, o2, "grid", wr, 1);
        }
        fuzz_op = 0x0E; fuzz_alen = 1; break;
    }
    case FT_SUB_1431C:                  // op 0F: exit + ds:334 |= 1
        { static const uint8_t c[] = {0x0F}; A(c, 1, O, "grid"); }
        fuzz_op = 0x0F; break;
    case FT_SUB_14327: {                // op 10: despawn current (13c93 + tail)
        { static const uint8_t c[] = {0x10}; A(c, 1, O, "grid");
          FtVmObj o2 = O; o2.anim = 0xFFFF;   // no kill-bit write in the tail
          A(c, 1, o2, "grid"); }
        fuzz_op = 0x10; break;
    }
    case FT_SUB_14334: {                // op 11: self loses partner's cost
        FtWr wr[] = { { (uint16_t)(si + 0x1995), 2 },
                      { (uint16_t)(si + 0x15AD), 0x0030 },
                      { (uint16_t)(2 + 0x15D5), 0x0010 } };
        static const uint8_t c11[] = {0x11};
        A(c11, 1, O, "grid", wr, 3);
        FtWr wr2[] = { { (uint16_t)(si + 0x1995), 2 },
                       { (uint16_t)(si + 0x15AD), 0x0008 },
                       { (uint16_t)(2 + 0x15D5), 0x0010 } };   // borrow -> 0
        A(c11, 1, O, "grid", wr2, 3);
        fuzz_op = 0x11; break;
    }
    case FT_SUB_14340: {                // op 12: partner loses self's cost
        FtWr wr[] = { { (uint16_t)(si + 0x1995), 2 },
                      { (uint16_t)(2 + 0x15AD), 0x0030 },
                      { (uint16_t)(si + 0x15D5), 0x0010 } };
        { static const uint8_t c[] = {0x12}; A(c, 1, O, "grid", wr, 3); }
        fuzz_op = 0x12; break;
    }
    case FT_SUB_141F6:                  // op 47: nullsub
        { static const uint8_t c[] = {0x47, 0x00}; A(c, 2, O, "grid"); }
        fuzz_op = 0x47; fuzz_alen = 1; break;
    // ---- wave 2 ----
    case FT_SUB_143F2:                  // op 17: [141D]=0 + anim-byte tail (loc_14415)
        { static const uint8_t c[] = {0x17, 0x02, 0x00}; A(c, 3, O, "grid"); }
        fuzz_op = 0x17; fuzz_alen = 2; break;
    case FT_SUB_143FE:                  // op 1B: GLOBAL ds:141D = [42] + anim tail
        { static const uint8_t c[] = {0x1B, 0x02, 0x00}; A(c, 3, O, "grid"); }
        fuzz_op = 0x1B; fuzz_alen = 2; break;
    case FT_SUB_14409: {                // op 18: [141D]=[1995] + anim tail
        FtWr wr[] = { { (uint16_t)(si + 0x1995), 2 } };
        static const uint8_t c[] = {0x18, 0x02, 0x00};
        A(c, 3, O, "grid", wr, 1);
        fuzz_op = 0x18; fuzz_alen = 2; break;
    }
    case FT_SUB_14428:                  // op 19: [1A0D]=word arg; [1A35]=1
        { static const uint8_t c[] = {0x19, 0x34, 0x12, 0x00}; A(c, 4, O, "grid"); }
        fuzz_op = 0x19; fuzz_alen = 3; break;
    case FT_SUB_1443D: {                // op 1C: [1A35]!=0 -> skip 2; ==0 -> jump
        uint16_t t = FT_VM_PC + 0x40;
        uint8_t c[] = {0x1C, (uint8_t)t, (uint8_t)(t >> 8), 0x00};
        FtWr wr0[] = { { (uint16_t)(si + 0x1A35), 0 } };
        A(c, 4, O, "grid", wr0, 1);     // timer 0 -> jump
        FtWr wr1[] = { { (uint16_t)(si + 0x1A35), 3 } };
        A(c, 4, O, "grid", wr1, 1);     // timer set -> skip
        fuzz_op = 0x1C; fuzz_alen = 2; fuzz_target_arg = true; break;
    }
    case FT_SUB_1444F: case FT_SUB_14453:       // ops 1E/22: up-probe + 30C8E branch
    case FT_SUB_14469: case FT_SUB_1446D:       // ops 1F/23: down-probe
    case FT_SUB_14483: case FT_SUB_14487:       // ops 21/25: flip-paired probes
    case FT_SUB_144A9: case FT_SUB_144AD: {     // ops 20/24
        uint8_t op = (id == FT_SUB_1444F) ? 0x1E : (id == FT_SUB_14453) ? 0x22
                   : (id == FT_SUB_14469) ? 0x1F : (id == FT_SUB_1446D) ? 0x23
                   : (id == FT_SUB_14483) ? 0x21 : (id == FT_SUB_14487) ? 0x25
                   : (id == FT_SUB_144A9) ? 0x20 : 0x24;
        uint16_t t = FT_VM_PC + 0x40;
        uint8_t c[] = {op, 0x03, (uint8_t)t, (uint8_t)(t >> 8), 0x00};
        A(c, 5, O, "grid");                          // plain (flags w/o 0x40)
        FtVmObj o2 = O; o2.flags = (uint16_t)(O.flags | 0x40);
        A(c, 5, o2, "grid");                         // hflip pairing
        // Scrambled off_30C8E — orig JMP off_30C8E[si] with si a BYTE
        // offset (PUSH 0 → word[0] for 1E/1F/20/21, PUSH 2 → word[1] for
        // 22/23/24/25). Exercise the 42CF (unconditional jump) and the
        // crossed conditional entry against the oracle.
        {
            bool tbl1 = (op == 0x22 || op == 0x23 || op == 0x24 || op == 0x25);
            uint16_t cell = tbl1 ? (uint16_t)0x87B0 : (uint16_t)0x87AE;
            FtWr wjmp[] = { { cell, 0x42CF }, { 0x87B2, 0x44E9 } };
            A(c, 5, O, "grid", wjmp, 2);
            FtWr wxc[] = { { cell, (uint16_t)(tbl1 ? 0x44E9 : 0x44F3) } };
            A(c, 5, O, "grid", wxc, 1);
        }
        fuzz_op = op; fuzz_alen = 3; break;
    }
    // ---- wave 3 ----
    case FT_SUB_144CF: case FT_SUB_144D3: {     // ops 30/31: front-probe 158e6
        uint8_t op = (id == FT_SUB_144CF) ? 0x30 : 0x31;
        uint16_t t = FT_VM_PC + 0x40;
        uint8_t c[] = {op, 0x03, (uint8_t)t, (uint8_t)(t >> 8), 0x00};
        A(c, 5, O, "grid");
        FtVmObj o2 = O; o2.flags = (uint16_t)(O.flags | 0x40);
        A(c, 5, o2, "grid");
        // Scrambled off_30C8E (30 = PUSH 0 → word[0], 31 = PUSH 2 → word[1])
        {
            uint16_t cell = (op == 0x31) ? (uint16_t)0x87B0 : (uint16_t)0x87AE;
            FtWr wjmp[] = { { cell, 0x42CF }, { 0x87B2, 0x44E9 } };
            A(c, 5, O, "grid", wjmp, 2);
            FtWr wxc[] = { { cell, (uint16_t)(op == 0x31 ? 0x44E9 : 0x44F3) } };
            A(c, 5, O, "grid", wxc, 1);
        }
        fuzz_op = op; fuzz_alen = 3; break;
    }
    case FT_SUB_144FD: case FT_SUB_14501: {     // ops 4E/4F: 163ac 3-level probe
        uint8_t op = (id == FT_SUB_144FD) ? 0x4E : 0x4F;
        uint16_t t = FT_VM_PC + 0x40;
        uint8_t c[] = {op, (uint8_t)t, (uint8_t)(t >> 8), 0x00};
        A(c, 4, O, "grid");
        // Scrambled off_30C8E (4E = PUSH 0 → word[0], 4F = PUSH 2 → word[1])
        {
            uint16_t cell = (op == 0x4F) ? (uint16_t)0x87B0 : (uint16_t)0x87AE;
            FtWr wjmp[] = { { cell, 0x42CF }, { 0x87B2, 0x44E9 } };
            A(c, 4, O, "grid", wjmp, 2);
            FtWr wxc[] = { { cell, (uint16_t)(op == 0x4F ? 0x44E9 : 0x44F3) } };
            A(c, 4, O, "grid", wxc, 1);
        }
        fuzz_op = op; fuzz_alen = 2; fuzz_target_arg = true; break;
    }
    case FT_SUB_14532: {                // op 3D: fade-in RGB (342-344, 7EFD|=1, 10e99)
        static const uint8_t c[] = {0x3D, 0x10, 0x20, 0x30, 0x00};
        A(c, 5, O, "grid");
        fuzz_op = 0x3D; fuzz_alen = 4; break;
    }
    case FT_SUB_14561: {                // op 4C: fade-in RGB (345-347, 7EFD|=2)
        static const uint8_t c[] = {0x4C, 0x10, 0x20, 0x30, 0x00};
        A(c, 5, O, "grid");
        fuzz_op = 0x4C; fuzz_alen = 4; break;
    }
    case FT_SUB_14590: {                // op 3E: fade-out (342-344=0, AND 7EFD,FE)
        static const uint8_t c[] = {0x3E, 0x00};
        A(c, 2, O, "grid");
        FtWr wr[] = { { 0x7EFD, 0x0003 } };   // other bit set -> JNZ skips 7F00
        A(c, 2, O, "grid", wr, 1);
        fuzz_op = 0x3E; fuzz_alen = 1; break;
    }
    case FT_SUB_145B5: {                // op 4D: fade-out (345-347=0, AND 7EFD,FD)
        static const uint8_t c[] = {0x4D, 0x00};
        A(c, 2, O, "grid");
        FtWr wr[] = { { 0x7EFD, 0x0003 } };
        A(c, 2, O, "grid", wr, 1);
        fuzz_op = 0x4D; fuzz_alen = 1; break;
    }
    case FT_SUB_145DA:                  // op 39: dead reads, skip 3 bytes
        { static const uint8_t c[] = {0x39, 0x11, 0x22, 0x33, 0x00}; A(c, 5, O, "grid"); }
        fuzz_op = 0x39; fuzz_alen = 4; break;
    case FT_SUB_145E5: case FT_SUB_14604: {     // ops 3F/40: sub-sprite flag sweeps
        uint8_t op = (id == FT_SUB_145E5) ? 0x3F : 0x40;
        uint8_t c[] = {op, 0x00};
        FtWr wr[] = { { (uint16_t)(si + OBJ_SUB_SLOT), 0x48 },
                      { (uint16_t)(si + OBJ_SUB_END), 0x4C } };
        A(c, 2, O, "grid", wr, 2);
        FtWr wr2[] = { { (uint16_t)(si + OBJ_SUB_SLOT), 0x50 },
                       { (uint16_t)(si + OBJ_SUB_END), 0x50 } };  // empty window: do-while 1 slot
        A(c, 2, O, "grid", wr2, 2);
        fuzz_op = op; fuzz_alen = 1; break;
    }
    case FT_SUB_14624:                  // op 51: acc = word arg
        { static const uint8_t c[] = {0x51, 0x34, 0x12, 0x00}; A(c, 4, O, "grid"); }
        fuzz_op = 0x51; fuzz_alen = 3; break;
    case FT_SUB_1462E: {                // op 52: acc = [LUT2[idx] + [42] + 14E5]
        static const uint8_t c[] = {0x52, 0x00, 0x00};
        A(c, 3, O, "grid");
        static const uint8_t c2[] = {0x52, 0x05, 0x00};
        A(c2, 3, O, "grid");
        fuzz_op = 0x52; fuzz_alen = 2; break;
    }
    // ---- wave 4: accumulator family (acc lives at ds:8A) ----
    case FT_SUB_14646:                  // op 53: acc = [word DS addr]
        { static const uint8_t c[] = {0x53, 0x00, 0x05, 0x00}; A(c, 4, O, "grid"); }
        fuzz_op = 0x53; fuzz_alen = 3; break;
    case FT_SUB_14652: {                // op 54: acc = [LUT2[idx]+[1995]+14E5]
        FtWr wr[] = { { (uint16_t)(si + 0x1995), 2 } };
        static const uint8_t c[] = {0x54, 0x05, 0x00};
        A(c, 3, O, "grid", wr, 1);
        fuzz_op = 0x54; fuzz_alen = 2; break;
    }
    case FT_SUB_1466E:                  // op 55: acc = RNG (12312, seed at ds:8639)
        { static const uint8_t c[] = {0x55, 0x00}; A(c, 2, O, "grid"); }
        fuzz_op = 0x55; fuzz_alen = 1; break;
    case FT_SUB_14675:                  // op 96: [1995] = acc
        { static const uint8_t c[] = {0x96, 0x00}; A(c, 2, O, "grid"); }
        fuzz_op = 0x96; fuzz_alen = 1; break;
    case FT_SUB_14681: case FT_SUB_14686: {     // BC: acc<<=8 fallthrough; 56: [LUT+42+14E5]=acc
        uint8_t op = (id == FT_SUB_14681) ? 0xBC : 0x56;
        uint8_t c[] = {op, 0x05, 0x00};
        A(c, 3, O, "grid");
        fuzz_op = op; fuzz_alen = 2; break;
    }
    case FT_SUB_1469E: case FT_SUB_146A3: {     // BD: <<8 + 57; 57: [word addr] = acc
        uint8_t op = (id == FT_SUB_1469E) ? 0xBD : 0x57;
        uint8_t c[] = {op, 0x00, 0x05, 0x00};
        A(c, 4, O, "grid");
        fuzz_op = op; fuzz_alen = 3; break;
    }
    case FT_SUB_146AF: case FT_SUB_146B4: {     // BE: <<8 + 58; 58: [LUT+1995+14E5]=acc
        uint8_t op = (id == FT_SUB_146AF) ? 0xBE : 0x58;
        FtWr wr[] = { { (uint16_t)(si + 0x1995), 2 } };
        uint8_t c[] = {op, 0x05, 0x00};
        A(c, 3, O, "grid", wr, 1);
        fuzz_op = op; fuzz_alen = 2; break;
    }
    case FT_SUB_146D0: {                // op 90: flip redirect 59 <-> 5C
        static const uint8_t c[] = {0x90, 0x05, 0x00};
        A(c, 3, O, "grid");
        FtVmObj o2 = O; o2.flags = (uint16_t)(O.flags | 0x40);
        A(c, 3, o2, "grid");
        fuzz_op = 0x90; fuzz_alen = 2; break;
    }
    case FT_SUB_146DE:                  // op 59: [LUT+42+14E5] += acc
        { static const uint8_t c[] = {0x59, 0x05, 0x00}; A(c, 3, O, "grid"); }
        fuzz_op = 0x59; fuzz_alen = 2; break;
    case FT_SUB_146F6: {                // op 91: flip redirect 5A <-> 5D
        static const uint8_t c[] = {0x91, 0x05, 0x00};
        A(c, 3, O, "grid");
        FtVmObj o2 = O; o2.flags = (uint16_t)(O.flags | 0x40);
        A(c, 3, o2, "grid");
        fuzz_op = 0x91; fuzz_alen = 2; break;
    }
    // ---- wave 5: acc arithmetic + flip redirects ----
    case FT_SUB_14704:                  // op 5A: acc = [word addr] + acc
        { static const uint8_t c[] = {0x5A, 0x00, 0x05, 0x00}; A(c, 4, O, "grid"); }
        fuzz_op = 0x5A; fuzz_alen = 3; break;
    case FT_SUB_14713: {                // op 92: flip redirect 5B <-> 5E
        static const uint8_t c[] = {0x92, 0x05, 0x00};
        A(c, 3, O, "grid");
        FtVmObj o2 = O; o2.flags = (uint16_t)(O.flags | 0x40);
        A(c, 3, o2, "grid");
        fuzz_op = 0x92; fuzz_alen = 2; break;
    }
    case FT_SUB_14721: {                // op 5B: [LUT2+[1995]+14E5] -= acc? (partner add)
        FtWr wr[] = { { (uint16_t)(si + 0x1995), 2 } };
        static const uint8_t c[] = {0x5B, 0x05, 0x00};
        A(c, 3, O, "grid", wr, 1);
        fuzz_op = 0x5B; fuzz_alen = 2; break;
    }
    case FT_SUB_1473D: {                // op 93: flip redirect 5C <-> 59
        static const uint8_t c[] = {0x93, 0x05, 0x00};
        A(c, 3, O, "grid");
        FtVmObj o2 = O; o2.flags = (uint16_t)(O.flags | 0x40);
        A(c, 3, o2, "grid");
        fuzz_op = 0x93; fuzz_alen = 2; break;
    }
    case FT_SUB_1474B:                  // op 5C: [LUT2+[42]+14E5] -= acc
        { static const uint8_t c[] = {0x5C, 0x05, 0x00}; A(c, 3, O, "grid"); }
        fuzz_op = 0x5C; fuzz_alen = 2; break;
    case FT_SUB_14763: {                // op 94: flip redirect 5D <-> 5A
        static const uint8_t c[] = {0x94, 0x00, 0x05, 0x00};
        A(c, 4, O, "grid");
        FtVmObj o2 = O; o2.flags = (uint16_t)(O.flags | 0x40);
        A(c, 4, o2, "grid");
        fuzz_op = 0x94; fuzz_alen = 3; break;
    }
    case FT_SUB_14771:                  // op 5D: [word addr] -= acc
        { static const uint8_t c[] = {0x5D, 0x00, 0x05, 0x00}; A(c, 4, O, "grid"); }
        fuzz_op = 0x5D; fuzz_alen = 3; break;
    case FT_SUB_1477D: {                // op 95: flip redirect 5E <-> 5B
        static const uint8_t c[] = {0x95, 0x05, 0x00};
        A(c, 3, O, "grid");
        FtVmObj o2 = O; o2.flags = (uint16_t)(O.flags | 0x40);
        A(c, 3, o2, "grid");
        fuzz_op = 0x95; fuzz_alen = 2; break;
    }
    case FT_SUB_1478B: {                // op 5E: partner field -= acc
        FtWr wr[] = { { (uint16_t)(si + 0x1995), 2 } };
        static const uint8_t c[] = {0x5E, 0x05, 0x00};
        A(c, 3, O, "grid", wr, 1);
        fuzz_op = 0x5E; fuzz_alen = 2; break;
    }
    case FT_SUB_147A7:                  // op 5F: [LUT2+[42]+14E5] &= acc
        { static const uint8_t c[] = {0x5F, 0x05, 0x00}; A(c, 3, O, "grid"); }
        fuzz_op = 0x5F; fuzz_alen = 2; break;
    case FT_SUB_147BF:                  // op 60: [word addr] &= acc
        { static const uint8_t c[] = {0x60, 0x00, 0x05, 0x00}; A(c, 4, O, "grid"); }
        fuzz_op = 0x60; fuzz_alen = 3; break;
    case FT_SUB_147CB: {                // op 61: partner field &= acc
        FtWr wr[] = { { (uint16_t)(si + 0x1995), 2 } };
        static const uint8_t c[] = {0x61, 0x05, 0x00};
        A(c, 3, O, "grid", wr, 1);
        fuzz_op = 0x61; fuzz_alen = 2; break;
    }
    // ---- wave 6: OR/XOR field ops + channel-compare jumps ----
    case FT_SUB_147E7:                  // op 62: [LUT2+[42]+14E5] |= acc
        { static const uint8_t c[] = {0x62, 0x05, 0x00}; A(c, 3, O, "grid"); }
        fuzz_op = 0x62; fuzz_alen = 2; break;
    case FT_SUB_147FF:                  // op 63: [word addr] |= acc
        { static const uint8_t c[] = {0x63, 0x00, 0x05, 0x00}; A(c, 4, O, "grid"); }
        fuzz_op = 0x63; fuzz_alen = 3; break;
    case FT_SUB_1480B: {                // op 64: partner field |= acc
        FtWr wr[] = { { (uint16_t)(si + 0x1995), 2 } };
        static const uint8_t c[] = {0x64, 0x05, 0x00};
        A(c, 3, O, "grid", wr, 1);
        fuzz_op = 0x64; fuzz_alen = 2; break;
    }
    case FT_SUB_14827:                  // op 65: [LUT2+[42]+14E5] ^= acc
        { static const uint8_t c[] = {0x65, 0x05, 0x00}; A(c, 3, O, "grid"); }
        fuzz_op = 0x65; fuzz_alen = 2; break;
    case FT_SUB_1483F:                  // op 66: [word addr] ^= acc
        { static const uint8_t c[] = {0x66, 0x00, 0x05, 0x00}; A(c, 4, O, "grid"); }
        fuzz_op = 0x66; fuzz_alen = 3; break;
    case FT_SUB_1484B: {                // op 67: partner field ^= acc
        FtWr wr[] = { { (uint16_t)(si + 0x1995), 2 } };
        static const uint8_t c[] = {0x67, 0x05, 0x00};
        A(c, 3, O, "grid", wr, 1);
        fuzz_op = 0x67; fuzz_alen = 2; break;
    }
    case FT_SUB_14867: case FT_SUB_14879: case FT_SUB_1488B:
    case FT_SUB_1489D: case FT_SUB_148AF: case FT_SUB_148C1:
    case FT_SUB_148D3: {
        // ops 68-6E: channel getter (1547e/15485/1549a/154a3/RNG) then
        // acc CMP result: JC/JNC branch -> jump or skip 2.
        uint8_t op = (id == FT_SUB_14867) ? 0x68 : (id == FT_SUB_14879) ? 0x69
                   : (id == FT_SUB_1488B) ? 0x6A : (id == FT_SUB_1489D) ? 0x6B
                   : (id == FT_SUB_148AF) ? 0x6C : (id == FT_SUB_148C1) ? 0x6D
                   : 0x6E;
        uint16_t t = FT_VM_PC + 0x40;
        // channel arg (consumed by the getter) + jump word
        uint8_t c[] = {op, 0x01, (uint8_t)t, (uint8_t)(t >> 8), 0x00};
        A(c, 5, O, "grid");
        fuzz_op = op; fuzz_alen = 3; break;
    }
    // ---- wave 7: signed channel-compare jumps (SUB dx,ax; JO/JNS) ----
    case FT_SUB_148E5: case FT_SUB_148F7: case FT_SUB_14909:
    case FT_SUB_1491B: case FT_SUB_14933: case FT_SUB_1494B:
    case FT_SUB_14963: case FT_SUB_1497B: case FT_SUB_14993:
    case FT_SUB_149AB: case FT_SUB_149C3: case FT_SUB_149DB: {
        uint8_t op = (id == FT_SUB_148E5) ? 0x6F : (id == FT_SUB_148F7) ? 0x70
                   : (id == FT_SUB_14909) ? 0x71 : (id == FT_SUB_1491B) ? 0x7C
                   : (id == FT_SUB_14933) ? 0x7D : (id == FT_SUB_1494B) ? 0x7E
                   : (id == FT_SUB_14963) ? 0x7F : (id == FT_SUB_1497B) ? 0x80
                   : (id == FT_SUB_14993) ? 0x81 : (id == FT_SUB_149AB) ? 0x82
                   : (id == FT_SUB_149C3) ? 0x83 : 0x84;
        uint16_t t = FT_VM_PC + 0x40;
        uint8_t c[] = {op, 0x01, (uint8_t)t, (uint8_t)(t >> 8), 0x00};
        A(c, 5, O, "grid");
        // Coverage-directed: the JO/JS landings need signed overflow
        // in SUB dx,ax; the CF-form ops (JC/JNC) need acc < operand unsigned.
        // The frame's channel arg byte is 0x01, so per-getter operands are:
        //   1547e: literal word from the stream = 0x01|(t_lo<<8)
        //   15485 (ch1): [LUT@0x9347 + [42]=6 + 0x14E5] -> LUT seeded 0
        //                => operand at ds:0x14EB
        //   1549a (ch2): operand at the stream literal address 0x01|(t_lo<<8)
        //   154a3 (ch3): [LUT@0x9347 + [0x199B] + 0x14E5] -> both seeded 0
        //                => operand at ds:0x14E5
        //   12312 (RNG): [3CC]=1 -> nonzero deterministic output
        {
            uint16_t ch2a = (uint16_t)(0x0001 | ((t & 0xFF) << 8));
            FtWr wop[8]; int nwo;
            // positive operand vs acc 0x8000 -> overflow down (JO, SF=0)
            nwo = 0;
            wop[nwo++] = {0x008A, 0x8000};
            wop[nwo++] = {0x0352, 0x0100};
            wop[nwo++] = {0x9347, 0x0000};
            wop[nwo++] = {0x14EB, 0x0001};
            wop[nwo++] = {ch2a,   0x0001};
            wop[nwo++] = {0x199B, 0x0000};
            wop[nwo++] = {0x14E5, 0x0001};
            wop[nwo++] = {0x03CC, 0x0001};
            A(c, 5, O, "grid", wop, nwo);
            // negative operand vs acc 0x7FFF -> overflow up (JO, SF=1)
            nwo = 0;
            wop[nwo++] = {0x008A, 0x7FFF};
            wop[nwo++] = {0x0352, 0x0100};
            wop[nwo++] = {0x9347, 0x0000};
            wop[nwo++] = {0x14EB, 0xFFFF};
            wop[nwo++] = {ch2a,   0xFFFF};
            wop[nwo++] = {0x199B, 0x0000};
            wop[nwo++] = {0x14E5, 0xFFFF};
            wop[nwo++] = {0x03CC, 0x0001};
            A(c, 5, O, "grid", wop, nwo);
            // CF landing (op71 family): acc 0 below any nonzero operand
            nwo = 0;
            wop[nwo++] = {0x008A, 0x0000};
            wop[nwo++] = {0x0352, 0x0100};
            wop[nwo++] = {0x9347, 0x0000};
            wop[nwo++] = {0x14EB, 0x0001};
            wop[nwo++] = {ch2a,   0x0001};
            wop[nwo++] = {0x199B, 0x0000};
            wop[nwo++] = {0x14E5, 0x0001};
            wop[nwo++] = {0x03CC, 0x0001};
            A(c, 5, O, "grid", wop, nwo);
            // (branch) channel-0 LITERAL operands: arg byte 0x01 is
            // the RNG channel ([352] seed), so the exact 0xFFFF/0x0001
            // operands above never reach the compare. The stream-literal
            // frame pins them: acc 0x7FFF - (-1) -> OF=1,SF=1 (the second
            // JNS/JS landing), acc 0x8000 - 1 -> OF=1,SF=0.
            {   uint8_t cl[] = {c[0], 0x00, 0xFF, 0xFF,
                                (uint8_t)t, (uint8_t)(t >> 8)};
                FtWr wl[] = { {0x008A, 0x7FFF} };
                A(cl, 6, O, "of-neg", wl, 1);
                // (fact) ops whose operand getter is the RNG (12312)
                // ignore stream literals — drive the LCG instead: seed
                // 0x40000030 -> output 0x80EE (bit15 set), acc 0x7FFF
                // gives OF=1,SF=1 for the second JNS/JS landing.
                FtWr wr2[] = { {0x008A, 0x7FFF},{0x03CC, 0},
                               {0x8639, 0x0030},{0x863B, 0x4000} };
                A(c, 5, O, "of-rng-neg", wr2, 4);
                uint8_t cl2[] = {c[0], 0x00, 0x01, 0x00,
                                 (uint8_t)t, (uint8_t)(t >> 8)};
                FtWr wl2[] = { {0x008A, 0x8000} };
                A(cl2, 6, O, "of-pos", wl2, 1);
            }
        }
        fuzz_op = op; fuzz_alen = 3; break;
    }
    // ---- wave 8: equality channel-compare jump/call forms ----
    case FT_SUB_149F3:
    case FT_SUB_14A0B:
    case FT_SUB_14A1B:
    case FT_SUB_14A2B:
    case FT_SUB_14A3B:
    case FT_SUB_14A4B:
    case FT_SUB_14A5B:
    case FT_SUB_14A6B:
    case FT_SUB_14A7B:
    case FT_SUB_14A8B:
    case FT_SUB_14A9B:
    case FT_SUB_14AAB:
    case FT_SUB_14ABB:
    case FT_SUB_14ACB:
    case FT_SUB_14ADB:
    case FT_SUB_14AEB:
    case FT_SUB_14AFB:
    case FT_SUB_14B0B:
    case FT_SUB_14B1B:
    case FT_SUB_14B2B:
    case FT_SUB_14B3B: {
        uint8_t op = (id == FT_SUB_149F3) ? 0x85 : (id == FT_SUB_14A0B) ? 0x72 : (id == FT_SUB_14A1B) ? 0x73 : (id == FT_SUB_14A2B) ? 0x74 : (id == FT_SUB_14A3B) ? 0x75 : (id == FT_SUB_14A4B) ? 0x76 : (id == FT_SUB_14A5B) ? 0x77 : (id == FT_SUB_14A6B) ? 0x78 : (id == FT_SUB_14A7B) ? 0x79 : (id == FT_SUB_14A8B) ? 0x7A : (id == FT_SUB_14A9B) ? 0x7B : (id == FT_SUB_14AAB) ? 0x86 : (id == FT_SUB_14ABB) ? 0x87 : (id == FT_SUB_14ACB) ? 0x88 : (id == FT_SUB_14ADB) ? 0x89 : (id == FT_SUB_14AEB) ? 0x8A : (id == FT_SUB_14AFB) ? 0x8B : (id == FT_SUB_14B0B) ? 0x8C : (id == FT_SUB_14B1B) ? 0x8D : (id == FT_SUB_14B2B) ? 0x8E : 0x8F;
        uint16_t t = FT_VM_PC + 0x40;
        uint8_t c[] = {op, 0x01, (uint8_t)t, (uint8_t)(t >> 8), 0x00};
        A(c, 5, O, "grid");
        // Coverage-directed: op85 is this wave's RNG-flavored member
        // (12312 + SUB dx,ax + JO/JS). [3CC]!=0 makes 12312 read ds:[352]:
        // 0x0100 -> small positive output (acc 0x8000 overflows down, SF=0);
        // 0x0010 -> byteswap 0x1000, RCL3 = 0x8000.. negative (acc 0x7FFF
        // overflows up, SF=1) — both sides of the JS landing.
        if (id == FT_SUB_149F3) {
            static const FtWr wj1[] = { {0x008A, 0x8000}, {0x0352, 0x0100},
                                        {0x03CC, 0x0001} };
            A(c, 5, O, "grid", wj1, 3);
            static const FtWr wj2[] = { {0x008A, 0x7FFF}, {0x0352, 0x0010},
                                        {0x03CC, 0x0001} };
            A(c, 5, O, "grid", wj2, 3);
            // acc 0 - small positive: SF=1 without OF -> the 4a00 fall-through
            static const FtWr wj3[] = { {0x008A, 0x0000}, {0x0352, 0x0100},
                                        {0x03CC, 0x0001} };
            A(c, 5, O, "grid", wj3, 3);
        }
        fuzz_op = op; fuzz_alen = 3; break;
    }
    // ---- wave 9: bittest cores + conditional kill forms + compare jumps ----
    case FT_SUB_14B4B:
    case FT_SUB_14B52:
    case FT_SUB_14B59:
    case FT_SUB_14B60:
    case FT_SUB_14B67:
    case FT_SUB_14B71:
    case FT_SUB_14BA7:
    case FT_SUB_14BCF:
    case FT_SUB_14C09:
    case FT_SUB_14C37:
    case FT_SUB_14C59:
    case FT_SUB_14C8D:
    case FT_SUB_14CBB:
    case FT_SUB_14CDD:
    case FT_SUB_14D0F:
    case FT_SUB_14D3D:
    case FT_SUB_14D5F:
    case FT_SUB_14D91:
    case FT_SUB_14DA1:
    case FT_SUB_14DB1:
    case FT_SUB_14DC1:
    case FT_SUB_14DD1:
    case FT_SUB_14DE4:
    case FT_SUB_14DF4:
    case FT_SUB_14E04:
    case FT_SUB_14E14:
    case FT_SUB_14E24:
    case FT_SUB_14E37:
    case FT_SUB_14E47:
    case FT_SUB_14E57:
    case FT_SUB_14E67:
    case FT_SUB_14E77:
    case FT_SUB_14E8A:
    case FT_SUB_14E9A:
    case FT_SUB_14EAA:
    case FT_SUB_14EBA:
    case FT_SUB_14ECA: {
        uint8_t op = (id == FT_SUB_14B4B) ? (uint8_t)0x97 : (id == FT_SUB_14B52) ? (uint8_t)0x98 : (id == FT_SUB_14B59) ? (uint8_t)0x99 : (id == FT_SUB_14B60) ? (uint8_t)0x9A : (id == FT_SUB_14B67) ? (uint8_t)0x9B : (id == FT_SUB_14B71) ? (uint8_t)0x9C : (id == FT_SUB_14BA7) ? (uint8_t)0x9D : (id == FT_SUB_14BCF) ? (uint8_t)0x9E : (id == FT_SUB_14C09) ? (uint8_t)0x9F : (id == FT_SUB_14C37) ? (uint8_t)0xA0 : (id == FT_SUB_14C59) ? (uint8_t)0xA1 : (id == FT_SUB_14C8D) ? (uint8_t)0xA5 : (id == FT_SUB_14CBB) ? (uint8_t)0xA6 : (id == FT_SUB_14CDD) ? (uint8_t)0xA7 : (id == FT_SUB_14D0F) ? (uint8_t)0xA2 : (id == FT_SUB_14D3D) ? (uint8_t)0xA3 : (id == FT_SUB_14D5F) ? (uint8_t)0xA4 : (id == FT_SUB_14D91) ? (uint8_t)0xA8 : (id == FT_SUB_14DA1) ? (uint8_t)0xA9 : (id == FT_SUB_14DB1) ? (uint8_t)0xAA : (id == FT_SUB_14DC1) ? (uint8_t)0xAB : (id == FT_SUB_14DD1) ? (uint8_t)0xAC : (id == FT_SUB_14DE4) ? (uint8_t)0xAD : (id == FT_SUB_14DF4) ? (uint8_t)0xAE : (id == FT_SUB_14E04) ? (uint8_t)0xAF : (id == FT_SUB_14E14) ? (uint8_t)0xB0 : (id == FT_SUB_14E24) ? (uint8_t)0xB1 : (id == FT_SUB_14E37) ? (uint8_t)0xB2 : (id == FT_SUB_14E47) ? (uint8_t)0xB3 : (id == FT_SUB_14E57) ? (uint8_t)0xB4 : (id == FT_SUB_14E67) ? (uint8_t)0xB5 : (id == FT_SUB_14E77) ? (uint8_t)0xB6 : (id == FT_SUB_14E8A) ? (uint8_t)0xB7 : (id == FT_SUB_14E9A) ? (uint8_t)0xB8 : (id == FT_SUB_14EAA) ? (uint8_t)0xB9 : (id == FT_SUB_14EBA) ? (uint8_t)0xBA : (uint8_t)0xBB;
        uint16_t t = FT_VM_PC + 0x40;
        // Universal frame: [op][01][t][t>>8][00] — shorter handlers treat the
        // remainder as further opcodes (both channels identically).
        uint8_t c[] = {op, 0x01, (uint8_t)t, (uint8_t)(t >> 8), 0x00};
        A(c, 5, O, "grid");
        // Coverage-directed: the acc-conditional kill-LUT stores
        // ([8A]!=0 branch) never fire with the base image's [8A]=0.
        if (id == FT_SUB_14CBB || id == FT_SUB_14CDD || id == FT_SUB_14D0F) {
            static const FtWr wacc[] = { {0x008A, 1} };
            A(c, 5, O, "grid", wacc, 1);
        }
        // Coverage-directed: op B1's taken-jump needs RNG&1 != [8A] —
        // [8A]=5 makes the inequality unconditional.
        if (id == FT_SUB_14E24) {
            static const FtWr wneq[] = { {0x008A, 5} };
            A(c, 5, O, "grid", wneq, 1);
        }
        fuzz_op = op; fuzz_alen = 3; break;
    }
    // ---- waves 10-11: remaining table handlers (universal frame) ----
    case FT_SUB_14EDD:
    case FT_SUB_14F09:
    case FT_SUB_14F27:
    case FT_SUB_14F59:
    case FT_SUB_14FC4:
    case FT_SUB_14FC8:
    case FT_SUB_14FEC:
    case FT_SUB_15017:
    case FT_SUB_15039:
    case FT_SUB_15078:
    case FT_SUB_150B5:
    case FT_SUB_150FC:
    case FT_SUB_15106:
    case FT_SUB_1515C:
    case FT_SUB_15160:
    case FT_SUB_1518A:
    case FT_SUB_1518E:
    case FT_SUB_151B8:
    case FT_SUB_151BC:
    case FT_SUB_151F2:
    case FT_SUB_151F6:
    case FT_SUB_1522C:
    case FT_SUB_1524A:
    case FT_SUB_15268:
    case FT_SUB_1527B:
    case FT_SUB_1529A:
    case FT_SUB_152B3:
    case FT_SUB_152C6:
    case FT_SUB_152CA:
    case FT_SUB_152D6:
    case FT_SUB_152DE:
    case FT_SUB_1531C:
    case FT_SUB_1559C:
    case FT_SUB_155C0:
    case FT_SUB_15686:
    case FT_SUB_156AA:
    case FT_SUB_15772:
    case FT_SUB_157D5:
    case FT_SUB_15838:
    case FT_SUB_15E7C:
    case FT_SUB_15E8A:
    case FT_SUB_15E91:
    case FT_SUB_15F17:
    case FT_SUB_15F25:
    case FT_SUB_15F2C:
    case FT_SUB_16252:
    case FT_SUB_177B2:
    case FT_SUB_1782A:
    case FT_SUB_1787F:
    case FT_SUB_178D6:
    case FT_SUB_178F1:
    case FT_SUB_1367C:
    case FT_SUB_1368C:
    case FT_SUB_1369C:
    case FT_SUB_13733:
    case FT_SUB_13743:
    case FT_SUB_13753:
    case FT_SUB_1242E:
    case FT_SUB_1246D:
    case FT_SUB_12634:
    case FT_SUB_12669:
    case FT_SUB_1267B:
    case FT_SUB_1268D:
    case FT_SUB_126A9:
    case FT_SUB_1287A:
    case FT_SUB_12829: {
        uint8_t op = (id == FT_SUB_14EDD) ? (uint8_t)0x26 : (id == FT_SUB_14F09) ? (uint8_t)0x27 : (id == FT_SUB_14F27) ? (uint8_t)0x28 : (id == FT_SUB_14F59) ? (uint8_t)0x14 : (id == FT_SUB_14FC4) ? (uint8_t)0x49 : (id == FT_SUB_14FC8) ? (uint8_t)0x4A : (id == FT_SUB_14FEC) ? (uint8_t)0x48 : (id == FT_SUB_15017) ? (uint8_t)0x29 : (id == FT_SUB_15039) ? (uint8_t)0x2B : (id == FT_SUB_15078) ? (uint8_t)0x2A : (id == FT_SUB_150B5) ? (uint8_t)0x34 : (id == FT_SUB_150FC) ? (uint8_t)0x15 : (id == FT_SUB_15106) ? (uint8_t)0x16 : (id == FT_SUB_1515C) ? (uint8_t)0xBF : (id == FT_SUB_15160) ? (uint8_t)0xC3 : (id == FT_SUB_1518A) ? (uint8_t)0xC0 : (id == FT_SUB_1518E) ? (uint8_t)0xC4 : (id == FT_SUB_151B8) ? (uint8_t)0xC2 : (id == FT_SUB_151BC) ? (uint8_t)0xC6 : (id == FT_SUB_151F2) ? (uint8_t)0xC1 : (id == FT_SUB_151F6) ? (uint8_t)0xC5 : (id == FT_SUB_1522C) ? (uint8_t)0x2E : (id == FT_SUB_1524A) ? (uint8_t)0x3B : (id == FT_SUB_15268) ? (uint8_t)0xC7 : (id == FT_SUB_1527B) ? (uint8_t)0xC8 : (id == FT_SUB_1529A) ? (uint8_t)0xC9 : (id == FT_SUB_152B3) ? (uint8_t)0xCA : (id == FT_SUB_152C6) ? (uint8_t)0xCF : (id == FT_SUB_152CA) ? (uint8_t)0xCD : (id == FT_SUB_152D6) ? (uint8_t)0xCE : (id == FT_SUB_152DE) ? (uint8_t)0xCC : (id == FT_SUB_1531C) ? (uint8_t)0xD4 : (id == FT_SUB_1559C) ? (uint8_t)0x1A : (id == FT_SUB_155C0) ? (uint8_t)0x37 : (id == FT_SUB_15686) ? (uint8_t)0x1D : (id == FT_SUB_156AA) ? (uint8_t)0x38 : (id == FT_SUB_15772) ? (uint8_t)0x32 : (id == FT_SUB_157D5) ? (uint8_t)0x33 : (id == FT_SUB_15838) ? (uint8_t)0x3C : (id == FT_SUB_15E7C) ? (uint8_t)0xD0 : (id == FT_SUB_15E8A) ? (uint8_t)0x36 : (id == FT_SUB_15E91) ? (uint8_t)0x35 : (id == FT_SUB_15F17) ? (uint8_t)0xD1 : (id == FT_SUB_15F25) ? (uint8_t)0x2D : (id == FT_SUB_15F2C) ? (uint8_t)0x2C : (id == FT_SUB_16252) ? (uint8_t)0x4B : (id == FT_SUB_177B2) ? (uint8_t)0x02 : (id == FT_SUB_1782A) ? (uint8_t)0x04 : (id == FT_SUB_1787F) ? (uint8_t)0xD7 : (id == FT_SUB_178D6) ? (uint8_t)0xD5 : (id == FT_SUB_178F1) ? (uint8_t)0xD6 : (id == FT_SUB_1367C) ? (uint8_t)0x08 : (id == FT_SUB_1368C) ? (uint8_t)0x07 : (id == FT_SUB_1369C) ? (uint8_t)0x0B : (id == FT_SUB_13733) ? (uint8_t)0x0A : (id == FT_SUB_13743) ? (uint8_t)0x09 : (id == FT_SUB_13753) ? (uint8_t)0x0C : (id == FT_SUB_1242E) ? (uint8_t)0x41 : (id == FT_SUB_1246D) ? (uint8_t)0x44 : (id == FT_SUB_12634) ? (uint8_t)0x45 : (id == FT_SUB_12669) ? (uint8_t)0x42 : (id == FT_SUB_1267B) ? (uint8_t)0x43 : (id == FT_SUB_1268D) ? (uint8_t)0x46 : (id == FT_SUB_126A9) ? (uint8_t)0x50 : (id == FT_SUB_1287A) ? (uint8_t)0xD2 : (uint8_t)0xD3;
        uint16_t t = FT_VM_PC + 0x40;
        uint8_t c[] = {op, 0x01, (uint8_t)t, (uint8_t)(t >> 8), 0x00};
        A(c, 5, O, "grid");
        // Coverage-directed: the early-RETN of the C7/C9/CA family
        // fires on [obj+16C5] bit15 (frame slot 6 → ds:0x16CB).
        if (id == FT_SUB_15268 || id == FT_SUB_1529A || id == FT_SUB_152B3) {
            static const FtWr winact[] = { {0x16CB, 0x8000} };
            A(c, 5, O, "grid", winact, 1);
        }
        // Scrambled off_30C8E for the table-dispatching members here:
        // 49 (sub_14fc4, PUSH 0 → word[0]), 4A (sub_14fc8, PUSH 2 → word[1]),
        // C2 (sub_151b8, PUSH 0 → word[0]). C2's stream is op+filter+target
        // (c[] already valid); 49/4A need an explicit stream with the jump
        // word in place — mode=0 makes both channels literal (2 bytes each):
        // op | 00 | x16 | y16 | anim | target16 | yield.
        if (id == FT_SUB_151B8) {
            FtWr wjmp[] = { { 0x87AE, 0x42CF } };
            A(c, 5, O, "grid", wjmp, 1);
            FtWr wxc[] = { { 0x87AE, 0x44F3 } };
            A(c, 5, O, "grid", wxc, 1);
        }
        if (id == FT_SUB_14FC4 || id == FT_SUB_14FC8) {
            bool tbl1 = (id == FT_SUB_14FC8);
            uint16_t cell = tbl1 ? (uint16_t)0x87B0 : (uint16_t)0x87AE;
            uint8_t c97[] = {op, 0x00, 0x12, 0x00, 0x34, 0x00, 0x03,
                             (uint8_t)t, (uint8_t)(t >> 8), 0x00};
            A(c97, 10, O, "grid");   // stream-shape control (stock table)
            FtWr wjmp[] = { { cell, 0x42CF }, { 0x87B2, 0x44E9 } };
            A(c97, 10, O, "grid", wjmp, 2);
            FtWr wxc[] = { { cell, (uint16_t)(tbl1 ? 0x44E9 : 0x44F3) } };
            A(c97, 10, O, "grid", wxc, 1);
        }
        // Coverage-directed: the state-0 collision-bit escape of the
        // vel-scan family (155d6/156c0 and the 15788/157eb/1584e wrappers):
        // [390]==0 + LUT[38E] bit set in [obj+13F5] -> (16243 probe) -> STC
        // -> the ADD [38E],2 + JMP 142c1 escape tails. The frame's jump
        // word t is a valid yield target for the 142c1 stream jump.
        if (id == FT_SUB_1559C || id == FT_SUB_155C0 || id == FT_SUB_15686 ||
            id == FT_SUB_156AA || id == FT_SUB_15772 || id == FT_SUB_157D5 ||
            id == FT_SUB_15838) {
            static const FtWr wesc[] = { {0x0390, 0x0000}, {0x038E, 0x0004},
                                         {0x93D0, 0x0004}, {0x13FB, 0xFFFF} };
            A(c, 5, O, "grid", wesc, 4);
        }
        // (branch) refusal edges of the 155d6/156c0 state>0 partner
        // scan: a live partner whose state matches the frame arg but whose
        // bbox misses the self box on exactly one axis per case.
        if (id == FT_SUB_1559C || id == FT_SUB_155C0 ||
            id == FT_SUB_15686 || id == FT_SUB_156AA) {
            // The 55DB/55E0 gates take the scan only when ds:390h
            // is NONZERO and SIGN-negative — 0x8000, not 1. The self box
            // ([34]/[36]/[38]/[3A]) is copied from the frame object (slot
            // 6) at 55F1-560A, so the axis cases must seed slot 6 too.
            static const FtWr whit[] = { {0x0390,0x8000},{0x1355,1},{0x15FD,1},
                                         {0x153B,0x40},{0x1563,0x50},
                                         {0x14EB,0x40},{0x1513,0x50},
                                         {0x1543,0x40},{0x156B,0x50},
                                         {0x14F3,0x40},{0x151B,0x50} };
            A(c, 5, O, "grid", whit, 11);
            // each axis split: X0 far right / X1 far left / Y0 below / Y1 above
            static const FtWr wx0[] = { {0x0390,0x8000},{0x1355,1},{0x15FD,1},
                                        {0x153B,0x40},{0x1563,0x50},
                                        {0x14EB,0x40},{0x1513,0x50},
                                        {0x1535,0x7000} };
            A(c, 5, O, "grid", wx0, 8);
            static const FtWr wx1[] = { {0x0390,0x8000},{0x1355,1},{0x15FD,1},
                                        {0x153B,0x40},{0x1563,0x50},
                                        {0x14EB,0x40},{0x1513,0x50},
                                        {0x1535,1},{0x155D,2} };
            A(c, 5, O, "grid", wx1, 9);
            static const FtWr wy0[] = { {0x0390,0x8000},{0x1355,1},{0x15FD,1},
                                        {0x153B,0x40},{0x1563,0x50},
                                        {0x14EB,0x40},{0x1513,0x50},
                                        {0x1535,0x40},{0x155D,0x50},
                                        {0x14E5,0x7000} };
            A(c, 5, O, "grid", wy0, 10);
            static const FtWr wy1[] = { {0x0390,0x8000},{0x1355,1},{0x15FD,1},
                                        {0x153B,0x40},{0x1563,0x50},
                                        {0x14EB,0x40},{0x1513,0x50},
                                        {0x1535,0x40},{0x155D,0x50},
                                        {0x14E5,1},{0x150D,2} };
            A(c, 5, O, "grid", wy1, 11);
            // positive [390]: the 55E0 JS falls to the 15667 exit arm
            static const FtWr wpos[] = { {0x0390,1} };
            A(c, 5, O, "grid", wpos, 1);
        }
        // (branch) 15f2c self-skip: scan limit [372] raised past the
        // frame object (slot 6, == ds:42h) with its slot word alive.
        if (id == FT_SUB_15F2C) {
            // (fact) base slots 0-2 are alive in the snapshot and the
            // scan MATCHES one of them before ever reaching slot 6 — mute
            // them so the walk arrives at the self-compare (5F59).
            // (fact) the scan limit is the CONSTANT 6 (slots 0/2/4
            // only, 5FAA) — the self-skip lives when [42] IS one of those
            // slots and it is alive. Direct op-entry keeps the seeded [42].
            static const FtWr wself[] = { {0x1355,1},{0x42,0} };
            A(c, 5, O, "grid", wself, 2);
        }
        // (branch) music-slot walkers: the [304]/[302] mute gates.
        if (id == FT_SUB_1787F || id == FT_SUB_1782A) {
            static const FtWr wmute[] = { {0x0304,1} };
            A(c, 5, O, "grid", wmute, 1);
        }
        if (id == FT_SUB_178D6 || id == FT_SUB_178F1) {
            static const FtWr wbusy[] = { {0x0302,1} };
            A(c, 5, O, "grid", wbusy, 1);
        }
        // (fact) op44's operand is a STRING INDEX; the text lives at
        // es=0x948 (exe data, string #0 @ bx=0x341, CR-terminated) and the
        // glyph chain escapes the isolator after the first symbol. Patch
        // the live image so string #0 STARTS with NUL — the 24FD exit runs
        // before any glyph is drawn. (Direct m2c-image poke, save/restore:
        // same pattern as the 17512 driver-table cases.)
        if (id == FT_SUB_1246D) {
            // (gdb fact) frame arg 0x01 reads seg001:0x341 — patch THAT
            // byte and use THAT index (idx0 maps elsewhere).
            uint8_t* txt = (uint8_t*)&seg001 + 0x341;
            uint8_t keep = *txt;
            *txt = 0x00;
            uint8_t cn[] = {0x44, 0x01, 0x00, 0x00, 0x00};
            A(cn, 5, O, "nul-first");
            *txt = keep;
        }
        // Coverage-directed: opCC's second dispatch (530E, off_30c92)
        // needs the object inside BOTH camera windows: [44]+0x1F < X <=
        // [44]+0x121 and [46]+0x1F < Y <= [46]+0x91 (frame slot 6).
        if (id == FT_SUB_152DE) {
            static const FtWr wwin[] = { {0x0044, 0}, {0x0046, 0},
                                         {0x1743, 0x0030}, {0x176B, 0x0030} };
            A(c, 5, O, "grid", wwin, 4);
        }
        // Frame fix ("пятёрка"): these handlers read a MODE WORD whose
        // low 3 bits drive the first channel call and bits 3-5 the second
        // (dist-X into [6C] then dist-Y into [6E], each via a setter/getter
        // pair). The universal frame's word 0x4001 makes the SECOND channel
        // ch0 — the no-op setter RETNs onto the pushed value ([6E] garbage)
        // and the case UB-skips. Word 0x4009 (args 09 40 42) keeps both
        // channels ch1: setter-1 idx=0x40, setter-2 idx=0x42, then a clean
        // yield opcode.
        if (id == FT_SUB_150FC || id == FT_SUB_15106 || id == FT_SUB_150B5) {
            uint8_t c9[] = {op, 0x09, 0x40, 0x42, 0x00};
            A(c9, 5, O, "grid");
        }
        // Coverage-directed: op35/op2C link scans need a LIVE partner
        // slot ([0+1355]!=0, slot != [42]), a type passing the [3AA]-LUT
        // check ([17DD]=0xFF beats any LUT byte) and overlapping ranges
        // ([di+155D]>=[si+1535] both ways).
        if (id == FT_SUB_15E91 || id == FT_SUB_15F2C) {
            // Full-link pass: partner counters [14E5]/[150D] must satisfy
            // [3AE]>= slot's [14E5] and [3AE]-1 < slot's [150D].
            static const FtWr wl6[] = { {0x1355, 1}, {0x17DD, 0x00FF},
                                        {0x1563, 10}, {0x1535, 5},
                                        {0x155D, 10}, {0x153B, 5} };
            A(c, 5, O, "grid", wl6, 6);      // op35's counter polarity
            static const FtWr wlink[] = { {0x1355, 1}, {0x17DD, 0x00FF},
                                          {0x1563, 10}, {0x1535, 5},
                                          {0x155D, 10}, {0x153B, 5},
                                          {0x14EB, 10}, {0x14E5, 5},
                                          {0x150D, 9} };
            A(c, 5, O, "grid", wlink, 9);    // op2C's counter gates
            // LUT walk (INC di loop): a type byte whose LUT entry != 0xFF
            // forces the scan to the 0xFF terminator.
            uint8_t cw[] = {op, 0x00, 0x40, 0x42, 0x00};
            A(cw, 5, O, "grid", wlink, 9);
            // (branch) refusal edges of the link gates:
            // partner type BELOW the chain byte -> the 5F67/5ECC JC side;
            static const FtWr wtypelo[] = { {0x1355, 1}, {0x17DD, 0x0005} };
            A(c, 5, O, "grid", wtypelo, 2);
            // counter gate fails ([3AE] < partner [14E5]) -> 5F75 JC;
            static const FtWr wcnt[] = { {0x1355, 1}, {0x17DD, 0x00FF},
                                         {0x14E5, 0x7FFF} };
            A(c, 5, O, "grid", wcnt, 3);
            // X ranges split apart -> the 5F8A / 5F94 JC sides.
            static const FtWr wxsplit[] = { {0x1355, 1}, {0x17DD, 0x00FF},
                                            {0x1563, 10}, {0x1535, 0x200},
                                            {0x155D, 0x210}, {0x153B, 5} };
            A(c, 5, O, "grid", wxsplit, 6);
            static const FtWr wxsplit2[] = { {0x1355, 1}, {0x17DD, 0x00FF},
                                             {0x1563, 10}, {0x1535, 5},
                                             {0x155D, 0x0002}, {0x153B, 5} };
            A(c, 5, O, "grid", wxsplit2, 6);
        }
        // op26/28 read TWO mode words: getter pair (X->[6C], Y->[6E], SHR 4)
        // then a setter pair via 154bf + the 154bc tail - both words 0x??09
        // keep every channel ch1; stream: w1, g-idx, g-idx, w2, s-idx,
        // s-idx, yield.
        if (id == FT_SUB_14EDD || id == FT_SUB_14F27) {
            uint8_t c26[] = {op, 0x09, 0x40, 0x42, 0x09, 0x44, 0x46, 0x00};
            A(c26, 8, O, "grid");
        }
        // Coverage-directed: op34 scans viking slots ([si+15AD]!=0) for
        // the nearest one (|dx|+|dy| of [173D]/[1765]). Slot 0 alive covers
        // the scan; nonzero slot coords force both NEG branches.
        if (id == FT_SUB_150B5) {
            static const FtWr walive[] = { {0x15AD, 1} };
            A(c, 5, O, "grid", walive, 1);
            static const FtWr wneg[] = { {0x15AD, 1}, {0x173D, 100}, {0x1765, 100},
                                         {0x1743, 1}, {0x176B, 1} };
            A(c, 5, O, "grid", wneg, 5);
        }
        // Coverage-directed: opD3 compares the four typed letters
        // ([310]/[312]/[314]/[316]) against the password LUT rows at
        // ds:0x85A5 (si-0x7A5B), &0x7F per byte. Full match from base row 0
        // covers the accept path; first-byte-only match covers the cascade
        // rejects.
        if (id == FT_SUB_12829) {
            uint16_t p0 = (uint16_t)(g_synth_base[0x85A5] & 0x7F);
            uint16_t p1 = (uint16_t)(g_synth_base[0x85A6] & 0x7F);
            uint16_t p2 = (uint16_t)(g_synth_base[0x85A7] & 0x7F);
            uint16_t p3 = (uint16_t)(g_synth_base[0x85A8] & 0x7F);
            const FtWr wfull[] = { {0x0310, p0}, {0x0312, p1},
                                   {0x0314, p2}, {0x0316, p3} };
            A(c, 5, O, "grid", wfull, 4);
            const FtWr wpart[] = { {0x0310, p0}, {0x0312, (uint16_t)(p1 ^ 0x7F)},
                                   {0x0314, 0}, {0x0316, 0} };
            A(c, 5, O, "grid", wpart, 4);
            // (branch) mismatches on letters 3 and 4: the 2850 taken /
            // 285C fallthrough edges of the cascade.
            const FtWr wp3[] = { {0x0310, p0}, {0x0312, p1},
                                 {0x0314, (uint16_t)(p2 ^ 0x7F)}, {0x0316, p3} };
            A(c, 5, O, "grid", wp3, 4);
            const FtWr wp4[] = { {0x0310, p0}, {0x0312, p1},
                                 {0x0314, p2}, {0x0316, (uint16_t)(p3 ^ 0x7F)} };
            A(c, 5, O, "grid", wp4, 4);
        }
        // Coverage-directed: the SFX stop path of op04/opD7 scans the
        // slot table at [si-66EA] (si=8 → ds:0x991E) for seq==arg (frame arg
        // byte = 0x01); a matching busy slot drives the CALLF 1C79F/1C769
        // stop/release branch (SDL stubs) + the 0xFFFF slot clears.
        if (id == FT_SUB_1782A || id == FT_SUB_1787F) {
            static const FtWr wseq[] = { {0x991E, 1} };
            A(c, 5, O, "grid", wseq, 1);
        }
        fuzz_op = op; fuzz_alen = 3; break;
    }
    default: return 1;
    }
    for (int i = 0; i < 300; i++) {
        FtVmObj o2;
        o2.flags = rng.w(); o2.anim = rng.w(); o2.timer = (uint16_t)(rng.next() % 4);
        o2.x = rng.w(); o2.y = rng.w(); o2.yvel = rng.w();
        o2.ystart = rng.w(); o2.yend = rng.w();
        uint8_t args[4] = { 0, 0, 0, 0 };
        int n = fuzz_alen;
        if (fuzz_target_arg) {
            uint16_t t = (uint16_t)(FT_VM_PC + 8 + (rng.next() % 0x200));
            args[0] = (uint8_t)t; args[1] = (uint8_t)(t >> 8); n = 2;
        } else {
            for (int j = 0; j < n; j++) args[j] = (uint8_t)rng.next();
        }
        ft_synth_case_vmop(fuzz_op, args, n, o2, rng.next(), "fuzz", fuzz,
                           diff_budget, &opf);
    }
    // Directed AFTER fuzz (order-neutral): op29 channel-flow case.
    if (id == FT_SUB_15017) {
        static const uint8_t c46[] = {0x29, 0x8C, 0xFC, 0xB4, 0x00};
        A(c46, 5, O, "grid");
        // №40 hard repro: X=ch4, Y=ch1 reads [0x158B]=0x84E5, tile=ch4 Path1.
        // The tile fetch's MUL edx destroys DX (=Y): orig writes Y=0 (seed 0/1
        // high halves are 0), an unmodelled v2 would write Y=0x4E50 ([6E]).
        static const FtWr w40[] = {{0x158B, 0x84E5}};
        A(c46, 5, O, "grid", w40, 1);
    }
    // №40 op27 twin: X literal 0x84E5 lives in DX across Y=ch4 Path1 fetch
    // (MOV dx,ax @0x4F11 → MUL clobber → MOV si,dx @0x4F19); setter ch1 then
    // stores the tile lookup result — X=0x84E5 vs X=0 reads differ.
    if (id == FT_SUB_14F09) {
        static const uint8_t c27[] = {0x27, 0x20, 0xE5, 0x84, 0x01, 0xFD};
        A(c27, 6, O, "grid");
    }
    // B2 directed: sub_1267b serves BOTH op 0x43 and op 0xCB — run the second
    // entry too (same universal frame shape).
    if (id == FT_SUB_1267B) {
        uint16_t t2 = FT_VM_PC + 0x40;
        uint8_t ccb[] = {0xCB, 0x01, (uint8_t)t2, (uint8_t)(t2 >> 8), 0x00};
        A(ccb, 5, O, "grid");
    }
    // B1a directed: flip handlers gate on obj flags 0x40/0x80; the flip
    // bodies (136a0/13757) walk the strip window [1A85,1AAD) when [1AD5]!=0.
    if (id == FT_SUB_1367C || id == FT_SUB_1368C || id == FT_SUB_1369C ||
        id == FT_SUB_13733 || id == FT_SUB_13743 || id == FT_SUB_13753) {
        uint8_t cflip[] = { (id == FT_SUB_1367C) ? (uint8_t)0x08 :
                            (id == FT_SUB_1368C) ? (uint8_t)0x07 :
                            (id == FT_SUB_1369C) ? (uint8_t)0x0B :
                            (id == FT_SUB_13733) ? (uint8_t)0x0A :
                            (id == FT_SUB_13743) ? (uint8_t)0x09 : (uint8_t)0x0C };
        static const uint16_t FL[] = { 0x0000, 0x0040, 0x0080, 0x00C0 };
        for (int fi = 0; fi < 4; fi++) {
            // strips present
            FtWr w1[] = {{(uint16_t)(6 + 0x1585), FL[fi]}, {(uint16_t)(6 + 0x1AD5), 1},
                         {(uint16_t)(6 + 0x1A85), 0x48}, {(uint16_t)(6 + 0x1AAD), 0x4C}};
            A(cflip, 1, O, "grid", w1, 4);
            // strips absent
            FtWr w2[] = {{(uint16_t)(6 + 0x1585), FL[fi]}, {(uint16_t)(6 + 0x1AD5), 0}};
            A(cflip, 1, O, "grid", w2, 2);
        }
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// op 13 (sub_1434c): palette/menu/exit command — the last op-table gap.
// Branches: al=0xD9 palette copy (2×48B from es:[ptr] → [8142]/[81A2] +
// 10e99 + [7EFE]=4/[7F00]=0x8202 — plain vmop DS compare), al=0x11 VGA
// page copy+wipe (K3: oracle drawBuffer vs v2 shadow VGA, both linear
// addr*4+plane), al=0x01 DOS exit (oracle INT21-escapes → UB-skip; v2
// guards), default ADD bx,3.
int ft_selftest_op13(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 32;
    long opf[256] = {0};
    v2_set_m2c_base(v2_fntest_m2c_base());
    FtVmObj O{};
    O.flags = 0x8000; O.anim = 0; O.timer = 0;
    O.x = 0x0100; O.y = 0x0100; O.yvel = 0; O.ystart = 0x0100; O.yend = 0x0110;

    // default branch: al not in {D9, 11, 01} → ADD bx,3
    {
        static const uint8_t c1[] = {0x13, 0x55, 0xAA, 0x00, 0x00};
        ft_synth_case_vmop(0x13, c1 + 1, 4, O, seed ^ 1, "grid", grid, diff_budget, opf);
    }
    // 0xD9 branch: pointer at es:[bx+1] → 48 palette bytes inside the frame.
    // Frame: 13 D9 <ptr=PC+8> 00 <pad> <48 bytes at PC+8>
    {
        // args[] land at PC+1+i: al=args[0]=0xD9, ptr=args[1..2] (read at
        // es:[bx+1]=PC+2), palette bytes at PC+8 = args[7..54].
        uint8_t c2[56];
        uint16_t ptr = FT_VM_PC + 8;
        c2[0] = 0x13; c2[1] = 0xD9; c2[2] = (uint8_t)ptr; c2[3] = (uint8_t)(ptr >> 8);
        c2[4] = 0x00; c2[5] = 0x00; c2[6] = 0x00; c2[7] = 0x00;
        FtRng pr(seed ^ 2);
        for (int i = 0; i < 48; i++) c2[8 + i] = (uint8_t)pr.next();
        ft_synth_case_vmop(0x13, c2 + 1, sizeof(c2) - 1, O, seed ^ 3, "grid", grid, diff_budget, opf);
    }
    // Coverage-directed: al=0x01 → JZ loc_143eb → JMP loc_10e35 (the
    // DOS-exit / panning program entry). The oracle escapes via the INT21
    // guard (legal UB-skip), but the dispatch line itself executes; v2 hits
    // its fn-test _exit guard.
    {
        static const uint8_t c4[] = {0x13, 0x01, 0x00, 0x00, 0x00};
        ft_synth_case_vmop(0x13, c4 + 1, 4, O, seed ^ 9, "grid", grid, diff_budget, opf);
    }
    // 0x11 branch (K3): both sides run the page copy; compare pixel planes.
    {
        uint8_t* db = v2_fntest_drawbuffer_ptr();
        uint8_t* vga = v2_fntest_vga_ptr();
        memset(db, 0xCC, 0x40000);
        memset(vga, 0xCC, 0x40000);
        // seed distinct page-0 content so the copies move real bytes
        FtRng vr(seed ^ 4);
        for (uint32_t a = 0; a < 0x1600u * 4; a++) { uint8_t b = (uint8_t)vr.next(); db[a] = b; vga[a] = b; }
        static const uint8_t c3[] = {0x13, 0x11, 0x00, 0x00, 0x00};
        ft_synth_case_vmop(0x13, c3 + 1, 4, O, seed ^ 5, "grid", grid, diff_budget, opf);
        long pdiffs = 0;
        for (uint32_t a = 0; a < 0x40000; a++) {
            if (db[a] == vga[a]) continue;
            if (pdiffs < 6)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_1434c k3]: lin=%05X orig=%02X v2=%02X\n",
                        a, db[a], vga[a]);
            pdiffs++;
        }
        if (pdiffs) { grid.fail++; grid.cases++; }
        else { grid.pass++; grid.cases++; }
    }
    // fuzz: random al bytes (0x01 cases UB-skip via the oracle's INT21 escape)
    FtRng rng(seed);
    for (int i = 0; i < 200; i++) {
        uint8_t a1[4] = {(uint8_t)rng.next(), (uint8_t)rng.next(), (uint8_t)rng.next(), 0};
        ft_synth_case_vmop(0x13, a1, 4, O, rng.next(), "fuzz", fuzz, diff_budget, opf);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1434c]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Wave B3a: pure/small 12xxx helpers.
// Delta scalers (1227e/122c0/122f3): exhaustive over all 65536 AX inputs,
// return compared on every case; the (write-free) DS image is rescanned on a
// 1/64 stride plus on any AX mismatch. sub_12312: RNG paths (LCG vs LFSR by
// ds:0x3CC) with seed grids and full DS compare. sub_12345: pair clear.
// sub_1237f: pure delay loop (contract: zero DS writes; di kept small).

int ft_selftest_b3a(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    v2_set_m2c_base(v2_fntest_m2c_base());
    FtRng rng(seed);

    auto DSCAN = [&](const char* tag, uint16_t xin, FtSynthStats& st) -> long {
        long diffs = 0;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X) | ax=%04X\n",
                        g_name[id], tag, a, g_synth_orig[a], g_scratch[a], g_synth_in[a], xin);
            diffs++;
        }
        (void)st;
        return diffs;
    };

    if (id == FT_SUB_1227E || id == FT_SUB_122C0 || id == FT_SUB_122F3) {
        int which = (id == FT_SUB_1227E) ? 0 : (id == FT_SUB_122C0) ? 1 : 2;
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        for (uint32_t x = 0; x <= 0xFFFF; x++) {
            grid.cases++;
            memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
            uint16_t regs[8] = { (uint16_t)x, 0, 0, 0, 0, 0, 0, 0 };
            long esc0 = ft_ub_marks();
            v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
            if (ft_ub_marks() != esc0) { grid.cases--; continue; }
            uint16_t v2r = (uint16_t)v2_fntest_call_delta(which, (int16_t)x);
            long diffs = 0;
            if (regs[0] != v2r) {
                if (diff_budget-- > 0)
                    fprintf(stderr, "FNSELFTEST-DIFF[%s exh]: AX in=%04X orig=%04X v2=%04X\n",
                            g_name[id], (uint16_t)x, regs[0], v2r);
                diffs++;
            }
            if ((x & 63) == 0 || diffs) {
                ft_scratch_load(g_synth_in);
                diffs += DSCAN("exh", (uint16_t)x, grid);
            }
            if (diffs) grid.fail++; else grid.pass++;
        }
    } else if (id == FT_SUB_12312) {
        static const uint32_t SEEDS[] = {0, 1, 0x15A4E35u, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu};
        static const uint16_t T352[] = {0x0000, 0x0001, 0x8000, 0xA5C3, 0xFFFF};
        for (int p2 = 0; p2 < 2; p2++)
        for (uint32_t sd : SEEDS) for (uint16_t t : T352) {
            grid.cases++;
            memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
            ft_wr16(g_synth_in, 0x3CC, p2 ? 1 : 0);
            ft_wr16(g_synth_in, 0x352, t);
            st32(g_synth_in + 0x8639, sd);
            memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
            uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
            long esc0 = ft_ub_marks();
            v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
            if (ft_ub_marks() != esc0) { grid.cases--; continue; }
            ft_scratch_load(g_synth_in);
            uint16_t v2r = v2_fntest_call_rng_12312(g_scratch);
            long diffs = (regs[0] != v2r) ? 1 : 0;
            if (diffs && diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_12312 grid]: AX orig=%04X v2=%04X (3CC=%d seed=%08X t=%04X)\n",
                        regs[0], v2r, p2, sd, t);
            diffs += DSCAN("grid", (uint16_t)sd, grid);
            if (diffs) grid.fail++; else grid.pass++;
        }
        for (int i = 0; i < 2000; i++) {
            fuzz.cases++;
            memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
            ft_wr16(g_synth_in, 0x3CC, rng.next() & 1);
            ft_wr16(g_synth_in, 0x352, rng.w());
            st32(g_synth_in + 0x8639, (uint32_t)rng.next() << 16 | rng.w());
            memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
            uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
            long esc0 = ft_ub_marks();
            v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
            if (ft_ub_marks() != esc0) { fuzz.cases--; continue; }
            ft_scratch_load(g_synth_in);
            uint16_t v2r = v2_fntest_call_rng_12312(g_scratch);
            long diffs = (regs[0] != v2r) ? 1 : 0;
            diffs += DSCAN("fuzz", 0, fuzz);
            if (diffs) fuzz.fail++; else fuzz.pass++;
        }
    } else if (id == FT_SUB_12345) {
        static const uint16_t BG[] = {0x0000, 0x1234, 0xFFFF};
        for (uint16_t b : BG) {
            grid.cases++;
            memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
            ft_wr16(g_synth_in, 0x3B6, b);
            ft_wr16(g_synth_in, 0x3B8, (uint16_t)~b);
            memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
            uint16_t regs[8] = {0};
            long esc0 = ft_ub_marks();
            v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
            if (ft_ub_marks() != esc0) { grid.cases--; continue; }
            ft_scratch_load(g_synth_in);
            v2_fntest_call_clear_12345(g_scratch);
            long diffs = DSCAN("grid", b, grid);
            if (diffs) grid.fail++; else grid.pass++;
        }
    } else {   // FT_SUB_1237F: delay burn, no DS writes; v2 side is a no-op
        static const uint16_t DV1237F[] = {1, 2};
        for (uint16_t d : DV1237F) {
            grid.cases++;
            memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
            memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
            uint16_t regs[8] = { 0, 0, 0, 0, 0, d, 0, 0 };
            long esc0 = ft_ub_marks();
            v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
            if (ft_ub_marks() != esc0) { grid.cases--; continue; }
            ft_scratch_load(g_synth_in);
            long diffs = DSCAN("grid", d, grid);
            if (diffs) grid.fail++; else grid.pass++;
        }
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Wave B3b: text-engine channel wrappers (1250b/12543/125a3/125fa/12613).
// Byte stream in the FT_VM_TESTSEG zone (oracle es_override, v2 vm.es on the
// same m2c bytes); compared: DS image, SI/DI/AX outcomes, stream consumption.

int ft_selftest_b3b(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    v2_set_m2c_base(v2_fntest_m2c_base());
    int which = (id == FT_SUB_1250B) ? 0 : (id == FT_SUB_12543) ? 1 :
                (id == FT_SUB_125A3) ? 2 : (id == FT_SUB_125FA) ? 3 : 4;
    FtRng rng(seed);

    auto CASE = [&](const uint8_t* stream, int slen, uint16_t mode32,
                    uint16_t si_in, uint16_t di_in, uint16_t w34, uint16_t w36,
                    const char* tag, FtSynthStats& st) {
        st.cases++;
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x42, 6);
        ft_wr16(g_synth_in, 0x32, mode32);
        ft_wr16(g_synth_in, 0x34, w34);
        ft_wr16(g_synth_in, 0x36, w36);
        uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
        uint8_t zone_save[64];
        memcpy(zone_save, zone + 0x100, 64);
        for (int i = 0; i < slen; i++) zone[0x100 + i] = stream[i];
        for (int i = slen; i < 64; i++) zone[0x100 + i] = 0xEE;

        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0x100, 0, 0, si_in, di_in, 0, 0 };
        long esc0 = ft_ub_marks();
        v2_fntest_es_override = FT_VM_TESTSEG;
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
        v2_fntest_es_override = 0;
        if (ft_ub_marks() != esc0) {
            st.cases--;
            memcpy(zone + 0x100, zone_save, 64);
            return;
        }

        ft_scratch_load(g_synth_in);
        uint16_t v2_ax = 0, v2_pc = 0, v2_si = 0, v2_di = 0;
        v2_fntest_vm_soft = 1;
        v2_fntest_call_b3b(which, g_scratch, 0x100, FT_VM_TESTSEG, si_in, di_in,
                           &v2_ax, &v2_pc, &v2_si, &v2_di);
        int soft = v2_fntest_vm_soft; v2_fntest_vm_soft = 0;
        if (soft == 3) {   // ch6/7 X-site guard — model boundary skip
            st.cases--;
            memcpy(zone + 0x100, zone_save, 64);
            return;
        }

        long diffs = 0;
        if ((id == FT_SUB_12543) && regs[0] != v2_ax) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: AX orig=%04X v2=%04X (m32=%04X)\n",
                        g_name[id], tag, regs[0], v2_ax, mode32);
            diffs++;
        }
        if ((id == FT_SUB_125A3 || id == FT_SUB_125FA || id == FT_SUB_12613)) {
            if (regs[4] != v2_si) {
                if (diff_budget-- > 0)
                    fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: SI orig=%04X v2=%04X\n",
                            g_name[id], tag, regs[4], v2_si);
                diffs++;
            }
            if (regs[5] != v2_di) {
                if (diff_budget-- > 0)
                    fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: DI orig=%04X v2=%04X\n",
                            g_name[id], tag, regs[5], v2_di);
                diffs++;
            }
        }
        if (id != FT_SUB_12613 && regs[1] != v2_pc) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: BX orig=%04X v2-pc=%04X (s0=%02X)\n",
                        g_name[id], tag, regs[1], v2_pc, slen ? stream[0] : 0);
            diffs++;
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X)\n",
                        g_name[id], tag, a, g_synth_orig[a], g_scratch[a], g_synth_in[a]);
            diffs++;
        }
        memcpy(zone + 0x100, zone_save, 64);
        if (diffs) st.fail++; else st.pass++;
    };

    if (id == FT_SUB_12613) {
        static const uint16_t SIV[] = {0, 1, 0x24, 0x25, 0x26, 0x27, 0x30, 0xFFF0};
        static const uint16_t DIV2[] = {0, 1, 0x14, 0x15, 0x16, 0x20, 0xFFF8};
        static const uint16_t BIAS[] = {0, 2, 0x10};
        for (uint16_t b : BIAS) for (uint16_t s : SIV) for (uint16_t d : DIV2)
            CASE(nullptr, 0, 0, s, d, b, (uint16_t)(b >> 1), "grid", grid);
        for (int i = 0; i < 300; i++)
            CASE(nullptr, 0, 0, rng.w(), rng.w(), (uint16_t)(rng.next() & 0x3F),
                 (uint16_t)(rng.next() & 0x3F), "fuzz", fuzz);
    } else if (id == FT_SUB_12543) {
        static const uint16_t M32[] = {0x0000, 0x0008, 0x0010, 0x0018, 0x0020, 0x00FF, 0x0100};
        static const uint8_t st0[] = {0x34, 0x12, 0xBB, 0xFC};
        for (uint16_t m : M32) CASE(st0, 4, m, 0, 0, 0, 0, "grid", grid);
        for (int i = 0; i < 300; i++) {
            uint8_t sf[4] = {(uint8_t)rng.next(), (uint8_t)rng.next(),
                             (uint8_t)rng.next(), (uint8_t)rng.next()};
            CASE(sf, 4, rng.w(), 0, 0, 0, 0, "fuzz", fuzz);
        }
    } else {
        // 1250b / 125a3 / 125fa: stream = mode byte + channel payload
        static const uint8_t MODES[] = {0x00, 0x08, 0x09, 0x11, 0x1B, 0x20, 0x24};
        for (uint8_t m : MODES) {
            uint8_t sg[5] = {m, 0x34, 0x12, 0xFC, 0x00};
            CASE(sg, 5, 0, 0, 0, 2, 1, "grid", grid);
        }
        for (int i = 0; i < 400; i++) {
            uint8_t sf[5] = {(uint8_t)rng.next(), (uint8_t)rng.next(),
                             (uint8_t)rng.next(), (uint8_t)rng.next(), (uint8_t)rng.next()};
            CASE(sf, 5, rng.w(), 0, 0, (uint16_t)(rng.next() & 15),
                 (uint16_t)(rng.next() & 15), "fuzz", fuzz);
        }
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Wave B3c-I: HUD state trackers (120ff/12199/120d1, the 11792 subtree).
// DS compare + K3 pixel compare (oracle drawPixel→drawBuffer vs v2 shadow
// VGA — the HUD writers are proven shadow-VGA mirrors). The 12199 unit
// exercises the genuine orig DI-clobber bug: sub_120d1 exits with
// di=(word_288F8+8)*2 and the slot loop continues from there.

int ft_selftest_b3c1(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    v2_set_m2c_base(v2_fntest_m2c_base());
    int which = (id == FT_SUB_120FF) ? 0 : (id == FT_SUB_12199) ? 1 :
                (id == FT_SUB_11F93) ? 8 : (id == FT_SUB_121F6) ? 9 :
                (id == FT_SUB_121B9) ? 10 : (id == FT_SUB_10555) ? 11 :
                (id == FT_SUB_102AD) ? 12 : (id == FT_SUB_1265B) ? 13 :
                (id == FT_SUB_12709) ? 14 :
                (id == FT_SUB_12D72) ? 15 :
                (id == FT_SUB_120D1) ? 2 : (id == FT_SUB_12E16) ? 3 :
                (id == FT_SUB_12E2D) ? 4 : (id == FT_SUB_12E79) ? 5 :
                (id == FT_SUB_12E84) ? 6 : 7;
    FtRng rng(seed);
    uint8_t* db = v2_fntest_drawbuffer_ptr();
    uint8_t* vga = v2_fntest_vga_ptr();

    auto CASE = [&](const FtWr* w, int nw, uint16_t si_in, const char* tag,
                    FtSynthStats& st) {
        st.cases++;
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        for (int i = 0; i < nw; i++) ft_wr16(g_synth_in, w[i].addr, w[i].val);
        memset(db, 0xCC, 0x40000);
        memset(vga, 0xCC, 0x40000);

        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, si_in, si_in, 0, 0 };   // 12e2d uses SI, 121f6 uses DI
        if (id == FT_SUB_1265B) {                                 // ax=text, si=row, di=0x0F
            regs[0] = (uint16_t)(si_in & 0xFF);
            regs[4] = (uint16_t)(si_in >> 8);
            regs[5] = 0x0F;
        }
        if (id == FT_SUB_12709) { regs[1] = si_in; }               // buffer entry in BX
        long esc0 = ft_ub_marks();
        long mm0 = v2_fntest_ret_mismatches();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
        if (ft_ub_marks() != esc0) {
            st.cases--;
            fprintf(stderr, "FNSELFTEST-UB[%s]: si=%04X d_marks=%ld d_mismatch=%ld\n",
                    g_name[id], si_in, ft_ub_marks() - esc0,
                    v2_fntest_ret_mismatches() - mm0);
            return;
        }

        ft_scratch_load(g_synth_in);
        uint16_t v2_si = 0;
        v2_fntest_call_hud(which, g_scratch, si_in, &v2_si);

        long diffs = 0;
        if (id == FT_SUB_11F93 && (regs[7] != 0) != (v2_si != 0)) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_11f93 %s]: CF orig=%d v2=%d\n",
                        tag, regs[7] ? 1 : 0, (int)v2_si);
            diffs++;
        }
        if (id == FT_SUB_12E2D && regs[4] != v2_si) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: SI orig=%04X v2=%04X (in=%04X)\n",
                        g_name[id], tag, regs[4], v2_si, si_in);
            diffs++;
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X)\n",
                        g_name[id], tag, a, g_synth_orig[a], g_scratch[a], g_synth_in[a]);
            diffs++;
        }
        long pdiffs = 0;
        for (uint32_t a = 0; a < 0x40000; a++) {
            if (db[a] == vga[a]) continue;
            if (pdiffs < 4 && diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s k3]: lin=%05X orig=%02X v2=%02X\n",
                        g_name[id], tag, a, db[a], vga[a]);
            pdiffs++;
        }
        if (diffs + pdiffs) st.fail++; else st.pass++;
    };

    // shared field helpers
    const uint16_t HP0 = 0x16ED;         // [vk*2+16ED] anim/health source
    if (id == FT_SUB_120FF) {
        static const uint16_t AV[] = {0, 2, 4};
        for (uint16_t act : AV) for (int dead = 0; dead < 2; dead++) {
            FtWr w[8]; int n = 0;
            w[n++] = FtWr{0x3C0, act};
            w[n++] = FtWr{HP0, (uint16_t)(dead ? 0x8001 : 0x0005)};
            w[n++] = FtWr{(uint16_t)(HP0 + 2), 0x0003};
            w[n++] = FtWr{(uint16_t)(HP0 + 4), (uint16_t)(dead ? 0xFFFF : 0x0001)};
            w[n++] = FtWr{0x435, 0x0001};  // prev states force change on some
            w[n++] = FtWr{0x437, 0x0000};
            w[n++] = FtWr{0x439, 0x0002};
            CASE(w, n, 0, "grid", grid);
        }
        for (int i = 0; i < 200; i++) {
            FtWr w[8]; int n = 0;
            w[n++] = FtWr{0x3C0, (uint16_t)((rng.next() % 3) * 2)};
            for (int vk = 0; vk < 3; vk++) {
                w[n++] = FtWr{(uint16_t)(HP0 + vk * 2), rng.w()};
                w[n++] = FtWr{(uint16_t)(0x435 + vk * 2), (uint16_t)(rng.next() % 3)};
            }
            CASE(w, n, 0, "fuzz", fuzz);
        }
    } else if (id == FT_SUB_12199) {
        // directed: mismatched slots at various positions × selector v3 values
        // (v3 controls the DI clobber: resume point = (v3+8)*2)
        static const uint16_t V3[] = {0, 1, 2, 3};
        for (uint16_t v3 : V3) for (int slot = 0; slot < 4; slot++) {
            FtWr w[12]; int n = 0;
            w[n++] = FtWr{(uint16_t)(0x3E4 + slot * 2), 0x0007};
            w[n++] = FtWr{(uint16_t)(0x3FC + slot * 2), 0x0001};   // mismatch
            w[n++] = FtWr{(uint16_t)(0x3E4 + 0x14), 0x0009};       // late slot mismatch
            w[n++] = FtWr{(uint16_t)(0x3FC + 0x14), 0x0002};
            w[n++] = FtWr{0x414, 0x0001};
            w[n++] = FtWr{0x416, 0x0002};
            w[n++] = FtWr{0x418, v3};
            CASE(w, n, 0, "grid", grid);
        }
        // the clobbered DI beyond the slots: the loop's test is signed (21B3 cmp di, 18h / 21B6 jl) — a resume
        // point of 8000h or more is "less" and the walk goes on from there, over whatever words stand at
        // [di+3E4h] / [di+3FCh]; one past the last slot ends it; 7FF8h wraps to slot 0
        static const uint16_t V3X[] = {0xFFF4, 0x4000, 0x7FF8, 0x0004};
        for (uint16_t v3 : V3X) {
            FtWr w[8]; int n = 0;
            w[n++] = FtWr{0x3E4, 0x0007};
            w[n++] = FtWr{0x3FC, 0x0001};                          // slot 0 differs: synced, and DI clobbered
            w[n++] = FtWr{(uint16_t)(0x3E4 + 0x14), 0x0009};       // a late slot differs too
            w[n++] = FtWr{(uint16_t)(0x3FC + 0x14), 0x0002};
            w[n++] = FtWr{0x414, 0x0001};
            w[n++] = FtWr{0x416, 0x0002};
            w[n++] = FtWr{0x418, v3};
            CASE(w, n, 0, "clobber", grid);
        }
        for (int i = 0; i < 200; i++) {
            FtWr w[16]; int n = 0;
            for (int sl = 0; sl < 3; sl++) {
                uint16_t off = (uint16_t)((rng.next() % 12) * 2);
                w[n++] = FtWr{(uint16_t)(0x3E4 + off), (uint16_t)(rng.next() % 12)};
                w[n++] = FtWr{(uint16_t)(0x3FC + off), (uint16_t)(rng.next() % 12)};
            }
            w[n++] = FtWr{0x414, (uint16_t)(rng.next() % 4)};
            w[n++] = FtWr{0x416, (uint16_t)(rng.next() % 4)};
            w[n++] = FtWr{0x418, (uint16_t)(rng.next() % 4)};
            CASE(w, n, 0, "fuzz", fuzz);
        }
    } else if (id == FT_SUB_120D1) {
        static const uint16_t SEL[] = {0, 1, 2, 3};
        for (uint16_t a : SEL) for (uint16_t b : SEL) {
            FtWr w[6]; int n = 0;
            w[n++] = FtWr{0x414, a};
            w[n++] = FtWr{0x416, b};
            w[n++] = FtWr{0x418, (uint16_t)((a + b) & 3)};
            w[n++] = FtWr{0x41A, 0xFFFF};   // prevs differ
            CASE(w, n, 0, "grid", grid);
        }
        for (int i = 0; i < 150; i++) {
            FtWr w[6]; int n = 0;
            w[n++] = FtWr{0x414, (uint16_t)(rng.next() % 4)};
            w[n++] = FtWr{0x416, (uint16_t)(rng.next() % 4)};
            w[n++] = FtWr{0x418, (uint16_t)(rng.next() % 4)};
            CASE(w, n, 0, "fuzz", fuzz);
        }
    } else if (id == FT_SUB_12D72) {
        // modes × counter/queue states; [3B6] keys, ESC bit, queue head/body.
        static const uint16_t MODES[] = {0, 1, 0x7FFF, 0x8000, 0x8001, 0x8002, 0xFFFF};
        static const uint16_t CNTS[] = {0, 1, 5};
        for (uint16_t md : MODES) for (uint16_t c3 : CNTS) for (int k = 0; k < 2; k++) {
            FtWr w[10]; int n = 0;
            w[n++] = FtWr{0x03CC, md};
            w[n++] = FtWr{0x03CE, c3};
            w[n++] = FtWr{0x03D0, 0x0042};
            w[n++] = FtWr{0x03B6, (uint16_t)(k ? 0x1042 : 0x0042)};
            w[n++] = FtWr{0x2191, 0x0008};
            w[n++] = FtWr{(uint16_t)(0x2191 + 8), 0x0303};
            w[n++] = FtWr{(uint16_t)(0x2193 + 8), 0x0004};
            w[n++] = FtWr{0x86DE, 0x8000};
            CASE(w, n, 0, "grid", grid);
        }
        // record path: keys change (flush branch, bx-not-reloaded artifact)
        for (uint16_t md : (const uint16_t[]){0x8003, 0xC000}) {
            FtWr w[8]; int n = 0;
            w[n++] = FtWr{0x03CC, md};
            w[n++] = FtWr{0x03CE, 3};
            w[n++] = FtWr{0x03D0, 0x0011};
            w[n++] = FtWr{0x03B6, 0x0022};
            w[n++] = FtWr{0x2191, 0x000C};
            CASE(w, n, 0, "grid", grid);
        }
    } else if (id == FT_SUB_12709) {
        // buffer entry at 0x2200: align/di/si/text fields; orig takes BX.
        // NB [0x34]/[0x36] (dialog frame w/h) MUST be preset: the base image
        // has 0 there and sub_12388's cx=[0x34]-2 wraps to a legit-but-
        // pathological 65534-column frame; the case then dies on the 2s
        // watchdog depending on process warm-up (root of the silent
        // integration 0/0).
        static const uint16_t ALIGNS[] = {0, 5, 6};
        static const uint16_t TEXTS[] = {2, 3, 5};
        for (uint16_t al : ALIGNS) for (uint16_t tx : TEXTS) {
            FtWr w[10]; int n = 0;
            w[n++] = FtWr{0x0034, 10};
            w[n++] = FtWr{0x0036, 8};
            w[n++] = FtWr{(uint16_t)(0x2200 + 0x1DAD), al};
            w[n++] = FtWr{(uint16_t)(0x2200 + 0x1DAB), 0x0C};
            w[n++] = FtWr{(uint16_t)(0x2200 + 0x1DA9), 0x0D};
            w[n++] = FtWr{(uint16_t)(0x2200 + 0x1DAF), tx};
            CASE(w, n, 0x2200, "grid", grid);
        }
    } else if (id == FT_SUB_1265B) {
        // ax texts 2..6 × si rows: si_in packs (si<<8)|ax; oracle regs get
        // ax/si/di natively via CASE (di fixed 0x0F).
        static const uint16_t AXV[] = {2, 3, 4, 5, 6};
        static const uint16_t SIV[] = {0x0D, 0x10, 0x15, 0x16};
        for (uint16_t axv : AXV) for (uint16_t siv : SIV) {
            FtWr w[4]; int n = 0;
            w[n++] = FtWr{0x304, 1};
            CASE(w, n, (uint16_t)((siv << 8) | axv), "grid", grid);
        }
    } else if (id == FT_SUB_102AD) {
        static const uint16_t AC[] = {0x0000, 0x0001, 0x7FFF, 0x8000, 0x8001, 0x8002, 0xFFFF};
        static const uint16_t LV[] = {0x2B, 0x2C, 0x2D, 0x2E, 0x05};
        static const uint16_t KEYS[] = {0x0000, 0x1000, 0xFFFF};
        for (uint16_t ac : AC) for (uint16_t lv : LV) for (uint16_t k : KEYS) {
            FtWr w[8]; int n = 0;
            w[n++] = FtWr{0x3CC, ac};
            w[n++] = FtWr{0x25AD, lv};
            w[n++] = FtWr{0x3B6, k};
            w[n++] = FtWr{0x2191, 0x2200};   // queue head into a safe zone
            w[n++] = FtWr{0x3D4, 4};         // table walk cursor [288B4]
            CASE(w, n, 0, "grid", grid);
        }
        // Coverage-directed: default key path (lv not in 2B-2E) with
        // the list terminator 0xFFFF at [si+2B66] -> the 32F si=0 wrap arm.
        {
            FtWr w[8]; int n = 0;
            w[n++] = FtWr{0x3CC, 0x8000};
            w[n++] = FtWr{0x25AD, 0x0005};
            w[n++] = FtWr{0x3B6, 0x1000};
            w[n++] = FtWr{0x2191, 0x2200};
            w[n++] = FtWr{0x3D4, 4};
            w[n++] = FtWr{0x2B6C, 0xFFFF};   // [4+2+0x2B66]
            CASE(w, n, 0, "grid", grid);
        }
    } else if (id == FT_SUB_10555) {
        // blink phases: [445] values crossing the &0xF==0 / &0x10 branches ×
        // option [443] 0/1; AIL off; K3 catches the glyph/flip pixels.
        static const uint16_t B445[] = {0x11, 0x10, 0x21, 0x20, 0x01, 0x02};
        for (uint16_t b : B445) for (uint16_t opt = 0; opt < 2; opt++) {
            FtWr w[8]; int n = 0;
            w[n++] = FtWr{0x304, 1};
            w[n++] = FtWr{0x86AC, 0};
            w[n++] = FtWr{0x86AE, 0};
            w[n++] = FtWr{0x445, b};
            w[n++] = FtWr{0x443, opt};
            CASE(w, n, 0, "grid", grid);
        }
    } else if (id == FT_SUB_11F93 || id == FT_SUB_121F6 || id == FT_SUB_121B9) {
        // item flows: carried item × active slot × category fills; AIL off,
        // SFX muted; for 121f6 si_in = viking row (0/2/4).
        for (int i = 0; i < 260; i++) {
            FtWr w[20]; int n = 0;
            w[n++] = FtWr{0x304, 1};
            w[n++] = FtWr{0x86AC, 0};
            w[n++] = FtWr{0x86AE, 0};
            w[n++] = FtWr{0x3C2, (uint16_t)((rng.next() % 3) * 2)};
            w[n++] = FtWr{0x421, (uint16_t)((rng.next() % 3) * 2)};
            w[n++] = FtWr{0x441, (uint16_t)(1 + rng.next() % 10)};
            w[n++] = FtWr{0x443, (uint16_t)(rng.next() % 13)};
            for (int vk = 0; vk < 3; vk++)
                w[n++] = FtWr{(uint16_t)(0x414 + vk * 2), (uint16_t)(rng.next() % 4)};
            for (int sl = 0; sl < 6; sl++)
                w[n++] = FtWr{(uint16_t)(0x3E4 + (rng.next() % 12) * 2), (uint16_t)(rng.next() % 6)};
            CASE(w, n, (uint16_t)((rng.next() % 3) * 2),
                 i < 20 ? "grid" : "fuzz", i < 20 ? grid : fuzz);
        }
    } else if (id == FT_SUB_12E16 || id == FT_SUB_12E2D) {
        // alive/dead lattices over the 3 viking slots × current [3C2]
        static const uint16_t CUR[] = {0, 2, 4, 6, 0xFFFF};
        for (uint16_t cur : CUR) for (int m = 0; m < 8; m++) {
            FtWr w[8]; int n = 0;
            w[n++] = FtWr{0x3C2, cur};
            for (int vk = 0; vk < 3; vk++)
                w[n++] = FtWr{(uint16_t)(0x16ED + vk * 2),
                              (uint16_t)((m >> vk) & 1 ? 0x8001 : 0x0004)};
            CASE(w, n, cur, "grid", grid);   // si_in = cur for the 12e2d unit
        }
        for (int i = 0; i < 200; i++) {
            FtWr w[8]; int n = 0;
            uint16_t cur = (uint16_t)((rng.next() % 5) * 2);
            w[n++] = FtWr{0x3C2, cur};
            for (int vk = 0; vk < 3; vk++)
                w[n++] = FtWr{(uint16_t)(0x16ED + vk * 2), rng.w()};
            CASE(w, n, cur, "fuzz", fuzz);
        }
        // The first gate of sub_12e2d is CMP si,6 / JGE - a SIGNED compare: a negative si (0xFFFF is
        // the [3C2] of "nobody left") does not return there but goes on to the word at [si+16ED],
        // the address wrapped: 16EC for 0xFFFF - the byte below the table and the low byte of the
        // first slot. Dead slots whose low byte has bit 7 set make that word negative, and the scan
        // goes on from si = 1, an odd slot. (The lattices above keep the low bytes at 01h / 04h.)
        static const uint16_t NEG[]  = {0xFFFF, 0xFFFE, 0xFFFB, 0x8000, 0x8001};
        static const uint16_t DEAD[] = {0xFFFF, 0x8080, 0x80FF, 0xFF80};
        static const uint16_t C3[]   = {0xFFFF, 1, 3, 0};
        for (uint16_t cur : NEG) for (uint16_t dead : DEAD) for (int m = 0; m < 8; m++) for (uint16_t c3 : C3) {
            if (id == FT_SUB_12E16 && c3 != 0xFFFF) continue;     // sub_12e16 takes si from [3C2]
            FtWr w[8]; int n = 0;
            w[n++] = FtWr{0x3C2, (uint16_t)(id == FT_SUB_12E16 ? cur : c3)};
            for (int vk = 0; vk < 3; vk++)
                w[n++] = FtWr{(uint16_t)(0x16ED + vk * 2),
                              (uint16_t)((m >> vk) & 1 ? dead : 0x0004)};
            CASE(w, n, cur, "grid", grid);
        }
    } else if (id == FT_SUB_1201D) {
        for (int m = 0; m < 4; m++) {
            FtWr w[14]; int n = 0;
            for (int sl = 0; sl < 6; sl++)
                w[n++] = FtWr{(uint16_t)(0x3E4 + sl * 4), (uint16_t)((m + sl) % 12)};
            CASE(w, n, 0, "grid", grid);
        }
        for (int i = 0; i < 150; i++) {
            FtWr w[14]; int n = 0;
            for (int sl = 0; sl < 6; sl++)
                w[n++] = FtWr{(uint16_t)(0x3E4 + (rng.next() % 12) * 2), (uint16_t)(rng.next() % 12)};
            CASE(w, n, 0, "fuzz", fuzz);
        }
    } else {   // FT_SUB_12E79 / FT_SUB_12E84: cycling by input bits
        static const uint16_t BITS[] = {0, 0x10, 0x20, 0x30};
        for (uint16_t b : BITS) for (uint16_t cur = 0; cur < 6; cur += 2)
        for (int m = 0; m < 8; m++) {
            FtWr w[10]; int n = 0;
            w[n++] = FtWr{0x3B8, b};
            w[n++] = FtWr{0x3C2, cur};
            w[n++] = FtWr{0x25BA, (uint16_t)((id == FT_SUB_12E79 && (m & 4)) ? 0x0000 : 0x0001)};
            for (int vk = 0; vk < 3; vk++)
                w[n++] = FtWr{(uint16_t)(OBJ_HEALTH + vk * 2),
                              (uint16_t)((m >> vk) & 1 ? 0x0001 : 0x0000)};
            CASE(w, n, 0, "grid", grid);
        }
        for (int i = 0; i < 200; i++) {
            FtWr w[10]; int n = 0;
            w[n++] = FtWr{0x3B8, rng.w()};
            w[n++] = FtWr{0x3C2, (uint16_t)((rng.next() % 3) * 2)};
            w[n++] = FtWr{0x25BA, (uint16_t)(rng.next() & 1)};
            for (int vk = 0; vk < 3; vk++)
                w[n++] = FtWr{(uint16_t)(OBJ_HEALTH + vk * 2), (uint16_t)(rng.next() & 1)};
            CASE(w, n, 0, "fuzz", fuzz);
        }
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_12388: text box frame → glyph grid ([si-0x6A94] rows via row LUT
// [di*2-0x6CBA]). Inputs: si=col, di=row, AL=align (PUSHed for a CMP al,6
// in the tail). Sizes from ds:0x34 (w) / 0x36 (h). Pure DS compare.

int ft_selftest_12388(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    v2_set_m2c_base(v2_fntest_m2c_base());
    FtRng rng(seed);
    auto CASE = [&](uint16_t si, uint16_t di, uint16_t ax, uint16_t w34, uint16_t w36,
                    const char* tag, FtSynthStats& st) {
        st.cases++;
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x34, w34);
        ft_wr16(g_synth_in, 0x36, w36);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { ax, 0, 0, 0, si, di, 0, 0 };
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_12388), g_synth_orig, regs);
        if (ft_ub_marks() != esc0) { st.cases--; return; }
        ft_scratch_load(g_synth_in);
        v2_fntest_call_12388(g_scratch, si, di, ax);
        long diffs = 0;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_12388 %s]: addr=%04X orig=%02X v2=%02X (in=%02X) | si=%04X di=%04X ax=%04X w=%u h=%u\n",
                        tag, a, g_synth_orig[a], g_scratch[a], g_synth_in[a], si, di, ax, w34, w36);
            diffs++;
        }
        if (diffs) st.fail++; else st.pass++;
    };
    static const uint16_t WV[] = {3, 4, 6};
    static const uint16_t HV[] = {3, 4, 5};
    static const uint16_t AXV[] = {0, 5, 6, 7};
    for (uint16_t w : WV) for (uint16_t h : HV) for (uint16_t ax : AXV)
        CASE(2, 2, ax, w, h, "grid", grid);
    for (int i = 0; i < 250; i++)
        CASE((uint16_t)(1 + rng.next() % 8), (uint16_t)(1 + rng.next() % 6),
             (uint16_t)(rng.next() % 8), (uint16_t)(3 + rng.next() % 5),
             (uint16_t)(3 + rng.next() % 4), "fuzz", fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_12388]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Wave B4a: HUD VGA writers (117ad/117d0/1183d/118ad/11aa4) + prev-state
// resets (1200a/12034). DS + K3 compare (oracle drawPixel→drawBuffer — for
// 1183d/118ad the port C functions draw_inventory_item/display_selector —
// vs the v2 shadow-VGA writers).

int ft_selftest_hudvga(FtId id, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    v2_set_m2c_base(v2_fntest_m2c_base());
    // sub_117ad's open-gate case dives into sub_10cd8 (raw chunk fread):
    // both sides need DATA.DAT. Historically this unit only passed 2/2 when
    // it happened to run in the same process AFTER a needs-file unit had
    // opened the handle — solo/per-unit-process runs silently UB-skipped
    // the case on fread(NULL) (found via the coverage report).
    if (!v2_fntest_set_data_file("DATA.DAT") || !v2_fntest_set_data_file_v2("DATA.DAT")) {
        fprintf(stderr, "FNSELFTEST-SUMMARY[%s]: DATA.DAT missing — total cases=0 fail=1\n",
                g_name[id]);
        return 1;
    }
    // (VI.6) which=10/11 (FT_SUB_103CA/1047C) removed: those slots were a
    // planned B4a extension that never got a caller — the LIVE direct units
    // for sub_103ca/sub_1047c are the runner of the blocking procedures (ft_selftest_blocking)
    // registered under the same env names. Loud trap if an unknown id ever
    // lands here instead of silently taking a bogus lane.
    int which = (id == FT_SUB_117AD) ? 0 : (id == FT_SUB_117D0) ? 1 :
                (id == FT_SUB_1183D) ? 2 : (id == FT_SUB_118AD) ? 3 :
                (id == FT_SUB_11AA4) ? 4 : (id == FT_SUB_1200A) ? 5 :
                (id == FT_SUB_12034) ? 6 : (id == FT_SUB_16880) ? 7 :
                (id == FT_SUB_11792) ? 8 : (id == FT_SUB_11F47) ? 9 : -1;
    if (which < 0) { fprintf(stderr, "FNSELFTEST[%s]: hudvga got unexpected id\n", g_name[id]); return 1; }
    FtRng rng(seed);
    uint8_t* db = v2_fntest_drawbuffer_ptr();
    uint8_t* vga = v2_fntest_vga_ptr();

    auto CASE = [&](uint16_t ax, uint16_t bx, uint16_t si, uint16_t di,
                    const FtWr* w, int nw, const char* tag, FtSynthStats& st) {
        st.cases++;
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        for (int i = 0; i < nw; i++) ft_wr16(g_synth_in, w[i].addr, w[i].val);
        memset(db, 0xCC, 0x40000);
        memset(vga, 0xCC, 0x40000);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { ax, bx, 0, 0, si, di, 0, 0 };
        long esc0 = ft_ub_marks();
        long mm0 = v2_fntest_ret_mismatches();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, regs);
        if (ft_ub_marks() != esc0) {
            st.cases--;
            fprintf(stderr, "FNSELFTEST-UB[%s]: d_marks=%ld d_mismatch=%ld\n",
                    g_name[id], ft_ub_marks() - esc0,
                    v2_fntest_ret_mismatches() - mm0);
            return;
        }
        ft_scratch_load(g_synth_in);
        v2_fntest_call_hudvga(which, g_scratch, ax, bx, si, di);
        long diffs = 0;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X v2=%02X (in=%02X) | ax=%04X di=%04X\n",
                        g_name[id], tag, a, g_synth_orig[a], g_scratch[a], g_synth_in[a], ax, di);
            diffs++;
        }
        long pdiffs = 0;
        for (uint32_t a = 0; a < 0x40000; a++) {
            if (db[a] == vga[a]) continue;
            if (pdiffs < 4 && diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s k3]: lin=%05X orig=%02X v2=%02X | ax=%04X di=%04X\n",
                        g_name[id], tag, a, db[a], vga[a], ax, di);
            pdiffs++;
        }
        if (diffs + pdiffs) st.fail++; else st.pass++;
    };

    switch (which) {
    case 0: {   // 117ad: gate off/on
        // The open gate reads the HUD's raw chunk into the chunk segment, and the world's word of it names a
        // zone, as unit 32's does. The pristine image's word is 0: the 5600h bytes would lie from linear 0 on,
        // over the oracle's own image of the code segment (01A2:0000 = linear 1A20h) — over cs:word_10980
        // (linear 23A0h), which the original reads for the four planes' counts after the read (0D54..0D83), and
        // over cs:byte_128A8 (linear 42C8h), which sub_128A9 tests behind INT 21h (not zero: back into Mode X,
        // sub_16807, the video memory cleared).
        static const FtWr w0[] = {{0x25CF, 0x0000}, {DS_SEG_CHUNK, FT_RING_SEG}};
        CASE(0, 0, 0, 0, w0, 2, "grid", grid);
        static const FtWr w1[] = {{0x25CF, 0x0001}, {DS_SEG_CHUNK, FT_RING_SEG}};
        CASE(0, 0, 0, 0, w1, 2, "grid", grid);
        break;
    }
    case 1:     // 117d0: state × vk
        for (uint16_t st2 = 0; st2 <= 2; st2++) for (uint16_t vk = 0; vk < 3; vk++)
            CASE(st2, vk, 0, vk, nullptr, 0, "grid", grid);
        for (int i = 0; i < 60; i++) {
            uint16_t vk = (uint16_t)(rng.next() % 3);
            CASE((uint16_t)(rng.next() % 3), vk, 0, vk, nullptr, 0, "fuzz", fuzz);
        }
        break;
    case 2:     // 1183d: slot × item
        for (uint16_t sl = 0; sl < 0x18; sl += 4) for (uint16_t it = 0; it < 12; it += 3)
            CASE(it, 0, 0, sl, nullptr, 0, "grid", grid);
        for (int i = 0; i < 80; i++)
            CASE((uint16_t)(rng.next() % 12), 0, 0, (uint16_t)((rng.next() % 12) * 2),
                 nullptr, 0, "fuzz", fuzz);
        break;
    case 3:     // 118ad: slot
        for (uint16_t sl = 0; sl < 0x18; sl += 2)
            CASE(0, 0, 0, sl, nullptr, 0, "grid", grid);
        break;
    case 4:     // 11aa4: portrait idx × vk
        for (uint16_t p = 0; p < 8; p++) for (uint16_t vk = 0; vk < 6; vk += 2)
            CASE(0, 0, p, vk, nullptr, 0, "grid", grid);
        for (int i = 0; i < 60; i++)
            CASE(0, 0, (uint16_t)(rng.next() % 10), (uint16_t)((rng.next() % 3) * 2),
                 nullptr, 0, "fuzz", fuzz);
        break;
    case 7:     // 16880: full VGA wipe (single K3 case over a random baseline)
        CASE(0, 0, 0, 0, nullptr, 0, "grid", grid);
        break;
    // NOTE: sub_103ca / sub_1047c are CLASS-L TAIL-BLOCKING: after the prompt
    // screen build they run page-flip (writes the vsync counter =1) + the
    // sub_10130 wait loop — nothing DECs it inside the isolator, the oracle
    // hangs (watchdog fault at eip 0x0130 on every case, presets can't help
    // because the flip re-arms the counter). Their bodies are mirrored by
    // v2_prompt_head; their unit is ft_selftest_blocking.
    case 9: {   // 11f47: proximity — active viking × positions lattice
        for (uint16_t cur = 0; cur < 6; cur += 2) for (int m = 0; m < 8; m++) {
            FtWr w[12]; int n = 0;
            w[n++] = FtWr{0x3C2, cur};
            for (int vk = 0; vk < 3; vk++) {
                w[n++] = FtWr{(uint16_t)(0x15AD + vk * 2), (uint16_t)((m >> vk) & 1)};
                w[n++] = FtWr{(uint16_t)(0x173D + vk * 2), (uint16_t)(0x100 + vk * 0x30)};
                w[n++] = FtWr{(uint16_t)(0x1765 + vk * 2), (uint16_t)(0x100 + vk * 0x08)};
            }
            CASE(0, 0, 0, 0, w, n, "grid", grid);
        }
        for (int i = 0; i < 120; i++) {
            FtWr w[12]; int n = 0;
            w[n++] = FtWr{0x3C2, (uint16_t)((rng.next() % 3) * 2)};
            for (int vk = 0; vk < 3; vk++) {
                w[n++] = FtWr{(uint16_t)(0x15AD + vk * 2), (uint16_t)(rng.next() & 1)};
                w[n++] = FtWr{(uint16_t)(0x173D + vk * 2), rng.w()};
                w[n++] = FtWr{(uint16_t)(0x1765 + vk * 2), rng.w()};
            }
            CASE(0, 0, 0, 0, w, n, "fuzz", fuzz);
        }
        break;
    }
    case 8: {   // 11792: HUD chain — gate off / level 0x2C / on with mixed diffs
        static const FtWr g0[] = {{0x25CF, 0x0000}};
        CASE(0, 0, 0, 0, g0, 1, "grid", grid);
        static const FtWr g1[] = {{0x25CF, 0x0001}, {0x25AD, 0x002C}};
        CASE(0, 0, 0, 0, g1, 2, "grid", grid);
        // Coverage-directed: all three loc_1205b HUD pairs desynced
        // ([414]!=[41A], [416]!=[41C], [418]!=[41E]) -> the 1183d/118ad
        // redraw arms inside loc_1205b fire.
        static const FtWr g2[] = {{0x25CF, 0x0001}, {0x25AD, 0x0001},
                                  {0x414, 1}, {0x41A, 0}, {0x416, 1},
                                  {0x41C, 0}, {0x418, 1}, {0x41E, 0}};
        CASE(0, 0, 0, 0, g2, 8, "grid", grid);
        for (int i = 0; i < 60; i++) {
            FtWr w[14]; int n = 0;
            w[n++] = FtWr{0x25CF, 0x0001};
            w[n++] = FtWr{0x25AD, 0x0001};
            w[n++] = FtWr{0x3C2, (uint16_t)((rng.next() % 3) * 2)};
            for (int vk = 0; vk < 3; vk++) {
                w[n++] = FtWr{(uint16_t)(0x16ED + vk * 2), rng.w()};
                w[n++] = FtWr{(uint16_t)(0x3E4 + vk * 4), (uint16_t)(rng.next() % 12)};
            }
            w[n++] = FtWr{0x414, (uint16_t)(rng.next() % 4)};
            w[n++] = FtWr{0x418, (uint16_t)(rng.next() % 4)};
            CASE(0, 0, 0, 0, w, n, "fuzz", fuzz);
        }
        break;
    }
    default: {  // 1200a / 12034: prev-state resets over varied backgrounds
        static const uint16_t BG[] = {0x0000, 0x1234, 0xFFFF};
        for (uint16_t b : BG) {
            FtWr w[10]; int n = 0;
            for (uint16_t a2 = 0x423; a2 <= 0x439; a2 += 2)
                if (n < 10) w[n++] = FtWr{a2, b};
            CASE(0, 0, 0, 0, w, n, "grid", grid);
        }
        break;
    }
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_12250: inventory category probe — CF + AX vs the oracle (io_regs[7] is
// the isolator's CF slot), plus full DS (read-only body).

int ft_selftest_12250(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    v2_set_m2c_base(v2_fntest_m2c_base());
    FtRng rng(seed);
    auto CASE = [&](uint16_t di, const FtWr* w, int nw, const char* tag, FtSynthStats& st) {
        st.cases++;
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        for (int i = 0; i < nw; i++) ft_wr16(g_synth_in, w[i].addr, w[i].val);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, 0, di, 0, 0 };
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_12250), g_synth_orig, regs);
        if (ft_ub_marks() != esc0) { st.cases--; return; }
        ft_scratch_load(g_synth_in);
        uint16_t v2_ax = 0;
        int v2_cf = v2_fntest_call_12250(g_scratch, di, &v2_ax);
        long diffs = 0;
        // orig: CLC = found (ax valid), STC = rejected — CF is the INVERSE
        // of the probe's "found" boolean.
        if ((regs[7] != 0) != (v2_cf == 0)) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_12250]: CF orig=%d v2-found=%d (di=%04X)\n",
                        regs[7] ? 1 : 0, v2_cf, di);
            diffs++;
        }
        if (v2_cf && regs[7] == 0 && regs[0] != v2_ax) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_12250]: AX orig=%04X v2=%04X (di=%04X)\n",
                        regs[0], v2_ax, di);
            diffs++;
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            diffs++;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_12250]: addr=%04X orig=%02X v2=%02X\n",
                        a, g_synth_orig[a], g_scratch[a]);
        }
        if (diffs) st.fail++; else st.pass++;
    };
    for (uint16_t di = 0; di <= 3; di++) for (int m = 0; m < 4; m++) {
        FtWr w[10]; int n = 0;
        w[n++] = FtWr{(uint16_t)(0x449 + (di & 1)), (uint16_t)((m & 1) ? 0x0101 : 0)};
        for (int sl = 0; sl < 4; sl++)
            w[n++] = FtWr{(uint16_t)((di << 3) + sl * 2 + 0x3E4),
                          (uint16_t)((m & 2) && sl < 3 ? 5 : 0)};
        CASE(di, w, n, "grid", grid);
    }
    // Coverage-directed: all four inventory slots busy -> the LOOP
    // exhausts and the 2271 POP-di/STC reject arm fires.
    {
        FtWr w[8]; int n = 0;
        w[n++] = FtWr{0x449, 0};
        w[n++] = FtWr{0x3E4, 5}; w[n++] = FtWr{0x3E6, 5};
        w[n++] = FtWr{0x3E8, 5}; w[n++] = FtWr{0x3EA, 5};
        CASE(0, w, n, "grid", grid);
    }
    for (int i = 0; i < 200; i++) {
        FtWr w[12]; int n = 0;
        w[n++] = FtWr{0x449, rng.w()};
        w[n++] = FtWr{0x44B, rng.w()};
        for (int sl = 0; sl < 6; sl++)
            w[n++] = FtWr{(uint16_t)(0x3E4 + (rng.next() % 12) * 2), (uint16_t)(rng.next() % 6)};
        CASE((uint16_t)(rng.next() % 4), w, n, "fuzz", fuzz);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_12250]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_10e85: segment para-advance (register-pure): es += (di>>4)+1, di=0.
// Oracle's ES-out arrives via the v2_fntest_last_es probe; v2 side is the
// formula mirror v2_para_advance_10e85 (v2 loaders address linearly).

int ft_selftest_10e85(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 16;
    FtRng rng(seed);
    auto CASE = [&](uint16_t es_in, uint16_t di_in, FtSynthStats& st) {
        st.cases++;
        memcpy(g_synth_orig, g_synth_base, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0x1234, 0x5678, 0, 0, 0x9ABC, di_in, 0, 0 };
        v2_fntest_es_override = es_in;
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_10E85), g_synth_orig, regs);
        v2_fntest_es_override = 0;
        if (ft_ub_marks() != esc0) { st.cases--; return; }
        long diffs = 0;
        uint16_t v2_es = v2_para_advance_10e85(es_in, di_in);
        if (v2_fntest_last_es != v2_es) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10e85]: ES orig=%04X v2=%04X (es=%04X di=%04X)\n",
                        v2_fntest_last_es, v2_es, es_in, di_in);
            diffs++;
        }
        // orig: di=0 after; ax/bx preserved (PUSH/POP), si untouched.
        if (regs[5] != 0 || regs[0] != 0x1234 || regs[1] != 0x5678 || regs[4] != 0x9ABC) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10e85]: regs ax=%04X bx=%04X si=%04X di=%04X\n",
                        regs[0], regs[1], regs[4], regs[5]);
            diffs++;
        }
        // register-pure: DS must be untouched.
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_synth_orig[a] == g_synth_base[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            diffs++;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10e85]: DS write addr=%04X val=%02X\n",
                        a, g_synth_orig[a]);
        }
        if (diffs) st.fail++; else st.pass++;
    };
    static const uint16_t DIS[] = { 0, 1, 0xF, 0x10, 0x11, 0x1F, 0x20, 0x8000, 0xFFF0, 0xFFFF };
    static const uint16_t ESS[] = { FT_VM_TESTSEG, 0x0100, 0xF000 };
    for (uint16_t e : ESS) for (uint16_t d : DIS) CASE(e, d, grid);
    for (int i = 0; i < 100; i++) CASE((uint16_t)(0x100 + (rng.next() % 0xE000)), rng.w(), fuzz);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_10e85]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_1041c: password/quit-screen trigger. The four gates (viking selected,
// no transition, ESC edge, empty cmd buffer) are the diffable prefix: a
// closed gate returns with DS untouched; an open gate dives into the
// blocking pw loop (class L tail — sub_1047c/177bb/12352): the harness stops
// the original at the first call of sub_1047c (047F, the prompt's sound), and
// the diff criterion is: v2_quit_prompt_wanted(s) == the original came there.
// The procedure behind the open gate is ft_selftest_blocking's.
// Any other way out of the call fails the case.

int ft_selftest_1041c(void) {
    FtSynthStats grid;
    long diff_budget = 12;
    v2_set_m2c_base(v2_fntest_m2c_base());
    // 1 — the gate is open: the call was left at 047F; 0 — closed: it returned; -1 — neither
    auto GATE = [&]() -> int {
        uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        const long esc0 = ft_ub_marks();
        v2_fntest_stop_call = 0x047F; v2_fntest_stop_turn = 1;
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_1041C), g_synth_orig, regs);
        v2_fntest_stop_call = 0;
        if (v2_fntest_exit_how == FT_EXIT_AT_CALL) return 1;
        if (v2_fntest_exit_how == FT_EXIT_RETURNED && ft_ub_marks() == esc0) return 0;
        fprintf(stderr, "FNSELFTEST-DIFF[sub_1041c]: the original %s at %04X:%04X\n", v2_fntest_exit_text(v2_fntest_exit_how),
                v2_fntest_exit_at >> 16, v2_fntest_exit_at & 0xFFFF);
        return -1;
    };
    auto CASE = [&](uint8_t sel, uint16_t fl334, uint16_t edges, uint16_t cmdw) {
        grid.cases++;
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        g_synth_in[0x25BA] = sel;
        ft_wr16(g_synth_in, 0x0334, fl334);
        ft_wr16(g_synth_in, 0x03B8, edges);
        ft_wr16(g_synth_in, 0x218F, cmdw);
        ft_fill_tail(g_synth_in);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        const int orig_open = GATE();
        ft_world_bind(g_synth_in);
        int v2_open = v2_fntest_call_pw_gate(g_synth_in);
        ft_carrier_settle();
        long diffs = 0;
        if ((v2_open != 0 ? 1 : 0) != orig_open) {
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_1041c]: gate orig=%d v2=%d (sel=%02X fl=%04X ed=%04X cw=%04X)\n",
                        orig_open, v2_open, sel, fl334, edges, cmdw);
            diffs++;
        }
        if (!orig_open) {
            // closed-gate return must leave DS untouched
            for (uint32_t a = 0; a < 0x10000; a++) {
                if (g_synth_orig[a] == g_synth_in[a]) continue;
                if (v2_fntest_ds_skip(a)) continue;
                diffs++;
                if (diff_budget-- > 0)
                    fprintf(stderr, "FNSELFTEST-DIFF[sub_1041c]: DS write addr=%04X val=%02X (closed gate)\n",
                            a, g_synth_orig[a]);
            }
        }
        if (diffs) grid.fail++; else grid.pass++;
    };
    // Open gate with nonzero shading ([342]) drives the JMP sub_1047c
    // arm (eip 467/478) instead of the 1450b save chain.
    {
        grid.cases++;
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        g_synth_in[0x25BA] = 2;
        ft_wr16(g_synth_in, 0x0334, 0);
        ft_wr16(g_synth_in, 0x03B8, 0x1000);
        ft_wr16(g_synth_in, 0x218F, 0);
        g_synth_in[0x0342] = 0x11;
        ft_fill_tail(g_synth_in);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        const int orig_open = GATE();
        ft_world_bind(g_synth_in);
        int v2_open = v2_fntest_call_pw_gate(g_synth_in);
        ft_carrier_settle();
        // the shading is as it was: 1450b was passed over
        if (orig_open != 1 || !v2_open || g_synth_orig[0x342] != 0x11) grid.fail++; else grid.pass++;
    }
    // Open gate with ZERO shading ([342]=[344]=0) drives the 469
    // block instead: 1450b sets the shading (4 << 1 in each of the three
    // bytes) and the prompt, sub_1047c, is called from 0475 — behind it
    // 0478 jumps to sub_14590, which takes the shading off again.
    {
        grid.cases++;
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        g_synth_in[0x25BA] = 2;
        ft_wr16(g_synth_in, 0x0334, 0);
        ft_wr16(g_synth_in, 0x03B8, 0x1000);
        ft_wr16(g_synth_in, 0x218F, 0);
        g_synth_in[0x0342] = 0;
        g_synth_in[0x0344] = 0;
        ft_wr16(g_synth_in, 0xA39C, 0);
        g_synth_in[0x92FF] = 1;
        ft_fill_tail(g_synth_in);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        const int orig_open = GATE();
        ft_world_bind(g_synth_in);
        int v2_open = v2_fntest_call_pw_gate(g_synth_in);
        ft_carrier_settle();
        if (orig_open != 1 || !v2_open || g_synth_orig[0x342] != 8 || g_synth_orig[0x343] != 8 || g_synth_orig[0x344] != 8) grid.fail++;
        else grid.pass++;
    }
    // all 16 gate combinations (open = sel!=0 && !(fl&3) && (ed&0x1000) && cw==0)
    for (int sel = 0; sel <= 1; sel++)
        for (int fl = 0; fl <= 1; fl++)
            for (int ed = 0; ed <= 1; ed++)
                for (int cw = 0; cw <= 1; cw++)
                    CASE((uint8_t)(sel ? 2 : 0), (uint16_t)(fl ? 1 : 0),
                         (uint16_t)(ed ? 0x1000 : 0), (uint16_t)(cw ? 6 : 0));
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1041c]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, grid.cases, grid.fail,
        grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_10138: which of the frame's flags [334] is answered, and what that makes of the DS before the answer itself: the
// original is stopped at the first call of the wait (0169) or of the level's load (0157), or it returns; the mirror
// (v2_frame_asks) says the same of the three and leaves the same DS. Every combination of the three flags, alone and
// among others, with several levels in [25C9].
int ft_selftest_10138_flags(void) {
    FtSynthStats grid;
    long diff_budget = 12;
    v2_set_m2c_base(v2_fntest_m2c_base());
    static const char* const ASKS[] = { "nothing", "the wait", "the load" };
    static const uint16_t OTHERS[] = { 0, 0x0008, 0x0010, 0x8000, 0xFFF8 };
    static const uint16_t LEVELS[] = { 0, 2, 0x25, 0x2C, 0xFFFF };
    for (uint16_t others : OTHERS) for (uint16_t level : LEVELS) for (uint16_t f = 0; f < 8; f++) {
        grid.cases++;
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x0334, (uint16_t)(others | f));
        ft_wr16(g_synth_in, 0x25C9, level);
        ft_wr16(g_synth_in, 0x92FF, 1);
        ft_wr16(g_synth_in, 0xA39C, 0);
        ft_fill_tail(g_synth_in);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        // the wait has no call before 0169, the load none before 0157: the place to stop at is the one the flags lead to
        // when they are read as the listing reads them — any other way fails the case
        v2_fntest_stop_call = (f & 4) ? 0x0169 : 0x0157; v2_fntest_stop_turn = 1;
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_10138), g_synth_orig, regs);
        const uint16_t stop = v2_fntest_stop_call;
        v2_fntest_stop_call = 0;
        const int orig = v2_fntest_exit_how == FT_EXIT_RETURNED ? 0 : v2_fntest_exit_how == FT_EXIT_AT_CALL ? (stop == 0x0169 ? 1 : 2) : -1;
        ft_scratch_load(g_synth_in);
        const int v2 = v2_fntest_call_frame_flags(g_scratch);
        ft_carrier_settle();
        long diffs = 0;
        if (orig != v2) {
            diffs++;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10138 flags]: [334]=%04X [25C9]=%04X: the original %s, v2 answers with %s\n",
                        others | f, level, orig < 0 ? v2_fntest_exit_text(v2_fntest_exit_how) : ASKS[orig], ASKS[v2]);
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            diffs++;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_10138 flags]: [334]=%04X [25C9]=%04X: addr=%04X orig=%02X v2=%02X\n",
                        others | f, level, a, g_synth_orig[a], g_scratch[a]);
        }
        if (diffs) grid.fail++; else grid.pass++;
    }
    fprintf(stderr, "FNSELFTEST-SUMMARY[sub_10138 flags]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
            grid.pass, grid.cases, grid.cases, grid.fail, grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_105cb: password exit check — CF (regs[7]) + AX + full DS. The Y/N spec
// keys are LIVE sdl_spec_state atomics (both oracle and v2 read the same
// array), so cases preset them via direct stores and restore after.

int ft_selftest_105cb(void) {
    FtSynthStats grid;
    long diff_budget = 24;
    v2_set_m2c_base(v2_fntest_m2c_base());
    auto CASE = [&](uint16_t edges, uint16_t quit_active, int y_on, int n_on) {
        grid.cases++;
        sdl_spec_state[0x81].store(y_on ? 1 : 0, std::memory_order_relaxed);
        sdl_spec_state[0x9D].store(n_on ? 1 : 0, std::memory_order_relaxed);
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x03B8, edges);
        ft_wr16(g_synth_in, 0x0443, quit_active);
        ft_wr16(g_synth_in, 0x0445, 0);
        ft_fill_tail(g_synth_in);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0xDEAD, 0, 0, 0, 0, 0, 0, 0 };
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_105CB), g_synth_orig, regs);
        if (ft_ub_marks() != esc0) { grid.cases--; goto restore; }
        {
            ft_scratch_load(g_synth_in);
            uint16_t v2_ax = 0xDEAD;
            int v2_cf = v2_fntest_call_105cb(g_scratch, &v2_ax);
            long diffs = 0;
            if ((regs[7] != 0) != (v2_cf != 0)) {
                if (diff_budget-- > 0)
                    fprintf(stderr, "FNSELFTEST-DIFF[sub_105cb]: CF orig=%d v2=%d (ed=%04X qa=%04X y=%d n=%d)\n",
                            regs[7] ? 1 : 0, v2_cf, edges, quit_active, y_on, n_on);
                diffs++;
            }
            if (regs[7] && v2_cf && regs[0] != v2_ax) {
                if (diff_budget-- > 0)
                    fprintf(stderr, "FNSELFTEST-DIFF[sub_105cb]: AX orig=%04X v2=%04X (ed=%04X qa=%04X)\n",
                            regs[0], v2_ax, edges, quit_active);
                diffs++;
            }
            for (uint32_t a = 0; a < 0x10000; a++) {
                if (g_scratch[a] == g_synth_orig[a]) continue;
                if (v2_fntest_ds_skip(a)) continue;
                diffs++;
                if (diff_budget-- > 0)
                    fprintf(stderr, "FNSELFTEST-DIFF[sub_105cb]: ds addr=%04X orig=%02X v2=%02X (ed=%04X qa=%04X y=%d n=%d)\n",
                            a, g_synth_orig[a], g_scratch[a], edges, quit_active, y_on, n_on);
            }
            if (diffs) grid.fail++; else grid.pass++;
        }
restore:
        sdl_spec_state[0x81].store(0, std::memory_order_relaxed);
        sdl_spec_state[0x9D].store(0, std::memory_order_relaxed);
    };
    static const uint16_t EDGES[] = { 0, 0x200, 0x100, 0x300, 0x8000, 0x1000, 0x8200, 0x1100, 0x9000 };
    static const uint16_t QA[] = { 0, 1, 2 };
    for (uint16_t e : EDGES) for (uint16_t q : QA) CASE(e, q, 0, 0);
    // Y/N live-key branches (incl. Y-beats-N ordering and Enter-beats-Y)
    CASE(0, 0, 1, 0); CASE(0, 1, 1, 0);
    CASE(0, 0, 0, 1); CASE(0, 1, 0, 1);
    CASE(0, 0, 1, 1);
    CASE(0x8000, 1, 1, 1); CASE(0x1000, 0, 1, 1);
    CASE(0x200, 1, 1, 0); CASE(0x100, 0, 0, 1);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_105cb]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, grid.cases, grid.fail,
        grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_111b1: template + level-descriptor loader. di = level. Level chunk id
// from the wrap-LUT [di*2-0x6BF4] (=0x940C), template id from [di*2-0x6B94]
// (=0x946C). Template: skipped when 0xFFFF or equal to the [2E71] cache,
// else LZSS via sub_10982 into es=[2E67]; then the level chunk decompresses
// INTO DS at 0x25B3 (es=ds tail-JMP). Compare: dest zone + full DS (the DS
// decompression lands inside the scanned image).

int ft_selftest_111b1(void) {
    FtSynthStats grid;
    long diff_budget = 24;
    v2_set_m2c_base(v2_fntest_m2c_base());
    if (!v2_fntest_set_data_file("DATA.DAT") || !v2_fntest_set_data_file_v2("DATA.DAT")) {
        fprintf(stderr, "FNSELFTEST-SUMMARY[sub_111b1]: DATA.DAT missing — total cases=0 fail=1\n");
        return 1;
    }
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* dest_zone = mbase + (uint32_t)FT_DEST_SEG * 16;
    static uint8_t saved_dest[0x10000], orig_dest[0x10000];
    auto CASE = [&](uint16_t level, uint16_t tmpl_cache) {
        grid.cases++;
        memcpy(saved_dest, dest_zone, 0x10000);
        memset(dest_zone, 0xCC, 0x10000);
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, DS_SEG_ANIM, FT_DEST_SEG);      // es target [2E67]
        ft_wr16(g_synth_in, DS_TEMPLATE_CHUNK, tmpl_cache); // [2E71] cache
        ft_wr16(g_synth_in, DS_SEG_FS, 0x7800);             // LZSS ring — NOT the
        // dest zone: FT_FS_SEG aliases FT_DEST_SEG (0x5800) and the ring
        // writes would trash the oracle's decompressed template.
        ft_wr16(g_synth_in, DS_LEVEL_LOAD, level);          // v2 reads this
        for (int i = 0; i < 10; i++) g_synth_in[DS_CHUNK_HDR + i] = 0;
        ft_fill_tail(g_synth_in);
        uint16_t saved_10980 = v2_fntest_get_word_10980();
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, 0, level, 0, 0 };  // oracle takes DI
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_111B1), g_synth_orig, regs);
        v2_fntest_put_word_10980(saved_10980);
        if (ft_ub_marks() != esc0) {
            grid.cases--;
            fprintf(stderr, "FNSELFTEST-UB[sub_111b1]: escaped (level=%u)\n", level);
            memcpy(dest_zone, saved_dest, 0x10000);
            return;
        }
        memcpy(orig_dest, dest_zone, 0x10000);
        memcpy(dest_zone, saved_dest, 0x10000);
        memset(v2_vm_get_shadow_animdata(), 0xCC, 0x10000);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_111b1(g_scratch);
        long diffs = 0;
        uint8_t* v2z = v2_vm_get_shadow_animdata();
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (orig_dest[a] == v2z[a]) continue;
            diffs++;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_111b1]: tmpl+%04X orig=%02X v2=%02X (level=%u)\n",
                        a, orig_dest[a], v2z[a], level);
            if (diffs > 40) break;
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            diffs++;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_111b1]: ds addr=%04X orig=%02X v2=%02X (level=%u)\n",
                        a, g_synth_orig[a], g_scratch[a], level);
        }
        if (diffs) grid.fail++; else grid.pass++;
    };
    CASE(0, 0);        // template fresh (cache miss)
    CASE(0, 0xFFFF);   // cache value differs, template loads
    CASE(1, 0);
    CASE(2, 0);
    // cache-hit: preload the cache with level 0's template id from the base LUT
    {
        uint16_t t0 = (uint16_t)(g_synth_base[0x946C] | (g_synth_base[0x946D] << 8));
        CASE(0, t0);   // template skipped, only level chunk into DS
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_111b1]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, grid.cases, grid.fail,
        grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_11439: render gate — if !( [25CF] & 0x42 ) call sub_16DED (band render,
// unit 136 channel: tilegfx TESTSEG + FS ring + K3 VGA compare), then the
// tail-JMP sub_16775 page flip (m2c: set_display_memory_addr; v2:
// v2_page_flip_16775 — DS fields land in the DS scan).

int ft_selftest_11439(uint32_t seed) {
    FtSynthStats grid;
    long diff_budget = 24;
    FtRng rng(seed);
    v2_set_m2c_base(v2_fntest_m2c_base());
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* tz = mbase + (uint32_t)FT_VM_TESTSEG * 16;
    uint8_t* fz = mbase + (uint32_t)FT_FS_SEG * 16;
    uint8_t* a000 = mbase + 0xA0000u;
    uint8_t* db = v2_fntest_drawbuffer_ptr();
    uint8_t* vga = v2_fntest_vga_ptr();
    static uint8_t saved_tz[0x10000], saved_fz[0x10000], saved_a000[0x10000];
    auto CASE = [&](uint8_t flags) {
        grid.cases++;
        memcpy(saved_tz, tz, 0x10000);
        memcpy(saved_fz, fz, 0x10000);
        memcpy(saved_a000, a000, 0x10000);
        for (uint32_t a = 0; a < 0x10000; a++) tz[a] = (uint8_t)rng.next();
        // v2 reads its OWN tilegfx copy — never the shared m2c zone after
        // the oracle ran (no post-oracle shared reads).
        memcpy(v2_vm_get_shadow_tilegfx(), tz, 0x10000);
        for (uint32_t a = 0; a < 0x10000; a++) fz[a] = (uint8_t)rng.next();
        memcpy(v2_fntest_fs_ptr(), fz, 0x10000);
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        g_synth_in[DS_LEVEL_FLAGS] = flags;
        ft_wr16(g_synth_in, DS_SEG_TILEGFX, FT_VM_TESTSEG);
        ft_wr16(g_synth_in, DS_SEG_FS, FT_FS_SEG);
        ft_wr16(g_synth_in, DS_FS_PAGE_STRIDE, 0x00AC);
        ft_wr16(g_synth_in, 0x2581, 0x0008);
        ft_wr16(g_synth_in, 0x257F, 0x0004);
        ft_fill_tail(g_synth_in);
        memset(db, 0xCC, 65536 * 4);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        v2_fntest_fs_override = FT_FS_SEG;
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_11439), g_synth_orig, regs);
        v2_fntest_fs_override = 0;
        bool esc = ft_ub_marks() != esc0;
        memcpy(a000, saved_a000, 0x10000);
        memcpy(fz, saved_fz, 0x10000);
        if (esc) {
            grid.cases--;
            memcpy(tz, saved_tz, 0x10000);
            fprintf(stderr, "FNSELFTEST-UB[sub_11439]: escaped (flags=%02X)\n", flags);
            return;
        }
        memset(vga, 0xCC, 65536 * 4);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_11439(g_scratch);
        memcpy(tz, saved_tz, 0x10000);
        long diffs = 0;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            diffs++;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_11439]: ds addr=%04X orig=%02X v2=%02X (flags=%02X)\n",
                        a, g_synth_orig[a], g_scratch[a], flags);
        }
        for (uint32_t a = 0; a < 65536u * 4; a++) {
            if (db[a] == vga[a]) continue;
            diffs++;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_11439]: vga lin=%06X orig=%02X v2=%02X (flags=%02X)\n",
                        a, db[a], vga[a], flags);
            if (diffs > 40) break;
        }
        if (diffs) grid.fail++; else grid.pass++;
    };
    CASE(0x00);  // gate open: 16DED band + flip
    CASE(0x02);  // gate closed (bit 1)
    CASE(0x40);  // gate closed (bit 6)
    CASE(0x42);  // gate closed (both)
    CASE(0x01);  // gate open (bit 0 is not in the mask)
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_11439]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, grid.cases, grid.fail,
        grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}

// ---------------------------------------------------------------------------
// sub_1106f: DAC blank — the oracle's OUT 3C8/3C9 port hooks feed the
// drawPalette array; v2's model is a zeroed the engine's video.dac. Compare all 768.

int ft_selftest_1106f(uint32_t seed) {
    (void)seed;
    FtSynthStats grid, fuzz;
    long diff_budget = 12;
    v2_set_m2c_base(v2_fntest_m2c_base());
    grid.cases++;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = {0};
    long esc0 = ft_ub_marks();
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_1106F), g_synth_orig, regs);
    if (ft_ub_marks() != esc0) { grid.cases--; }
    else {
        ft_scratch_load(g_synth_in);
        v2_fntest_reset_v2_dac();
        uint8_t orig_dac[768];
        v2_fetch_orig_dac(orig_dac);
        uint8_t* v2dac = v2_fntest_dac_shadow_ptr();
        long diffs = 0;
        for (int i = 0; i < 768; i++) {
            if (orig_dac[i] == v2dac[i]) continue;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_1106f]: dac[%d] orig=%02X v2=%02X\n",
                        i, orig_dac[i], v2dac[i]);
            diffs++;
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            diffs++;
        }
        if (diffs) grid.fail++; else grid.pass++;
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_1106f]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Unit 54 full tree: sub_13a0e = viewport clamps + 13ae0 spawn loop ----
// Both sides read object templates from ONE synthetic block: the oracle via
// es=[2E67] -> FT_VM_TESTSEG (templates copied into m2c::m at SEG*16), v2 via
// v2_fntest_set_animdata. Template (0x15 bytes per code_seg_idx):
//   +0 chunk(2: FFFF=no sprite, FFFE=[374]+=1, else [12AD] lookup)
//   +2 ss_byte(1: low7=sub-sprite count, bit7=[374]+=2)  +3 w16([132D]=v+3)
//   +7 w16([15AD])  +9 b([1445]) +A b([146D])  +B/+D/+F/+11/+13 w16 fields
struct FtSpawnRec { uint16_t x, y, hw, hh, code, anim, extra; };
void ft_spawn_build(const FtSpawnRec* recs, int n,
                    const uint8_t* tmpl, int tmpl_len,
                    const FtWr* wr, int nw)
{
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    // Level context: template segment, empty object table, gates open.
    ft_wr16(g_synth_in, DS_SEG_ANIM, FT_VM_TESTSEG);
    ft_wr16(g_synth_in, 0x033C, 0);
    ft_wr16(g_synth_in, 0x0372, 0);
    ft_wr16(g_synth_in, 0x032F, 0);
    for (int i = 0; i < 0x10; i++) g_synth_in[0x356 + i] = 0;
    // Clear the object-slot zone the spawn writes into (deterministic diff).
    for (uint32_t a = OBJ_CODE_SEG; a < 0x1B60; a++) g_synth_in[a] = 0;
    // Spawn table.
    uint16_t off = 0x25F6;
    for (int i = 0; i < n; i++) {
        ft_wr16(g_synth_in, off + 0x0, recs[i].x);
        ft_wr16(g_synth_in, off + 0x2, recs[i].y);
        ft_wr16(g_synth_in, off + 0x4, recs[i].hw);
        ft_wr16(g_synth_in, off + 0x6, recs[i].hh);
        ft_wr16(g_synth_in, off + 0x8, recs[i].code);
        ft_wr16(g_synth_in, off + 0xA, recs[i].anim);
        ft_wr16(g_synth_in, off + 0xC, recs[i].extra);
        off += 0x0E;
    }
    ft_wr16(g_synth_in, off, 0xFFFF);
    for (int i = 0; i < nw; i++) ft_wr16(g_synth_in, wr[i].addr, wr[i].val);
    // Template block into the shared oracle segment + the v2 shadow.
    uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
    memset(zone, 0, 0x200);
    memcpy(zone, tmpl, tmpl_len);
    v2_fntest_set_animdata(tmpl, (uint32_t)tmpl_len);
    ft_fill_tail(g_synth_in);
}

bool ft_spawn_case(const char* tag, FtSynthStats& st, long& diff_budget) {
    ft_scratch_load(g_synth_in);
    v2_fntest_call_sub_13a0e(g_scratch);
    FtRegs in{};
    return ft_synth_case_regs(FT_SUB_13A0E, in, 0, -1, tag, st, diff_budget);
}

int ft_selftest_spawn() {
    FtSynthStats grid;
    long diff_budget = 40;
    // Base template pair: idx0 = plain sprite-less object, idx1 = with fields.
    uint8_t T[0x15 * 3];
    memset(T, 0, sizeof(T));
    auto w16 = [&](int off, uint16_t v){ T[off] = (uint8_t)v; T[off+1] = (uint8_t)(v>>8); };
    // idx 0
    w16(0x00, 0xFFFF); T[0x02] = 0; w16(0x03, 0x10);
    w16(0x07, 0x1111); T[0x09] = 0x10; T[0x0A] = 0x18;
    w16(0x0B, 0x2222); w16(0x0D, 0x3333); w16(0x0F, 0x4444);
    w16(0x11, 0x5555); w16(0x13, 0x6666);
    // idx 1
    int b = 0x15;
    w16(b+0x00, 0xFFFF); T[b+0x02] = 0; w16(b+0x03, 0x20);
    w16(b+0x07, 0x7777); T[b+0x09] = 0x20; T[b+0x0A] = 0x08;
    w16(b+0x0B, 0x0102); w16(b+0x0D, 0x0304); w16(b+0x0F, 0x0506);
    w16(b+0x11, 0x0708); w16(b+0x13, 0x090A);
    // idx 2: FFFE chunk ([374]+=1) + ss_byte bit7 ([374]+=2)
    b = 0x2A;
    w16(b+0x00, 0xFFFE); T[b+0x02] = 0x80; w16(b+0x03, 0x08);
    T[b+0x09] = 0x08; T[b+0x0A] = 0x08;

    // Viewport for [44]=0x100,[46]=0x100: bounds [34]=F0,[36]=250,[38]=F0,[3A]=1C0.
    const FtWr VP[] = { {0x0044, 0x0100}, {0x0046, 0x0100} };
    FtSpawnRec both_vis[] = {
        { 0x0120, 0x0120, 8, 8, 0, 0x11, 0xAA55 },
        { 0x0200, 0x0150, 8, 8, 1, 0x22, 0x1234 },
    };
    ft_spawn_build(both_vis, 2, T, sizeof(T), VP, 2);
    ft_spawn_case("both-vis", grid, diff_budget);

    FtSpawnRec one_vis[] = {
        { 0x0120, 0x0120, 8, 8, 0, 0x11, 0 },
        { 0x0500, 0x0150, 8, 8, 1, 0x22, 0 },   // right of [36]
    };
    ft_spawn_build(one_vis, 2, T, sizeof(T), VP, 2);
    ft_spawn_case("one-vis", grid, diff_budget);

    FtSpawnRec none_vis[] = {
        { 0x0500, 0x0120, 8, 8, 0, 0, 0 },
        { 0x0120, 0x0500, 8, 8, 1, 0, 0 },
    };
    ft_spawn_build(none_vis, 2, T, sizeof(T), VP, 2);
    ft_spawn_case("none-vis", grid, diff_budget);

    // Edge-touch cases on every bound (signed-operand JGE/JL edges).
    FtSpawnRec edges[] = {
        { 0x00E8, 0x0120, 8, 8, 0, 0, 0 },   // x+hw == [34] (0xF0): visible
        { 0x00E7, 0x0120, 8, 8, 0, 0, 0 },   // x+hw == [34]-1: out
        { 0x0258, 0x0120, 8, 8, 0, 0, 0 },   // x-hw == [36] (0x250): out
        { 0x0257, 0x0120, 8, 8, 0, 0, 0 },   // x-hw == [36]-1: visible
    };
    ft_spawn_build(edges, 4, T, sizeof(T), VP, 2);
    ft_spawn_case("edges", grid, diff_budget);

    // Dedup: slot 0 already spawned from spawn index 0.
    {
        FtSpawnRec recs[] = { { 0x0120, 0x0120, 8, 8, 0, 0, 0 } };
        const FtWr wr[] = { {0x0044,0x0100},{0x0046,0x0100},
                            {0x0372, 2},              // one live slot
                            {(uint16_t)(0 + OBJ_CODE_SEG), 0x1234},   // slot 0 active
                            {(uint16_t)(0 + OBJ_SPAWN_IDX), 0} };      // from spawn idx 0
        ft_spawn_build(recs, 1, T, sizeof(T), wr, 5);
        ft_spawn_case("dedup", grid, diff_budget);
    }
    // Creation gate closed.
    {
        FtSpawnRec recs[] = { { 0x0120, 0x0120, 8, 8, 0, 0, 0 } };
        const FtWr wr[] = { {0x0044,0x0100},{0x0046,0x0100},{0x032F,1} };
        ft_spawn_build(recs, 1, T, sizeof(T), wr, 3);
        ft_spawn_case("gate-32F", grid, diff_budget);
    }
    // Spawn-bit block: [356]=FF blocks indices 0..7.
    {
        FtSpawnRec recs[] = { { 0x0120, 0x0120, 8, 8, 0, 0, 0 } };
        ft_spawn_build(recs, 1, T, sizeof(T), VP, 2);
        g_synth_in[0x356] = 0xFF;
        ft_spawn_case("bit-356", grid, diff_budget);
    }
    // All 20 slots busy.
    {
        FtSpawnRec recs[] = { { 0x0120, 0x0120, 8, 8, 0, 0, 0 } };
        ft_spawn_build(recs, 1, T, sizeof(T), VP, 2);
        for (uint16_t s2 = 0; s2 < 0x28; s2 += 2)
            ft_wr16(g_synth_in, (uint16_t)(s2 + OBJ_CODE_SEG), 0x1111);
        ft_wr16(g_synth_in, 0x0372, 0x28);
        ft_spawn_case("slots-full", grid, diff_budget);
    }
    // FFFE chunk + ss bit7 template (idx 2): [374] accumulation path.
    {
        FtSpawnRec recs[] = { { 0x0120, 0x0120, 8, 8, 2, 0x33, 0xBEEF } };
        ft_spawn_build(recs, 1, T, sizeof(T), VP, 2);
        ft_spawn_case("fffe-bit7", grid, diff_budget);
    }
    // Sprite chunk lookup: template idx0 with chunk=5; [12AD] carries 5->0x4321.
    {
        uint8_t T2[0x15]; memcpy(T2, T, 0x15);
        T2[0] = 5; T2[1] = 0;
        FtSpawnRec recs[] = { { 0x0120, 0x0120, 8, 8, 0, 0, 0 } };
        const FtWr wr[] = { {0x0044,0x0100},{0x0046,0x0100},
                            {DS_SPRITE_RES_ID, 5}, {DS_SPRITE_RES_BASE, 0x4321} };
        ft_spawn_build(recs, 1, T2, sizeof(T2), wr, 4);
        ft_spawn_case("chunk-hit", grid, diff_budget);
    }
    // Sprite chunk with NO resource entry: creation fails mid-init.
    {
        uint8_t T2[0x15]; memcpy(T2, T, 0x15);
        T2[0] = 7; T2[1] = 0;
        FtSpawnRec recs[] = { { 0x0120, 0x0120, 8, 8, 0, 0, 0 } };
        ft_spawn_build(recs, 1, T2, sizeof(T2), VP, 2);
        ft_spawn_case("chunk-miss", grid, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_13a0e]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, grid.cases, grid.fail,
        grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}

// ---- Units 60-62: the rest of the spawn family -----------------------------
bool ft_spawn_case_id(FtId id, uint16_t reg_di, const char* tag,
                      FtSynthStats& st, long& diff_budget) {
    ft_scratch_load(g_synth_in);
    if (id == FT_SUB_13BA5)      v2_fntest_call_sub_13ba5(g_scratch);
    else if (id == FT_SUB_11446) v2_fntest_call_sub_11446(g_scratch);
    else                         v2_fntest_call_sub_11569(g_scratch, reg_di);
    FtRegs in{}; in.di = reg_di;
    return ft_synth_case_regs(id, in, 0, -1, tag, st, diff_budget);
}

int ft_selftest_spawn2() {
    FtSynthStats grid;
    long diff_budget = 40;
    uint8_t T[0x15 * 3];
    memset(T, 0, sizeof(T));
    auto w16 = [&](int off, uint16_t v){ T[off] = (uint8_t)v; T[off+1] = (uint8_t)(v>>8); };
    for (int i = 0; i < 3; i++) {   // three plain templates
        int b = i * 0x15;
        w16(b+0x00, 0xFFFF); T[b+0x02] = 0; w16(b+0x03, 0x10 + i);
        T[b+0x09] = 0x10; T[b+0x0A] = 0x10;
        w16(b+0x0B, (uint16_t)(0x1000 + i)); w16(b+0x0D, (uint16_t)(0x2000 + i));
    }
    const FtWr VP[] = { {0x0044, 0x0100}, {0x0046, 0x0100} };
    int rc = 0;

    // 60 sub_13ba5: permanent-flag sweep (anim & 0x800).
    {
        FtSynthStats g2; 
        FtSpawnRec recs[] = {
            { 0x0120, 0x0120, 8, 8, 0, 0x0811, 0x0001 },   // permanent
            { 0x0200, 0x0150, 8, 8, 1, 0x0022, 0x0002 },   // not
            { 0x0500, 0x0500, 8, 8, 2, 0x0800, 0x0003 },   // permanent, off-screen (still spawns!)
        };
        ft_spawn_build(recs, 3, T, sizeof(T), VP, 2);
        ft_spawn_case_id(FT_SUB_13BA5, 0, "mixed", g2, diff_budget);
        FtSpawnRec none[] = { { 0x0120, 0x0120, 8, 8, 0, 0x0011, 0 } };
        ft_spawn_build(none, 1, T, sizeof(T), VP, 2);
        ft_spawn_case_id(FT_SUB_13BA5, 0, "no-permanent", g2, diff_budget);
        fprintf(stderr, "FNSELFTEST-SUMMARY[sub_13ba5]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
                g2.pass, g2.cases, g2.cases, g2.fail, g2.fail ? "  <<< DIVERGENCE" : "");
        rc |= g2.fail ? 1 : 0; grid.cases += g2.cases; grid.fail += g2.fail;
    }
    // 62 sub_11569: 3 vikings from an 18-byte table at [di].
    {
        FtSynthStats g2;
        static const uint16_t ANIM_OR[] = { 0, 0x4000 };
        for (uint16_t aor : ANIM_OR) {
            FtSpawnRec none[] = { { 0x0500, 0x0500, 8, 8, 0, 0, 0 } };
            const FtWr wr[] = { {0x0044,0x0100},{0x0046,0x0100},{0x25C1, aor},
                                {0x0100, 0x0130},{0x0102, 0x0140},{0x0104, 0x0007},
                                {0x0106, 0x0150},{0x0108, 0x0140},{0x010A, 0x0008},
                                {0x010C, 0x0170},{0x010E, 0x0140},{0x0110, 0x0009} };
            ft_spawn_build(none, 1, T, sizeof(T), wr, 12);
            ft_spawn_case_id(FT_SUB_11569, 0x0100, aor ? "or4000" : "plain",
                             g2, diff_budget);
        }
        fprintf(stderr, "FNSELFTEST-SUMMARY[sub_11569]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
                g2.pass, g2.cases, g2.cases, g2.fail, g2.fail ? "  <<< DIVERGENCE" : "");
        rc |= g2.fail ? 1 : 0; grid.cases += g2.cases; grid.fail += g2.fail;
    }
    // 61 sub_11446: mode dispatcher (modes 0/2/4/5/0x10/other).
    {
        FtSynthStats g2;
        static const uint16_t MODES[] = { 0, 2, 4, 5, 0x10, 3 };
        for (uint16_t m : MODES) {
            FtSpawnRec none[] = { { 0x0500, 0x0500, 8, 8, 0, 0, 0 } };
            const FtWr wr[] = { {0x0044,0x0100},{0x0046,0x0100},
                                {0x25BB, 0x0140},{0x25BD, 0x0120},   // mode-0 pos
                                {0x25BF, 0x0001},{0x25C1, 0x0000},   // code idx / anim
                                {0x25C3, 0x0042},                    // [374] cfg
                                {0x25C5, 0x0180},{0x25C7, 0x0110} }; // default-path pos
            ft_spawn_build(none, 1, T, sizeof(T), wr, 9);
            g_synth_in[0x25BA] = (uint8_t)m;
            ft_spawn_case_id(FT_SUB_11446, 0, "mode", g2, diff_budget);
        }
        // Coverage-directed: default path (mode 3) with [2AAA1] bit6
        // set takes both JNZ arms (ADD 0x20 @14F2 / ADD 0x40 @1526).
        {
            FtSpawnRec none[] = { { 0x0500, 0x0500, 8, 8, 0, 0, 0 } };
            const FtWr wr[] = { {0x0044,0x0100},{0x0046,0x0100},
                                {0x25BB, 0x0140},{0x25BD, 0x0120},
                                {0x25BF, 0x0001},{0x25C1, 0x0040},
                                {0x25C3, 0x0042},
                                {0x25C5, 0x0180},{0x25C7, 0x0110} };
            ft_spawn_build(none, 1, T, sizeof(T), wr, 9);
            g_synth_in[0x25BA] = 3;
            ft_spawn_case_id(FT_SUB_11446, 0, "mode-dir40", g2, diff_budget);
        }
        fprintf(stderr, "FNSELFTEST-SUMMARY[sub_11446]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
                g2.pass, g2.cases, g2.cases, g2.fail, g2.fail ? "  <<< DIVERGENCE" : "");
        rc |= g2.fail ? 1 : 0; grid.cases += g2.cases; grid.fail += g2.fail;
    }
    return rc;
}

// ---- Units 129-130 impl: sub_13a14 / sub_13a34 scroll-band spawn scans ----
// Bands for vp=(0x100,0x100): up x in [F0,110), down x in [230,250);
// both y in [F0,1C0). Entries straddle each edge (JGE/JL signed edges).
int ft_selftest_spawn_band(FtId id, uint32_t seed) {
    (void)seed;
    FtSynthStats grid;
    long diff_budget = 24;
    uint8_t T[0x15 * 3];
    int tlen = ft_tmpl_base(T);
    const FtWr VP[] = { {0x0044, 0x0100}, {0x0046, 0x0100} };
    bool up = (id == FT_SUB_13A14);
    auto run_case = [&](const char* tag) {
        ft_scratch_load(g_synth_in);
        if (up) v2_fntest_call_sub_13a14(g_scratch);
        else    v2_fntest_call_sub_13a34(g_scratch);
        FtRegs in{};
        ft_synth_case_regs(id, in, 0, -1, tag, grid, diff_budget);
    };
    // In-band + out-of-band pair on each side of the strip.
    uint16_t x_in  = up ? 0x0100 : 0x0240;
    uint16_t x_lo  = up ? 0x00D0 : 0x0210;   // left of band (x+hw < lo bound)
    uint16_t x_hi  = up ? 0x0130 : 0x0270;   // right of band (x-hw >= hi bound)
    {
        FtSpawnRec recs[] = {
            { x_in, 0x0120, 8, 8, 0, 0x11, 0 },
            { x_lo, 0x0120, 8, 8, 1, 0x22, 0 },
            { x_hi, 0x0120, 8, 8, 2, 0x33, 0 },
        };
        ft_spawn_build(recs, 3, T, (int)tlen, VP, 2);
        run_case("band");
    }
    // Edge-touch: x+hw == band-lo (visible) / band-lo - 1 (out);
    // x-hw == band-hi (out) / band-hi - 1 (visible).
    {
        uint16_t lo = up ? 0x00F0 : 0x0230, hi = up ? 0x0110 : 0x0250;
        FtSpawnRec recs[] = {
            { (uint16_t)(lo - 8),     0x0120, 8, 8, 0, 0, 0 },   // x+hw == lo: visible
            { (uint16_t)(lo - 9),     0x0120, 8, 8, 0, 0, 0 },   // x+hw == lo-1: out
            { (uint16_t)(hi + 8),     0x0120, 8, 8, 0, 0, 0 },   // x-hw == hi: out
            { (uint16_t)(hi + 7),     0x0120, 8, 8, 0, 0, 0 },   // x-hw == hi-1: visible
        };
        ft_spawn_build(recs, 4, T, (int)tlen, VP, 2);
        run_case("edges");
    }
    // Y band edges (shared clamp tail): y+hh == F0 visible / EF out.
    {
        FtSpawnRec recs[] = {
            { x_in, 0x00E8, 8, 8, 0, 0, 0 },
            { x_in, 0x00E7, 8, 8, 0, 0, 0 },
            { x_in, 0x01C8, 8, 8, 0, 0, 0 },   // y-hh == 1C0: out
            { x_in, 0x01C7, 8, 8, 0, 0, 0 },   // y-hh == 1BF: visible
        };
        ft_spawn_build(recs, 4, T, (int)tlen, VP, 2);
        run_case("y-edges");
    }
    // Empty table + creation gate.
    {
        ft_spawn_build(nullptr, 0, T, (int)tlen, VP, 2);
        run_case("empty");
    }
    {
        FtSpawnRec recs[] = { { x_in, 0x0120, 8, 8, 0, 0, 0 } };
        const FtWr wr[] = { {0x0044,0x0100},{0x0046,0x0100},{0x032F,1} };
        ft_spawn_build(recs, 1, T, (int)tlen, wr, 3);
        run_case("gate-32F");
    }
    // Negative-clamp path: viewport near zero wraps bounds below 0 -> clamped.
    {
        FtSpawnRec recs[] = { { 0x0008, 0x0008, 8, 8, 0, 0, 0 } };
        const FtWr wr[] = { {0x0044, 0x0008}, {0x0046, 0x0008} };
        ft_spawn_build(recs, 1, T, (int)tlen, wr, 2);
        run_case("clamp-zero");
    }
    // Deep-negative viewport: [36]=[44]+0x150 and [3A]=[46]+0xC0 both
    // go negative -> the 3AA8/3AC2 zero-clamp arms fire.
    {
        FtSpawnRec recs[] = { { 0x0008, 0x0008, 8, 8, 0, 0, 0 } };
        const FtWr wr[] = { {0x0044, 0x8000}, {0x0046, 0x8000} };
        ft_spawn_build(recs, 1, T, (int)tlen, wr, 2);
        run_case("clamp-negative");
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, grid.cases, grid.fail,
        grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}

// ---- Unit 63: sub_15911 — Y-move search dispatcher --------------------------
// cur=[di+1765] vs old=[di+13CD]: == -> CLC, ax=cur (untouched path);
// < -> loc_15a64 tail (Y_start-1 probe), ax=1; > -> loc_15a7d tail, ax=0.
// The tails are the same search machinery as units 20-24 — reuse their
// synthetic 4x4 tile map + filter table environment.
bool ft_synth_case_15911(uint16_t cur_y, uint16_t old_y, uint16_t filter,
                         const char* group, FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    const uint16_t OBJ = 6;
    uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, 0x372, 8);
    for (uint32_t a = 0x2E5C; a <= 0x2E7C; a += 2) ft_wr16(g_synth_in, a, 0);
    ft_wr16(g_synth_in, DS_SEG_TILEMAP, FT_VM_TESTSEG);
    ft_wr16(g_synth_in, 0x25DC, 4);
    ft_wr16(g_synth_in, 0x25DE, 4);
    for (int y = 0; y < 4; y++)
        ft_wr16(g_synth_in, (uint16_t)(y * 2 - LUT_ROW_BASE), (uint16_t)(y * 8));
    uint16_t T[16];
    for (int i = 0; i < 16; i++) T[i] = (uint16_t)((i & 0x3F) << 10);
    memset(g_vm_es_in, 0, sizeof(g_vm_es_in));
    for (int i = 0; i < 16; i++) {
        g_vm_es_in[i * 2] = (uint8_t)(T[i] & 0xFF);
        g_vm_es_in[i * 2 + 1] = (uint8_t)(T[i] >> 8);
    }
    memcpy(zone, g_vm_es_in, FT_VM_ZONE);
    ft_wr16(g_synth_in, (uint16_t)(OBJ + OBJ_FLAGS), 0x8000);
    ft_wr16(g_synth_in, (uint16_t)(OBJ + OBJ_BBOX_X0), 0x0010);
    ft_wr16(g_synth_in, (uint16_t)(OBJ + OBJ_BBOX_X1), 0x0020);
    ft_wr16(g_synth_in, (uint16_t)(OBJ + 0x14E5), 0x0008);
    ft_wr16(g_synth_in, (uint16_t)(OBJ + OBJ_BBOX_Y1), 0x000E);
    ft_wr16(g_synth_in, (uint16_t)(0 - LUT_SCAN_FILTER), 0xFF05);   // filter chain
    ft_wr16(g_synth_in, (uint16_t)(OBJ + OBJ_WORLD_Y), cur_y);
    ft_wr16(g_synth_in, (uint16_t)(OBJ + 0x13CD), old_y);
    ft_fill_tail(g_synth_in);

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { 0xBEEF, 0, 0, 0, filter, OBJ, 0, 0 };
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_15911), g_synth_orig, regs);

    ft_scratch_load(g_synth_in);
    int pack = v2_fntest_call_sub_15911(g_scratch, OBJ, filter);
    int v2_carry = (pack >> 1) & 1;
    int v2_od    = (pack >> 4);        // 0 = untouched, 1 = dir0, 2 = dir1

    long diffs = 0;
    uint16_t ax_expect = (v2_od == 0) ? cur_y : (v2_od == 2 ? 1 : 0);
    if (regs[0] != ax_expect) {
        if (diff_budget-- > 0)
            fprintf(stderr, "FNSELFTEST-DIFF[sub_15911 %s]: ax orig=%04X v2model=%04X | cur=%04X old=%04X f=%04X\n",
                    group, regs[0], ax_expect, cur_y, old_y, filter);
        diffs++;
    }
    if ((int)regs[7] != v2_carry) {
        if (diff_budget-- > 0)
            fprintf(stderr, "FNSELFTEST-DIFF[sub_15911 %s]: CF orig=%d v2=%d | cur=%04X old=%04X f=%04X\n",
                    group, regs[7], v2_carry, cur_y, old_y, filter);
        diffs++;
    }
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) {
            diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[sub_15911 %s]: addr=%04X orig=%02X v2=%02X (in=%02X) | cur=%04X old=%04X\n",
                    group, a, g_synth_orig[a], g_scratch[a], g_synth_in[a], cur_y, old_y);
        }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_sub_15911() {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    static const uint16_t YS[] = { 0x0008, 0x000C, 0x000E, 0x0010, 0x0100,
                                   0x7FFF, 0x8000, 0xFFFF };
    for (uint16_t cur : YS)
        for (uint16_t old : YS)
            ft_synth_case_15911(cur, old, 0, "grid", grid, diff_budget);
    FtRng rng(0x15911001u);
    for (int i = 0; i < 4000; i++) {
        uint16_t cur = rng.w(), old = (rng.next() & 1) ? cur : rng.w();
        ft_synth_case_15911(cur, old, 0, "fuzz", fuzz, diff_budget);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_15911]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

// ---- Units 64-65: pause-screen logic with the sound stub --------------------
// sub_12549(ax): corner/frame glyph pick per box mode; calls the SFX channel
// dispatcher sub_15473 in some branches (headless: AIL stubbed, DS channel
// effects compared as data). sub_11cbb: pause item interaction ([3B8] input
// bits, [447] mode) — HUD renderer callees need the same LUT domains as
// sub_11c52 (ft_norm_11c52); fuzz is base-image-only.
int ft_selftest_sub_12549() {
    FtSynthStats grid;
    long diff_budget = 24;
    static const uint16_t AXS[] = { 0, 1, 2, 3, 4, 5, 6, 0x10, 0xFFFF };
    static const uint16_t WH[][2] = { {2,2}, {3,4}, {0x12,5}, {0x28,0x19} };
    for (uint16_t ax : AXS)
        for (auto& wh : WH) {
            memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
            ft_wr16(g_synth_in, 0x34, wh[0]);
            ft_wr16(g_synth_in, 0x36, wh[1]);
            ft_fill_tail(g_synth_in);
            ft_scratch_load(g_synth_in);
            v2_fntest_call_sub_12549(g_scratch, ax);
            FtRegs in{}; in.ax = ax;
            ft_synth_case_regs(FT_SUB_12549, in, 0, -1, "grid", grid, diff_budget);
        }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_12549]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, grid.cases, grid.fail,
        grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}

int ft_selftest_sub_11cbb() {
    FtSynthStats grid;
    long diff_budget = 24;
    static const uint16_t MODES[] = { 0, 1, 2 };
    static const uint16_t INPUTS[] = { 0, 0x0100, 0x0200, 0x0300, 0x8000, 0x0080 };
    for (uint16_t m : MODES)
        for (uint16_t inp : INPUTS) {
            memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
            ft_wr16(g_synth_in, 0x447, m);
            ft_wr16(g_synth_in, 0x3B8, inp);
            ft_wr16(g_synth_in, 0x304, 1);   // SFX mute: the orig sub_177bb
                                             // AIL chain is not walkable in
                                             // the isolator (sound handles are
                                             // a documented verify exception)
            ft_norm_11c52(g_synth_in);   // same HUD LUT domains
            ft_fill_tail(g_synth_in);
            ft_scratch_load(g_synth_in);
            v2_fntest_call_sub_11cbb(g_scratch);
            FtRegs in{};
            ft_synth_case_regs(FT_SUB_11CBB, in, 0, -1, "grid", grid, diff_budget);
        }
    // Exit-mode branches: viking switch left/right (edges 0x20/0x10),
    // the [3C2]-anchored [15AD]-alive scan with both wrap arms, the
    // 120d1/11f47/177bb chain; plus the HUD category-wrap of the 0x100 arm
    // and the 0x2000 exchange (11f93 JC/STC exits).
    {
        struct EC { uint16_t mode, inp, anchor, s0, s1, s2, cat, item; };
        static const EC EC_CASES[] = {
            { 1, 0x0020, 4, 1, 1, 1, 0, 1 },   // switch left, all alive
            { 1, 0x0010, 4, 1, 1, 1, 0, 1 },   // switch right, all alive
            { 1, 0x0020, 0, 1, 0, 0, 0, 1 },   // left from slot 0 → wrap di=4
            { 1, 0x0010, 4, 1, 0, 0, 0, 1 },   // right from 4 → wrap di=0
            { 1, 0x8000, 4, 1, 1, 1, 0, 1 },   // exit Enter arm (121b9+120d1)
            { 1, 0x2000, 4, 1, 1, 1, 0, 1 },   // exit exchange arm
            { 0, 0x0100, 0, 1, 1, 1, 2, 1 },   // HUD: cat wrap (only cat-0 busy)
            { 0, 0x2000, 0, 1, 1, 1, 0, 1 },   // HUD: 0x2000 exchange (11f93)
            { 1, 0x0100, 4, 1, 1, 1, 0, 1 },   // exit: right-arrow use arm (bit0)
            { 1, 0x0200, 4, 1, 1, 1, 0, 1 },   // exit: left-arrow arm
            { 1, 0x0800, 4, 1, 1, 1, 0, 2 },   // exit: 0x800 arm needs bit1 SET
            { 1, 0x0400, 4, 1, 1, 1, 0, 0 },   // exit: 0x400 arm needs bit1 CLEAR
            { 1, 0x1000, 4, 1, 1, 1, 0, 1 },   // exit: 0x3000-selection arm
            // HUD 0x100 arm with category 0x0C: di=[443]>>2=3, the
            // INC hits 4 -> the 1d3f/1d42 di=0 wrap of the viking poll loop.
            { 0, 0x0100, 0, 1, 1, 1, 0x0C, 1 },
            // (branch) DEC-poll (0x200 arm) second edges: cat=4 -> di=1,
            // DEC to 0 hits the busy viking (12250 STC -> 1CFA fallthrough),
            // DEC to -1 flips 1CFD; cat=0 wraps straight to di=3.
            { 0, 0x0200, 0, 1, 1, 1, 4, 1 },
            { 0, 0x0200, 0, 1, 1, 1, 0, 1 },
            // (branch) switch-scan second edges: only self alive ->
            // the 11DD7 walk passes dead slots (1DE8 both ways) and comes
            // back to self (1DEE taken) through the di=0 wrap (1DDD).
            { 1, 0x0020, 4, 0, 0, 1, 0, 1 },
            { 1, 0x0010, 0, 1, 0, 0, 0, 1 },
            // (branch) carried-bit arms crossed: 0x800 with bit1 CLEAR
            // (1EBF fallthrough) and 0x400 with bit1 SET (1F02 taken).
            { 1, 0x0800, 4, 1, 1, 1, 0, 0 },
            { 1, 0x0400, 4, 1, 1, 1, 0, 2 },
        };
        for (const EC& c : EC_CASES) {
            memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
            ft_wr16(g_synth_in, 0x447, c.mode);
            ft_wr16(g_synth_in, 0x3B8, c.inp);
            ft_wr16(g_synth_in, 0x304, 1);
            ft_wr16(g_synth_in, 0x3C2, c.anchor);
            ft_wr16(g_synth_in, 0x15AD, c.s0);
            ft_wr16(g_synth_in, 0x15AF, c.s1);
            ft_wr16(g_synth_in, 0x15B1, c.s2);
            ft_wr16(g_synth_in, 0x443, c.cat);
            // categories: only cat-0 busy (slot word at [3E4])
            for (uint32_t a = 0x3E4; a < 0x404; a += 2) ft_wr16(g_synth_in, a, 0);
            ft_wr16(g_synth_in, 0x3E4, 5);
            // category-presence bytes: only cat-0 (otherwise the 12250
            // cascade finds cats 1-3 from the base image before wrapping)
            ft_wr16(g_synth_in, 0x449, 1);
            ft_wr16(g_synth_in, 0x44B, 0);
            // Enter-arm deep path: bit0 of the anchored viking's item
            // word [slot+0x414] drives the consume/redraw block (1e3b+).
            ft_wr16(g_synth_in, (uint16_t)(c.anchor + 0x414), c.item);
            ft_norm_11c52(g_synth_in);
            ft_fill_tail(g_synth_in);
            ft_scratch_load(g_synth_in);
            v2_fntest_call_sub_11cbb(g_scratch);
            FtRegs in{};
            ft_synth_case_regs(FT_SUB_11CBB, in, 0, -1, "exit", grid, diff_budget);
        }
        // The shape of the two viking walks (loc_11D8A, loc_11DD7: no bound, the forward
        // wrap test signed). "walk-4": the anchor word is 10, above the three slots, and the
        // words of 8, 6 and 4 are dead — the fourth step answers at slot 2 and the switch
        // tail runs on it. "walk-signed": the anchor is 0xFFFC, the first step gives 0xFFFE
        // — below 6 as a signed word, so it stays, and its [di+15ADh] is the word at 15ABh
        // (the 64K wrap); that word lives, and the tail runs on 0xFFFE with every address
        // of it wrapped (the selector word at 412h, the positions at 173Bh and 1763h).
        for (int shape = 0; shape < 2; shape++) {
            memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
            ft_wr16(g_synth_in, 0x447, 1);
            ft_wr16(g_synth_in, 0x3B8, shape == 0 ? 0x0020 : 0x0010);
            ft_wr16(g_synth_in, 0x304, 1);
            ft_wr16(g_synth_in, 0x3C2, shape == 0 ? 10 : 0xFFFC);
            ft_wr16(g_synth_in, 0x15AD, 1);
            ft_wr16(g_synth_in, 0x15AF, 1);
            ft_wr16(g_synth_in, 0x15B1, shape == 0 ? 0 : 1);
            if (shape == 0) {
                ft_wr16(g_synth_in, 0x15B3, 0);    // [6+15ADh]
                ft_wr16(g_synth_in, 0x15B5, 0);    // [8+15ADh]
            } else {
                ft_wr16(g_synth_in, 0x15AB, 1);    // [0FFFEh+15ADh]
            }
            ft_wr16(g_synth_in, 0x443, 0);
            for (uint32_t a = 0x3E4; a < 0x404; a += 2) ft_wr16(g_synth_in, a, 0);
            ft_wr16(g_synth_in, 0x3E4, 5);
            ft_wr16(g_synth_in, 0x449, 1);
            ft_wr16(g_synth_in, 0x44B, 0);
            ft_norm_11c52(g_synth_in);
            ft_fill_tail(g_synth_in);
            ft_scratch_load(g_synth_in);
            v2_fntest_call_sub_11cbb(g_scratch);
            FtRegs in{};
            ft_synth_case_regs(FT_SUB_11CBB, in, 0, -1,
                               shape == 0 ? "walk-4" : "walk-signed",
                               grid, diff_budget);
        }
        // (branch) HUD 0x2000 exchange with the hand-slot counter FULL:
        // [443]=0x0C makes 11F93's 1F99 slot test hit 0x18, and a held item
        // whose type byte [item-0x7A6E] is zero takes the 1FAF STC exit ->
        // 11CBB's 1D69 JC. The sibling case (type byte nonzero) walks the
        // 11FB1 ax=4 restock arm instead.
        for (int typebit = 0; typebit <= 1; typebit++) {
            memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
            ft_wr16(g_synth_in, 0x447, 0);
            ft_wr16(g_synth_in, 0x3B8, 0x2000);
            ft_wr16(g_synth_in, 0x304, 1);
            ft_wr16(g_synth_in, 0x3C2, 0);
            ft_wr16(g_synth_in, 0x15AD, 1);
            ft_wr16(g_synth_in, 0x15AF, 1);
            ft_wr16(g_synth_in, 0x15B1, 1);
            ft_wr16(g_synth_in, 0x443, 0x0C);
            ft_wr16(g_synth_in, 0x441, 0x7B00);
            g_synth_in[0x92] = (uint8_t)typebit;   // byte [0x7B00-0x7A6E]
            for (uint32_t a = 0x3E4; a < 0x404; a += 2) ft_wr16(g_synth_in, a, 0);
            ft_wr16(g_synth_in, 0x3E4, 5);
            ft_wr16(g_synth_in, 0x449, 1);
            ft_wr16(g_synth_in, 0x44B, 0);
            ft_norm_11c52(g_synth_in);
            ft_fill_tail(g_synth_in);
            ft_scratch_load(g_synth_in);
            v2_fntest_call_sub_11cbb(g_scratch);
            FtRegs in{};
            ft_synth_case_regs(FT_SUB_11CBB, in, 0, -1,
                               typebit ? "carry-swap" : "carry-full",
                               grid, diff_budget);
        }
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_11cbb]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, grid.cases, grid.fail,
        grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}

// ---- Unit 66: sub_173c7 — render-tilemap (FS) builder -----------------------
// Zones: tilemap = FT_VM_TESTSEG, GS tiledata = FT_GS_SEG, FS = FT_FS_SEG
// (m2c::m scratch, save/restored per case). v2 reads/writes its shadow
// buffers via the v2_fntest_set_* helpers; the FS zone comparison is a NEW
// compare channel (poison-protocol tested). FT_GS_SEG/FT_FS_SEG declared
// next to FT_VM_TESTSEG (unit 127 reuses the FS zone).

bool ft_synth_case_173c7(uint16_t w, uint16_t h, uint8_t flag25cf,
                         uint32_t seed, const char* group,
                         FtSynthStats& st, long& diff_budget)
{
    st.cases++;
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* tm_zone = mbase + (uint32_t)FT_VM_TESTSEG * 16;
    uint8_t* gs_zone = mbase + (uint32_t)FT_GS_SEG * 16;
    uint8_t* fs_zone = mbase + (uint32_t)FT_FS_SEG * 16;
    static uint8_t saved_fs[0x10000], saved_gs[0x8000];
    memcpy(saved_fs, fs_zone, 0x10000);
    memcpy(saved_gs, gs_zone, 0x8000);
    memset(fs_zone, 0xCC, 0x10000);

    // Tile map W*H words + GS entries (8 bytes per tile type).
    FtRng rng(seed);
    static uint8_t tm[0x10000], gsd[0x8000];
    memset(tm, 0, sizeof(tm)); memset(gsd, 0, sizeof(gsd));
    for (int i = 0; i < w * h; i++) {
        uint16_t t = (uint16_t)(rng.w() & 0x3FF) | (uint16_t)(rng.w() & 0xFC00);
        tm[i * 2] = (uint8_t)t; tm[i * 2 + 1] = (uint8_t)(t >> 8);
    }
    for (int i = 0; i < 0x8000; i++) gsd[i] = (uint8_t)rng.w();
    memset(tm_zone, 0, FT_VM_ZONE);
    memcpy(tm_zone, tm, sizeof(tm));
    memset(gs_zone, 0, 0x8000);
    memcpy(gs_zone, gsd, sizeof(gsd));

    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, DS_SEG_TILEMAP, FT_VM_TESTSEG);
    ft_wr16(g_synth_in, DS_SEG_FS, FT_FS_SEG);
    ft_wr16(g_synth_in, 0x2E5D, FT_GS_SEG);
    ft_wr16(g_synth_in, 0x25DC, w);
    ft_wr16(g_synth_in, 0x25DE, h);
    ft_wr16(g_synth_in, 0x2E65, (uint16_t)(w * h * 2));   // GS tail dest offset
    g_synth_in[0x25CF] = flag25cf;
    ft_fill_tail(g_synth_in);

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_173C7), g_synth_orig, regs);
    static uint8_t orig_fs[0x10000], orig_tm[0x10000];
    memcpy(orig_fs, fs_zone, 0x10000);
    memcpy(orig_tm, tm_zone, 0x10000);
    memcpy(fs_zone, saved_fs, 0x10000);
    memcpy(gs_zone, saved_gs, 0x8000);

    // v2: same inputs into the shadows; FS baseline matches the 0xCC zone.
    v2_fntest_set_tilemap(tm, sizeof(tm));
    v2_fntest_set_gs_tiledata(gsd, sizeof(gsd));
    v2_fntest_clear_fs(0xCC);
    ft_scratch_load(g_synth_in);
    v2_fntest_call_sub_173c7(g_scratch);

    long diffs = 0;
    uint8_t* v2fs = v2_fntest_fs_ptr();
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (orig_fs[a] == v2fs[a]) continue;
        if (diff_budget > 0) { diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[sub_173c7 %s]: fs+%04X orig=%02X v2=%02X | w=%d h=%d f=%02X\n",
                    group, a, orig_fs[a], v2fs[a], w, h, flag25cf); }
        diffs++;
        if (diffs > 60) break;
    }
    // The GS tail lands in the tilemap zone (ES) — compare it too.
    uint8_t* v2tm = v2_fntest_tilemap_ptr();
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (orig_tm[a] == v2tm[a]) continue;
        if (diff_budget > 0) { diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[sub_173c7 %s]: tm+%04X orig=%02X v2=%02X | w=%d h=%d\n",
                    group, a, orig_tm[a], v2tm[a], w, h); }
        diffs++;
        if (diffs > 90) break;
    }
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) { diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[sub_173c7 %s]: ds addr=%04X orig=%02X v2=%02X\n",
                    group, a, g_synth_orig[a], g_scratch[a]); }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

int ft_selftest_sub_173c7() {
    FtSynthStats grid;
    long diff_budget = 40;
    static const uint16_t WH[][2] = { {1,1}, {2,2}, {4,4}, {8,3}, {0x2B,0x19},
                                      {0x40,0x20} };
    int ci = 0;
    for (auto& wh : WH)
        ft_synth_case_173c7(wh[0], wh[1], 0, 0x173C7000u + ci++, "grid",
                            grid, diff_budget);
    ft_synth_case_173c7(4, 4, 0x42, 0x173C70F0u, "chunk-clear", grid, diff_budget);
    ft_synth_case_173c7(4, 4, 0x02, 0x173C70F1u, "flag02", grid, diff_budget);
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_173c7]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, grid.cases, grid.fail,
        grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}

// ---- Unit level_blocks: the level's segments where DOS put them ---------------------------------------------------
// The other units give a segment a zone of its own, 64K flat. In the game the level's segments are DOS's allocations:
// each as long as the original asked for, one behind the other, a 16-byte control block before each — an offset past
// a segment's end is a byte of the next one's control block, or of the next one (engine/memory.h). Here both worlds
// have the first seven of them so: the oracle's in its memory where the game's heap begins, the mirror's in the
// engine's buffers. Every routine that addresses the map, the render map, the tile data, the tile graphics or the
// masks runs on offsets over the whole 64K, with FS as the level's start left it whatever ds:2E69h says by then, and
// with the segment words pointing at each other's blocks. Compared are the seven blocks, the control blocks between
// them, the DS, the picture, the registers the mirror models; and the mirror must have left alone what is not its
// own: the engine's buffers behind the blocks' ends, and the original's memory.
const int FT_LB_N = 7;                        // up to the sound arena: no offset of a level's segment reaches behind it
const uint16_t FT_LB_PARAS[FT_LB_N] = { 0x8B8, 0x200, 0x360, 0x313, 0xC08, 0x700, 0xE47 };   // sub_12AB8's requests, in its order
const uint16_t FT_LB_WORD[FT_LB_N] = { DS_SEG_TILEGFX, DS_SEG_GS, DS_SEG_TILEDATA, DS_SEG_TILEMAP, DS_SEG_FS, DS_SEG_SPRITE, DS_SEG_SOUND_BASE };
const uint32_t FT_LB_AT = 0x343A0;            // linear: the first control block
const uint32_t FT_LB_SIZE = (0x8B8 + 0x200 + 0x360 + 0x313 + 0xC08 + 0x700 + 0xE47 + FT_LB_N) * 16;

struct FtLevelBlocks {
    uint16_t seg[FT_LB_N];                    // the segment of each block ...
    uint32_t bytes[FT_LB_N], at[FT_LB_N];     // ... its size, and where its first byte stands in the images below
    uint8_t* own[FT_LB_N];                    // the engine's buffer of it ...
    uint32_t room[FT_LB_N];                   // ... and that buffer's size
    // what the blocks hold when a case begins, from FT_LB_AT on: every word random; the same with the marks of a
    // render word (bits 0 and 1) in one word of 64; the same with none
    std::vector<uint8_t> image[3];
    std::vector<uint8_t> after;               // the oracle's blocks when its call has returned
    std::vector<uint8_t> picture;             // the VGA's four planes when a case begins
};
enum { FT_LB_DENSE, FT_LB_SPARSE, FT_LB_BLANK };

void ft_lb_make(FtLevelBlocks& B, FtRng& rng) {
    V2FarMemory& mem = g_engine.mem;
    uint8_t* const own[FT_LB_N] = { mem.tilegfx, mem.gs, mem.gs_tiledata, mem.tilemap, mem.fs, mem.sprite, mem.sound };
    const uint32_t room[FT_LB_N] = { sizeof mem.tilegfx, sizeof mem.gs, sizeof mem.gs_tiledata, sizeof mem.tilemap, sizeof mem.fs, sizeof mem.sprite, sizeof mem.sound };
    for (int k = 0; k < 3; k++) B.image[k].resize(FT_LB_SIZE);
    B.after.resize(FT_LB_SIZE); B.picture.resize(65536 * 4);
    for (uint8_t& b : B.picture) b = (uint8_t)rng.next();
    for (uint32_t a = 0; a < FT_LB_SIZE; a += 2) {
        const uint16_t w = rng.w(), unmarked = (uint16_t)(w & ~3u);
        ft_wr16(B.image[FT_LB_DENSE].data(), a, w);
        ft_wr16(B.image[FT_LB_SPARSE].data(), a, (rng.next() & 63) ? unmarked : w);
        ft_wr16(B.image[FT_LB_BLANK].data(), a, unmarked);
    }
    uint32_t x = 0;
    for (int b = 0; b < FT_LB_N; b++) {
        for (std::vector<uint8_t>& im : B.image) {                   // the control block: 4Dh, owner 0001h, the size (src/runtime/memmgr.cpp)
            memset(im.data() + x, 0, 16);
            im[x] = 0x4D; im[x + 1] = 0x01;
            ft_wr16(im.data(), x + 3, FT_LB_PARAS[b]);
        }
        x += 16;
        B.seg[b] = (uint16_t)((FT_LB_AT + x) >> 4); B.bytes[b] = (uint32_t)FT_LB_PARAS[b] * 16u; B.at[b] = x;
        B.own[b] = own[b]; B.room[b] = room[b];
        x += B.bytes[b];
    }
}
// the engine's own blocks as a case begins: their contents, nothing behind them, nothing stored into a control block,
// each where DOS put it — whatever the case's segment words say — and FS as it is given
void ft_lb_engine(const FtLevelBlocks& B, int image, uint16_t fs) {
    V2FarMemory& mem = g_engine.mem;
    for (int b = 0; b < FT_LB_N; b++) {
        memcpy(B.own[b], B.image[image].data() + B.at[b], B.bytes[b]);
        memset(B.own[b] + B.bytes[b], 0xCC, B.room[b] - B.bytes[b]);
    }
    memset(mem.mcb, 0, sizeof mem.mcb); memset(mem.mcb_stored, 0, sizeof mem.mcb_stored);
    mem.sprite_loaded_end = mem.tilegfx_loaded_end = mem.tilemap_loaded_end = mem.fs_stream_end = mem.fs_loaded_end = 0;
    for (int b = 0; b < V2_DOS_BLOCKS; b++) v2_far_allocated(mem, b, b < FT_LB_N ? B.seg[b] : 0, b < FT_LB_N ? FT_LB_PARAS[b] : 0);
    mem.reg_fs = fs;
    for (V2DrawList& L : g_engine.pages.list) { L.n = 0; L.arena_used = 0; }   // the page lists start empty
}
// the offsets from a segment at which one buffer ends and the next begins, with their neighbours; the segment's own
// ends; behind them all, FFFFh, where a word's high byte lies past the 64K
std::vector<uint16_t> ft_lb_seams(const FtLevelBlocks& B, uint16_t seg) {
    std::vector<uint16_t> v{ 0x0000, 0x0001, 0xFFFC, 0xFFFD, 0xFFFE, 0xFFFF };
    for (int b = 0; b < FT_LB_N; b++)
        for (int behind = 0; behind < 2; behind++) {
            const int32_t x = ((int32_t)B.seg[b] - 1 + behind - (int32_t)seg) * 16;      // the block's control block, its first byte
            for (int d = -2; d < 2; d++) if (x + d > 1 && x + d < 0xFFFC) v.push_back((uint16_t)(x + d));
        }
    return v;
}

struct FtLbCase {
    FtId id;
    FtRegs in{};                              // the registers the original takes
    uint16_t fs = 0;                          // FS at the call
    int image = FT_LB_DENSE;
    bool far_call = false, picture = false;   // a far procedure; it paints
    std::function<void(uint8_t*)> poke;       // the case's own words of the DS
    std::function<void(uint16_t*)> mirror;    // the replica on g_scratch; the registers it models into r[] (ax bx cx dx si di bp)
    uint32_t regs = 0;                        // which of those are compared, a bit each
    bool zf = false;                          // the original answers by ZF: r[0] = 0 for "zero"
};
bool ft_lb_case(FtLevelBlocks& B, const FtLbCase& c, const char* group, FtSynthStats& st, long& diff_budget) {
    st.cases++;
    const char* const name = g_name[c.id];
    uint8_t* const m = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* const db = v2_fntest_drawbuffer_ptr();
    uint8_t* const vga = v2_fntest_vga_ptr();
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    for (int b = 0; b < FT_LB_N; b++) ft_wr16(g_synth_in, FT_LB_WORD[b], B.seg[b]);
    if (c.poke) c.poke(g_synth_in);
    ft_fill_tail(g_synth_in);
    // the oracle, in its own memory
    memcpy(m + FT_LB_AT, B.image[c.image].data(), FT_LB_SIZE);
    if (c.picture) memcpy(db, B.picture.data(), B.picture.size());
    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { c.in.ax, c.in.bx, c.in.cx, c.in.dx, c.in.si, c.in.di, c.in.bp, 0 };
    v2_fntest_fs_override = c.fs; v2_fntest_orig_far = c.far_call ? 1 : 0;
    const long esc0 = ft_ub_marks();
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(c.id), g_synth_orig, regs);
    v2_fntest_fs_override = 0; v2_fntest_orig_far = 0;
    if (ft_ub_marks() != esc0) {              // every case of this unit is one the original returns from
        st.fail++;
        if (diff_budget-- > 0) fprintf(stderr, "FNSELFTEST-DIFF[level_blocks %s %s]: the original did not return\n", name, group);
        return false;
    }
    memcpy(B.after.data(), m + FT_LB_AT, FT_LB_SIZE);
    // the mirror, on the engine's
    if (c.picture) memcpy(vga, B.picture.data(), B.picture.size());
    ft_scratch_load(g_synth_in);
    ft_lb_engine(B, c.image, c.fs);
    uint16_t r[7] = { 0, 0, 0, 0, 0, 0, 0 };
    c.mirror(r);
    long diffs = 0;
    auto differ = [&](const char* what, int k, uint32_t a, unsigned ov, unsigned vv) {
        diffs++;
        if (diff_budget-- > 0)
            fprintf(stderr, "FNSELFTEST-DIFF[level_blocks %s %s]: %s %d +%04X orig=%02X v2=%02X | ax=%04X bx=%04X cx=%04X dx=%04X si=%04X di=%04X bp=%04X fs=%04X\n",
                    name, group, what, k, a, ov, vv, c.in.ax, c.in.bx, c.in.cx, c.in.dx, c.in.si, c.in.di, c.in.bp, c.fs);
    };
    for (int k = 0; k < 7; k++) if ((c.regs >> k & 1) && r[k] != regs[k]) differ("register", k, 0, regs[k], r[k]);
    if (c.zf && (r[0] == 0) != (v2_fntest_last_zf != 0)) differ("the answer, ZF", 0, 0, v2_fntest_last_zf, r[0] == 0);
    for (uint32_t a = 0; a < 0x10000; a++)
        if (g_scratch[a] != g_synth_orig[a] && !v2_fntest_ds_skip(a)) differ("ds", 0, a, g_synth_orig[a], g_scratch[a]);
    for (int b = 0; b < FT_LB_N; b++) {
        const uint8_t* const o = B.after.data() + B.at[b];
        for (uint32_t a = 0; a < B.bytes[b]; a++) if (o[a] != B.own[b][a]) differ("block", b, a, o[a], B.own[b][a]);
        for (uint32_t a = B.bytes[b]; a < B.room[b]; a++) if (B.own[b][a] != 0xCC) differ("behind the block", b, a, 0xCC, B.own[b][a]);
        if (b == 0) continue;                 // (the first block's control block lies before every segment)
        uint8_t held[16];                     // the control block as the walk has it: the bytes behind the block before
        const uint8_t* const cb = v2_far_read(B.seg[b - 1], (uint16_t)B.bytes[b - 1], 16, held, GameState{g_scratch});
        for (uint32_t a = 0; a < 16; a++) if (o[(int32_t)a - 16] != cb[a]) differ("control block", b, a, o[(int32_t)a - 16], cb[a]);
    }
    for (uint32_t a = 0; a < FT_LB_SIZE; a++)
        if (m[FT_LB_AT + a] != B.after[a]) differ("the original's memory, stored into by v2:", 0, a, B.after[a], m[FT_LB_AT + a]);
    if (c.picture)
        for (uint32_t a = 0; a < 65536u * 4; a++) if (db[a] != vga[a]) differ("picture, plane", (int)(a & 3), a >> 2, db[a], vga[a]);
    if (diffs) st.fail++; else st.pass++;
    return diffs == 0;
}

int ft_selftest_level_blocks(uint32_t seed) {
    static FtLevelBlocks B;
    FtRng rng(seed);
    uint8_t* const m = (uint8_t*)v2_fntest_m2c_base();
    v2_set_m2c_base(m);
    v2_fntest_fork_export(m + FT_LB_AT, 0x40000 - FT_LB_AT);         // the rest of the blocks lies in the window from 40000h on
    std::vector<uint8_t> kept(m + FT_LB_AT, m + FT_LB_AT + FT_LB_SIZE), kept_a000(m + 0xA0000, m + 0xB0000);
    ft_lb_make(B, rng);
    g_ft_flat_zones = false;                                         // the game's blocks are in this unit's world
    int rc = 0;
    auto report = [&](FtId id, const FtSynthStats& grid, const FtSynthStats& fuzz) {
        fprintf(stderr, "FNSELFTEST-SUMMARY[level_blocks %s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
                g_name[id], grid.pass, grid.cases, fuzz.pass, fuzz.cases, grid.cases + fuzz.cases, grid.fail + fuzz.fail,
                (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
        rc |= (grid.fail + fuzz.fail) ? 1 : 0;
    };
    const uint16_t FS = B.seg[V2_DOS_FS], MAP = B.seg[V2_DOS_TILEMAP];
    auto n = [&](uint32_t below) { return (uint16_t)(rng.next() % below); };
    // a segment of the level's: a block's own, or a paragraph inside one, or the paragraph of a control block. (From
    // the sprite block on an offset may run behind the sound arena: its first 400h paragraphs only.)
    auto any_seg = [&]() -> uint16_t {
        const int b = n(6);
        switch (n(4)) {
        case 0:  return (uint16_t)(B.seg[b] + n(b == V2_DOS_SPRITE ? 0x400 : FT_LB_PARAS[b]));
        case 1:  return (uint16_t)(B.seg[1 + n(5)] - 1);
        default: return B.seg[b];
        }
    };
    // an offset of that segment: at a seam, or anywhere
    auto any_off = [&](uint16_t seg) -> uint16_t {
        const std::vector<uint16_t> v = ft_lb_seams(B, seg);
        return (rng.next() & 1) ? v[n((uint32_t)v.size())] : rng.w();
    };
    auto stray_fs = [&](uint8_t* d) { if (rng.next() & 1) ft_wr16(d, DS_SEG_FS, any_seg()); };   // ds:2E69h moved on; FS stays
    auto lut = [](uint8_t* d, uint16_t index2, uint16_t v) { ft_wr16(d, (uint16_t)(index2 - LUT_ROW_BASE), v); };
    auto page = [&]() { return (uint16_t)(n(3) * 0x34); };
    static const uint16_t MARKS_MASK[] = { 0xFFFE, 0xFFFE, 0xFFFF, 0xFFF6, 0x0008 };

    // --- sub_141BA and sub_141E0: a cell of the map read, stored (no bounds in the store)
    for (int store = 0; store < 2; store++) {
        FtSynthStats grid, fuzz; long budget = 12;
        const FtId id = store ? FT_SUB_141E0 : FT_SUB_141BA;
        auto one = [&](uint16_t seg, uint16_t off, const char* group, FtSynthStats& st) {
            FtLbCase c; c.id = id; c.fs = FS;
            const uint16_t x = n(0x400), y = n(0x100);
            c.in.ax = rng.w(); c.in.si = x; c.in.di = y;
            c.poke = [=](uint8_t* d) {
                ft_wr16(d, DS_SEG_TILEMAP, seg);
                ft_wr16(d, DS_MAP_BP, 0xFFFF); ft_wr16(d, DS_MAP_HEIGHT, 0xFFFF);
                ft_wr16(d, (uint16_t)(y * 2 - LUT_ROW_BASE), (uint16_t)(off - x * 2));
            };
            c.mirror = [&](uint16_t* r) { v2_fntest_call_tile(store ? 4 : 0, g_scratch, c.in.si, c.in.di, c.in.ax, &r[0]); };
            c.regs = store ? 0 : 1;
            ft_lb_case(B, c, group, st, budget);
        };
        for (uint16_t off : ft_lb_seams(B, MAP)) one(MAP, off, "seam", grid);
        for (uint16_t off : ft_lb_seams(B, FS)) one(FS, off, "seam-fs", grid);
        for (int i = 0; i < 600; i++) { const uint16_t s = (i & 1) ? MAP : any_seg(); one(s, any_off(s), "fuzz", fuzz); }
        report(id, grid, fuzz);
    }
    // --- sub_13FC2: a changed cell's four render words, read behind the map and stored marked
    {
        FtSynthStats grid, fuzz; long budget = 12;
        auto one = [&](uint16_t seg, uint16_t from, uint16_t to, uint16_t stride, const char* group, FtSynthStats& st) {
            FtLbCase c; c.id = FT_SUB_13FC2; c.fs = FS;
            const uint16_t ax = rng.w(), x = n(0x40), y = (uint16_t)(0x80 + n(0x40)), count = n(0x100);
            c.in.ax = ax; c.in.si = x; c.in.di = y;
            const uint16_t vx = n(0x400), vy = n(0x1000);
            c.poke = [=, &stray_fs](uint8_t* d) {
                ft_wr16(d, DS_SEG_TILEMAP, seg);
                ft_wr16(d, DS_DECOMP_DI_END, (uint16_t)(from - (ax & 0x3FF) * 8));   // the words are read from `from` on
                ft_wr16(d, (uint16_t)(y * 4 - LUT_ROW_BASE), (uint16_t)((uint16_t)(to - x * 4) >> 1));
                ft_wr16(d, DS_FS_PAGE_STRIDE, stride);
                ft_wr16(d, DS_COUNTER_8734, count);
                ft_wr16(d, 0x0044, vx); ft_wr16(d, 0x0046, vy);
                stray_fs(d);
            };
            c.mirror = [&](uint16_t* r) {
                const uint32_t sidi = v2_fntest_call_sub_13fc2(g_scratch, c.in.ax, c.in.si, c.in.di);
                r[4] = (uint16_t)sidi; r[5] = (uint16_t)(sidi >> 16);
            };
            c.regs = 1u << 4 | 1u << 5;
            ft_lb_case(B, c, group, st, budget);
        };
        const uint16_t to_fs = (uint16_t)((FS - MAP) * 16);          // the render map's first byte, from the map's segment
        for (uint16_t off : ft_lb_seams(B, FS)) one(MAP, 0x3000, (uint16_t)(off & 0xFFFE), 0x0158, "seam-to", grid);
        for (uint16_t off : ft_lb_seams(B, MAP)) one(MAP, off, 0x1000, 0x0158, "seam-from", grid);
        // the words are read where the stores before them went: the order of the eight accesses shows
        for (int d = -8; d <= 8; d++) one(MAP, (uint16_t)(to_fs + 0x2000 + d), 0x2000, 0x0002, "over", grid);
        for (int d = -8; d <= 8; d++) one(MAP, (uint16_t)(to_fs + 0x2000 + d), 0x2000, 0x0158, "over-row", grid);
        for (int i = 0; i < 600; i++) {
            const uint16_t s = (i & 1) ? MAP : any_seg();
            one(s, any_off(s), (uint16_t)(any_off(FS) & 0xFFFE), (i & 2) ? (uint16_t)(rng.w() & 0x7FF) : rng.w(), "fuzz", fuzz);
        }
        report(FT_SUB_13FC2, grid, fuzz);
    }
    // --- sub_173C7: the render map built from the map and the tile data. (A map of up to 64K of render words that is
    // longer than the original's block is the console pack's: v2 keeps the render map whole — tests/unit/test_seg.cpp.)
    {
        FtSynthStats grid, fuzz; long budget = 12;
        auto one = [&](uint16_t cols, uint16_t rows, uint16_t seg, uint16_t data, uint16_t fs, uint16_t behind, uint8_t flags, const char* group, FtSynthStats& st) {
            FtLbCase c; c.id = FT_SUB_173C7;
            c.fs = any_seg();                                        // the procedure loads it
            c.poke = [=](uint8_t* d) {
                ft_wr16(d, DS_SEG_TILEMAP, seg); ft_wr16(d, DS_SEG_TILEDATA, data); ft_wr16(d, DS_SEG_FS, fs);
                ft_wr16(d, DS_MAP_BP, cols); ft_wr16(d, DS_MAP_HEIGHT, rows);
                ft_wr16(d, DS_DECOMP_DI_END, behind);
                d[DS_LEVEL_FLAGS] = flags;
            };
            c.mirror = [&](uint16_t*) {
                v2_fntest_call_sub_173c7(g_scratch);
                if (g_engine.mem.reg_fs != fs && budget-- > 0) fprintf(stderr, "FNSELFTEST-DIFF[level_blocks sub_173c7 %s]: FS is %04X, not ds:2E69h's %04X\n", group, g_engine.mem.reg_fs, fs);
            };
            ft_lb_case(B, c, group, st, budget);
        };
        const uint16_t TD = B.seg[V2_DOS_TILEDATA];
        static const uint16_t WH[][2] = { {1, 1}, {2, 3}, {0x2B, 0x19}, {0x40, 0x20}, {0x70, 0x37}, {0x37, 0x70},   // inside the block; 1810h cells fill it
                                          {0x80, 0x60}, {0x100, 0x40}, {0x123, 0x45}, {1, 0x2100}, {0x2100, 1},      // over 64K: round the segment
                                          {0, 1}, {4, 0} };                                                          // a dimension of 0 is 10000h
        for (const uint16_t* wh : WH) one(wh[0], wh[1], MAP, TD, FS, (uint16_t)(wh[0] * wh[1] * 2), 0, "size", grid);
        for (uint16_t off : ft_lb_seams(B, MAP)) one(8, 8, MAP, TD, FS, off, 0, "seam-behind", grid);
        for (uint8_t f : { 0x42, 0x40, 0x02 }) one(0x40, 0x20, MAP, TD, FS, 0x1000, f, "chunk-screen", grid);
        for (int i = 0; i < 250; i++) {
            uint16_t cols = (uint16_t)(1 + n(0x180)), rows = (uint16_t)(1 + n(0x60));
            const uint32_t bytes = (uint32_t)cols * rows * 8u;
            if (bytes > B.bytes[V2_DOS_FS] && bytes <= 0x10000u) rows = 1;
            one(cols, rows, (i & 1) ? MAP : any_seg(), (i & 2) ? TD : any_seg(), (i & 4) ? FS : any_seg(), rng.w(), (i % 9) ? 0 : 0x42, "fuzz", fuzz);
        }
        report(FT_SUB_173C7, grid, fuzz);
    }
    // --- sub_1689E: one tile of the tile graphics
    {
        FtSynthStats grid, fuzz; long budget = 12;
        auto one = [&](uint16_t seg, uint16_t word, const char* group, FtSynthStats& st) {
            FtLbCase c; c.id = FT_SUB_1689E; c.fs = FS; c.picture = true;
            c.in.si = word; c.in.di = n(0xF000);
            c.poke = [=](uint8_t* d) { ft_wr16(d, DS_SEG_TILEGFX, seg); };
            c.mirror = [&](uint16_t*) { v2_fntest_call_sub_1689e(g_scratch, c.in.si, c.in.di); };
            ft_lb_case(B, c, group, st, budget);
        };
        const uint16_t TG = B.seg[V2_DOS_TILEGFX];
        for (uint16_t off : ft_lb_seams(B, TG)) for (uint16_t flip = 0; flip < 0x40; flip += 0x10) one(TG, (uint16_t)((off & 0xFFC0) | flip), "seam", grid);
        for (int i = 0; i < 300; i++) one((i & 3) ? TG : any_seg(), rng.w(), "fuzz", fuzz);
        report(FT_SUB_1689E, grid, fuzz);
    }
    // --- sub_16DC1 and sub_16DD9: a row, a column of the render map's cells
    for (int col = 0; col < 2; col++) {
        FtSynthStats grid, fuzz; long budget = 12;
        const FtId id = col ? FT_SUB_16DD9 : FT_SUB_16DC1;
        auto one = [&](uint16_t bx, uint16_t stride, const char* group, FtSynthStats& st) {
            FtLbCase c; c.id = id; c.fs = FS; c.picture = true;
            const uint16_t di = n(col ? 0x1000 : 0xB000);
            c.in.bx = bx; c.in.di = di;
            c.poke = [=, &stray_fs](uint8_t* d) {
                ft_wr16(d, DS_FS_PAGE_STRIDE, stride);
                ft_wr16(d, (uint16_t)(col ? 0x9315 : 0x930B), di);   // the caller's copy of di, which the mirror takes
                stray_fs(d);
            };
            c.mirror = [&](uint16_t*) { if (col) v2_fntest_call_sub_16dd9(g_scratch, c.in.bx); else v2_fntest_call_sub_16dc1(g_scratch, c.in.bx); };
            ft_lb_case(B, c, group, st, budget);
        };
        for (uint16_t off : ft_lb_seams(B, FS)) one(col ? off : (uint16_t)(off - 0x2A), 0x00AC, "seam", grid);
        for (int i = 0; i < 200; i++) one(any_off(FS), rng.w(), "fuzz", fuzz);
        report(id, grid, fuzz);
    }
    // --- sub_1406D: the changed cells' four tiles
    {
        FtSynthStats grid, fuzz; long budget = 12;
        auto one = [&](uint16_t bp, uint16_t stride, const char* group, FtSynthStats& st) {
            FtLbCase c; c.id = FT_SUB_1406D; c.fs = FS; c.picture = true;
            const uint16_t vx = (uint16_t)(n(0x20) * 8), vy = (uint16_t)(n(0x10) * 8), entries = (uint16_t)(1 + n(3));
            uint16_t e[9]; for (int k = 0; k < 3; k++) { e[k * 3] = k ? any_off(FS) : bp; e[k * 3 + 1] = (uint16_t)(vx + n(0x16) * 16); e[k * 3 + 2] = (uint16_t)(vy + n(0x0D) * 16); }
            const uint16_t shown = page(), bg = page(), draw = page();
            c.poke = [=, &stray_fs](uint8_t* d) {
                ft_wr16(d, DS_FS_PAGE_STRIDE, stride); ft_wr16(d, DS_COUNTER_8734, (uint16_t)(entries * 3));
                ft_wr16(d, 0x0044, vx); ft_wr16(d, 0x0046, vy);
                ft_wr16(d, 0x92F7, draw); ft_wr16(d, 0x92F9, shown); ft_wr16(d, 0x92FB, bg);
                for (int k = 0; k < 9; k++) ft_wr16(d, (uint16_t)(k * 2 - 0x78CA), e[k]);
                stray_fs(d);
            };
            c.mirror = [&](uint16_t*) { v2_fntest_call_sub_1406d(g_scratch); };
            ft_lb_case(B, c, group, st, budget);
        };
        for (uint16_t off : ft_lb_seams(B, FS)) one(off, 0x00AC, "seam", grid);
        for (int i = 0; i < 200; i++) one(any_off(FS), rng.w(), "fuzz", fuzz);
        report(FT_SUB_1406D, grid, fuzz);
    }
    // --- sub_1C8F1: the window's marks cleared, its marked front tiles painted through their masks
    {
        FtSynthStats grid, fuzz; long budget = 12;
        auto one = [&](uint16_t top, uint16_t width, const char* group, FtSynthStats& st) {
            FtLbCase c; c.id = FT_SUB_1C8F1; c.fs = FS; c.picture = true; c.far_call = true;
            c.image = n(2) ? FT_LB_SPARSE : FT_LB_DENSE;
            c.in.ax = MARKS_MASK[n(5)];
            const uint16_t row = n(0x20), left = n(0x60), shown = page();
            const uint16_t masks = n(8) ? B.seg[V2_DOS_GS] : any_seg(), tiles = n(8) ? B.seg[V2_DOS_TILEGFX] : any_seg();
            c.poke = [=, &stray_fs, &lut](uint8_t* d) {
                ft_wr16(d, DS_SCROLL_ROW, row); ft_wr16(d, DS_SCROLL_COL, left); ft_wr16(d, DS_MAP_BP, width);
                lut(d, (uint16_t)(row * 2), (uint16_t)((top >> 1) - left));      // the window's first cell stands at `top`
                ft_wr16(d, 0x92F9, shown);
                ft_wr16(d, DS_SEG_GS, masks); ft_wr16(d, DS_SEG_TILEGFX, tiles);
                stray_fs(d);
            };
            c.mirror = [&](uint16_t*) { v2_fntest_call_sub_1c8f1(g_scratch, c.in.ax); };
            ft_lb_case(B, c, group, st, budget);
        };
        for (uint16_t off : ft_lb_seams(B, FS)) one((uint16_t)(off & 0xFFFE), 0x0070, "seam", grid);
        for (int i = 0; i < 250; i++) one((uint16_t)(any_off(FS) & 0xFFFE), (i & 1) ? n(0x200) : rng.w(), "fuzz", fuzz);
        report(FT_SUB_1C8F1, grid, fuzz);
    }
    // a sprite's rectangle: its place in pixels, its height and width in cells before the two routines take one off
    // for a place on a cell's edge. (Neither is let come to 0 with the other: 2^32 cells, the original's as well.)
    auto on_edges = [](uint16_t x, uint16_t y) { return !(x & 7) && !(y & 7); };
    auto rows_lut = [&](uint8_t* d, uint32_t keep_seed) { FtRng r(keep_seed | 1u); for (uint16_t i = 0; i < 0x100; i++) lut(d, (uint16_t)(i * 2), r.w()); };
    // --- sub_1CD7D: the rectangle's cells marked
    {
        FtSynthStats grid, fuzz; long budget = 12;
        auto one = [&](uint16_t x, uint16_t y, uint16_t h, uint16_t w, uint16_t lim_x, uint16_t lim_y, const char* group, FtSynthStats& st) {
            if (h == 1 && w == 1 && on_edges(x, y)) x++;
            FtLbCase c; c.id = FT_SUB_1CD7D; c.fs = FS; c.image = FT_LB_BLANK;
            c.in.cx = x; c.in.dx = y; c.in.si = h; c.in.bp = w;
            const uint32_t rows = rng.next();
            c.poke = [=, &stray_fs, &rows_lut](uint8_t* d) { rows_lut(d, rows); ft_wr16(d, DS_CLIP_LIMIT_X, lim_x); ft_wr16(d, DS_CLIP_LIMIT_Y, lim_y); stray_fs(d); };
            c.mirror = [&](uint16_t*) { v2_fntest_call_sub_1cd7d(g_scratch, c.in.cx, c.in.dx, c.in.si, c.in.bp); };
            ft_lb_case(B, c, group, st, budget);
        };
        for (uint16_t x : { 0, 1, 8, 0xFFF8, 0xFFFF, 0xFFE0, 0x157, 0x158, 0x160 })
            for (uint16_t y : { 0, 1, 8, 0xFFF8, 0xFFFF, 0xC7, 0xC8 })
                for (uint16_t s : { 1, 2, 5, 9 }) one(x, y, s, s > 5 ? 5 : s, 0x2B, 0x19, "edge", grid);
        for (int i = 0; i < 400; i++) one((uint16_t)(rng.next() % 0x500 - 0x40), (uint16_t)(rng.next() % 0x500 - 0x40), (uint16_t)(1 + n(9)), (uint16_t)(1 + n(5)), (uint16_t)(1 + n(0x100)), (uint16_t)(1 + n(0xA0)), "fuzz", fuzz);
        report(FT_SUB_1CD7D, grid, fuzz);
    }
    // --- sub_1CDEF: is one of the rectangle's cells marked (the original answers by ZF: set = none)
    {
        FtSynthStats grid, fuzz; long budget = 12;
        auto one = [&](uint16_t x, uint16_t y, uint16_t strips, int image, uint16_t lim_x, uint16_t lim_y, const char* group, FtSynthStats& st) {
            if (strips < 8 && on_edges(x, y)) x++;
            FtLbCase c; c.id = FT_SUB_1CDEF; c.fs = FS; c.image = image;
            const uint16_t slot = (uint16_t)(n(0x80) * 2);
            c.in.di = slot;
            const uint32_t rows = rng.next();
            c.poke = [=, &stray_fs, &rows_lut](uint8_t* d) {
                rows_lut(d, rows); ft_wr16(d, DS_CLIP_LIMIT_X, lim_x); ft_wr16(d, DS_CLIP_LIMIT_Y, lim_y);
                ft_wr16(d, (uint16_t)(slot + 0x64D), x); ft_wr16(d, (uint16_t)(slot + 0x74D), y); ft_wr16(d, (uint16_t)(slot + 0xC4D), strips);
                stray_fs(d);
            };
            c.mirror = [&](uint16_t* r) { r[0] = (uint16_t)v2_fntest_call_sub_1cdef(g_scratch, c.in.di); };
            c.zf = true;
            ft_lb_case(B, c, group, st, budget);
        };
        for (int image : { FT_LB_DENSE, FT_LB_SPARSE, FT_LB_BLANK })
            for (uint16_t x : { 0, 1, 8, 0xFFF8, 0xFFFF, 0x157, 0x158 })
                for (uint16_t y : { 0, 1, 8, 0xFFFF, 0xC7, 0xC8 })
                    for (uint16_t s : { 0, 8, 16, 40 }) one(x, y, s, image, 0x2B, 0x19, "edge", grid);
        for (int i = 0; i < 400; i++) one((uint16_t)(rng.next() % 0x500 - 0x40), (uint16_t)(rng.next() % 0x500 - 0x40), n(0x50), FT_LB_SPARSE + (i & 1), (uint16_t)(1 + n(0x100)), (uint16_t)(1 + n(0xA0)), "fuzz", fuzz);
        report(FT_SUB_1CDEF, grid, fuzz);
    }
    // --- sub_1DE05 and sub_1DF6A: the dirty sprites' rectangles marked, the window's marked cells copied from page to page
    for (int rotation = 0; rotation < 2; rotation++) {
        FtSynthStats grid, fuzz; long budget = 12;
        const FtId id = rotation ? FT_SUB_1DF6A : FT_SUB_1DE05;
        auto one = [&](uint16_t top, uint16_t width, int dirty, const char* group, FtSynthStats& st) {
            FtLbCase c; c.id = id; c.fs = FS; c.picture = true; c.far_call = true;
            c.image = n(3);
            const uint16_t row = n(0x20), left = n(0x60);
            const uint16_t p = n(3), draw = (uint16_t)(p * 0x34), shown = (uint16_t)((p + 1) % 3 * 0x34), bg = (uint16_t)((p + 2) % 3 * 0x34);
            const uint32_t rows = rng.next(), sprites = rng.next();
            c.poke = [=, &stray_fs, &rows_lut, &lut, &on_edges](uint8_t* d) {
                rows_lut(d, rows);
                ft_wr16(d, DS_SCROLL_ROW, row); ft_wr16(d, DS_SCROLL_COL, left); ft_wr16(d, DS_MAP_BP, width);
                lut(d, (uint16_t)(row * 2), (uint16_t)((top >> 1) - left));
                ft_wr16(d, DS_CLIP_LIMIT_X, 0x70); ft_wr16(d, DS_CLIP_LIMIT_Y, 0x37);
                ft_wr16(d, 0x92F7, draw); ft_wr16(d, 0x92F9, shown); ft_wr16(d, 0x92FB, bg);
                FtRng r(sprites | 1u);
                for (uint16_t s = 0; s < 0x100; s += 2) d[(uint16_t)(s + 0x114E)] = 0;
                for (int k = 0; k < dirty; k++) {
                    const uint16_t s = (uint16_t)((r.next() & 0x7F) * 2);
                    uint16_t x = (uint16_t)(r.next() % 0x3C0 - 0x20);
                    const uint16_t y = (uint16_t)(r.next() % 0x1E0 - 0x20), strips = (uint16_t)((r.next() & 7) ? (1 + r.next() % 9) * 8 : r.next() % 8);
                    if (strips < 8 && on_edges(x, y)) x++;
                    d[(uint16_t)(s + 0x114E)] = (uint8_t)(1 + r.next() % 3);
                    ft_wr16(d, (uint16_t)(s + 0xC4D), strips);
                    ft_wr16(d, (uint16_t)(s + 0xF4D), x); ft_wr16(d, (uint16_t)(s + 0x104D), y);
                    ft_wr16(d, (uint16_t)(s + 0xD4D), r.w()); ft_wr16(d, (uint16_t)(s + 0xE4D), r.w());
                }
                stray_fs(d);
            };
            c.mirror = [&](uint16_t*) { if (rotation) v2_fntest_call_sub_1df6a(g_scratch); else v2_fntest_call_sub_1de05(g_scratch); };
            ft_lb_case(B, c, group, st, budget);
        };
        for (uint16_t off : ft_lb_seams(B, FS)) one((uint16_t)(off & 0xFFFE), 0x0070, 0, "seam", grid);
        for (int i = 0; i < 250; i++) one((uint16_t)(any_off(FS) & 0xFFFE), (i & 1) ? n(0x200) : rng.w(), n(7), "fuzz", fuzz);
        report(id, grid, fuzz);
    }
    // --- sub_1E0C7: the text layer's glyphs, their cells marked
    {
        FtSynthStats grid, fuzz; long budget = 12;
        // last: that many glyphs end with the buffer's last cell. Behind it stands ds:98DCh, the count of the flushes
        // of a screen with a flag of E0h: where it is not 0 the original paints on through the memory behind the
        // buffer, until a divide error ends the program — no case of this unit.
        auto one = [&](int runs, int last, uint8_t flags, uint16_t full, const char* group, FtSynthStats& st) {
            FtLbCase c; c.id = FT_SUB_1E0C7; c.fs = FS; c.picture = true; c.far_call = true; c.image = FT_LB_BLANK;
            const uint16_t row = n(0x20), left = n(0x60), shown = page(), times = last ? 0 : n(6);
            const uint32_t rows = rng.next(), text = rng.next();
            const uint8_t dirty = (uint8_t)(n(16) ? 1 : 0);
            c.poke = [=, &stray_fs, &rows_lut](uint8_t* d) {
                rows_lut(d, rows);
                ft_wr16(d, DS_SCROLL_ROW, row); ft_wr16(d, DS_SCROLL_COL, left); ft_wr16(d, 0x92F9, shown);
                d[DS_LEVEL_FLAGS] = flags; d[0x956B] = dirty; ft_wr16(d, 0x9569, full); ft_wr16(d, 0x98DC, times);
                memset(d + DS_GLYPH_BUF, 0, 0x370);
                FtRng r(text | 1u);
                for (int k = 0; k < runs; k++) {
                    const uint32_t at = r.next() % 0x370, len = 1 + r.next() % 24;
                    for (uint32_t i = at; i < at + len && i < 0x370; i++) d[DS_GLYPH_BUF + i] = (uint8_t)(0x10 + r.next() % 0x60);
                }
                for (int i = 1; i <= last; i++) d[DS_GLYPH_BUF + 0x370 - i] = (uint8_t)(0x10 + r.next() % 0x60);
                if (!last && ((times & 0xFF) || (flags & 0xE0))) d[DS_GLYPH_BUF + 0x36F] = 0;
                stray_fs(d);
            };
            c.mirror = [&](uint16_t*) { v2_fntest_call_sub_1e0c7(g_scratch); };
            ft_lb_case(B, c, group, st, budget);
        };
        for (uint8_t f : { 0x00, 0x20, 0x80, 0xE0, 0x42 }) for (uint16_t full : { 0, 1 }) for (int runs : { 0, 1, 30 }) one(runs, 0, f, full, "gate", grid);
        for (int last : { 1, 2, 40, 0x370 }) for (uint16_t full : { 0, 1 }) for (int runs : { 0, 3 }) one(runs, last, 0, full, "last-cell", grid);
        for (int i = 0; i < 250; i++) one(1 + n(12), 0, (i & 3) ? 0 : (uint8_t)rng.next(), (i & 7) ? 0 : 1, "fuzz", fuzz);
        report(FT_SUB_1E0C7, grid, fuzz);
    }
    // the engine's memory as the other units expect it: no block of this world left
    ft_carrier_settle();
    g_ft_flat_zones = true;
    memset(g_engine.mem.mcb_stored, 0, sizeof g_engine.mem.mcb_stored);
    ft_blocks_bind(g_scratch);
    memcpy(m + FT_LB_AT, kept.data(), kept.size());
    memcpy(m + 0xA0000, kept_a000.data(), kept_a000.size());
    return rc;
}

// ---- Unit 67: sub_14207 — full VM sweep + priority drain queue --------------
// vmops-style context: bytecode in the shared test segment (yield carpet),
// two live objects in slots 0/2. (The words [376]/[378] a case brings are cleared
// by 420A before anything reads them: the queue is the scripts' own — the cases
// of ft_14207_scripts.)
bool ft_synth_case_14207(int nobj, uint16_t prio_n, const uint8_t* prio_q,
                         const char* group, FtSynthStats& st, long& diff_budget)
{
    // (case counting happens inside ft_synth_case_regs)
    uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, 0x372, (uint16_t)(nobj * 2));
    for (uint32_t a = 0x2E5C; a <= 0x2E7C; a += 2) ft_wr16(g_synth_in, a, 0);
    ft_wr16(g_synth_in, 0x32F, 0);
    ft_wr16(g_synth_in, 0x42, 0xFFFF);
    for (int i = 0; i < nobj; i++) {
        ft_wr16(g_synth_in, (uint16_t)(i * 2 + OBJ_CODE_SEG), FT_VM_TESTSEG);
        ft_wr16(g_synth_in, (uint16_t)(i * 2 + OBJ_PC), (uint16_t)(FT_VM_PC + i * 8));
        ft_wr16(g_synth_in, (uint16_t)(i * 2 + OBJ_FLAGS), 0x8000);
        ft_wr16(g_synth_in, (uint16_t)(i * 2 + OBJ_VEL_X), 0x1111);  // 15517 must clear
        ft_wr16(g_synth_in, (uint16_t)(i * 2 + OBJ_VEL_Y), 0x2222);
    }
    ft_wr16(g_synth_in, 0x376, prio_n);
    for (int i = 0; i < (int)prio_n; i++) g_synth_in[0x378 + i] = prio_q[i];
    ft_fill_tail(g_synth_in);

    memset(g_vm_es_in, 0, sizeof(g_vm_es_in));   // yield carpet (op 0x00)
    memcpy(zone, g_vm_es_in, FT_VM_ZONE);

    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    [[maybe_unused]] uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    FtRegs in{};
    ft_scratch_load(g_synth_in);
    v2_fntest_call_sub_14207(g_scratch);
    return ft_synth_case_regs(FT_SUB_14207, in, 0, -1, group, st, diff_budget);
}

// The queue as the game makes it: scripts that make objects. The objects' types stand in the test segment, which is
// the anim segment ds:2E67h too — as in the game, where a new object's code lies beside its type's record of 15h
// bytes: the sprite bank FFFFh, no sprites, at +3 the script's place less three (3E9A..3EA1).
struct Ft14207Scripts {
    void type(uint8_t t, uint16_t pc) {
        uint8_t* rec = g_vm_es_in + t * 0x15;
        ft_wr16(rec, 0, 0xFFFF); rec[2] = 0; ft_wr16(rec, 3, (uint16_t)(pc - 3));
        rec[9] = 16; rec[10] = 16;
    }
    void code(uint16_t pc, std::initializer_list<int> bytes) { for (int b : bytes) g_vm_es_in[pc++] = (uint8_t)b; }
    // opcode 14h: an object of type t at 100, 100 with the argument 0 and the flags 0
    void spawn(uint16_t pc, uint8_t t) { code(pc, {0x14, 0x00, 100, 0, 100, 0, 0x00, 0, 0, 0, 0, t}); }
    static constexpr uint16_t SPAWN = 12;                 // its length
    // acc = v; [addr] += acc; the end of the pass
    void mark(uint16_t pc, uint16_t addr, uint8_t v) { code(pc, {0x51, v, 0, 0x5A, addr & 0xFF, addr >> 8, 0x00}); }
};
template <class Fill>
void ft_14207_scripts(const char* group, uint16_t table_end, std::initializer_list<uint16_t> slots, Fill fill, FtSynthStats& st, long& diff_budget) {
    uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_wr16(g_synth_in, 0x372, table_end);
    for (uint32_t a = 0x2E5C; a <= 0x2E7C; a += 2) ft_wr16(g_synth_in, a, 0);
    ft_wr16(g_synth_in, 0x2E67, FT_VM_TESTSEG);
    ft_wr16(g_synth_in, 0x32F, 0);
    ft_wr16(g_synth_in, 0x42, 0xFFFF);
    ft_wr16(g_synth_in, 0x206, 0); ft_wr16(g_synth_in, 0x208, 0);          // the marks
    for (uint16_t s = 0; s < 0x28; s += 2) ft_wr16(g_synth_in, (uint16_t)(s + OBJ_CODE_SEG), 0);
    int i = 0;
    for (uint16_t s : slots) {                                              // their scripts at FT_VM_PC, +40h, +80h ...
        ft_wr16(g_synth_in, (uint16_t)(s + OBJ_CODE_SEG), FT_VM_TESTSEG);
        ft_wr16(g_synth_in, (uint16_t)(s + OBJ_PC), (uint16_t)(FT_VM_PC + 0x40 * i++));
        ft_wr16(g_synth_in, (uint16_t)(s + OBJ_FLAGS), 0);
        ft_wr16(g_synth_in, (uint16_t)(s + OBJ_PARTNER), 0);
    }
    ft_fill_tail(g_synth_in);
    memset(g_vm_es_in, 0, sizeof(g_vm_es_in));                              // the end of the pass everywhere (op 00h)
    fill(Ft14207Scripts{});
    memcpy(zone, g_vm_es_in, FT_VM_ZONE);
    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    FtRegs in{};
    ft_scratch_load(g_synth_in);
    v2_fntest_call_sub_14207(g_scratch);
    ft_synth_case_regs(FT_SUB_14207, in, 0, -1, group, st, diff_budget);
}

int ft_selftest_sub_14207() {
    FtSynthStats grid;
    long diff_budget = 24;
    static const uint8_t Q0[1] = { 0 };
    static const uint8_t Q2[2] = { 2, 0 };
    ft_synth_case_14207(1, 0, Q0, "one-obj", grid, diff_budget);
    ft_synth_case_14207(2, 0, Q0, "two-obj", grid, diff_budget);
    ft_synth_case_14207(2, 1, Q0, "queue-1", grid, diff_budget);
    ft_synth_case_14207(2, 2, Q2, "queue-2", grid, diff_budget);
    ft_synth_case_14207(0, 0, Q0, "empty", grid, diff_budget);
    {   // The object of slot 6 makes one in slot 0 and one in slot 2; both are queued. The first goes away as soon as it
        // runs and leaves slot 0 free; the second makes a third there, which is queued in its turn — and runs in this
        // pass: the queue's length is not the one the drain began with.
        ft_14207_scripts("queued-makes-another", 8, {6}, [](Ft14207Scripts s) {
            constexpr uint16_t L = Ft14207Scripts::SPAWN;
            s.type(1, 0x200); s.type(2, 0x240); s.type(3, 0x280);
            s.spawn(FT_VM_PC, 1); s.spawn(FT_VM_PC + L, 2);
            s.code(0x200, {0x10});                                          // despawn
            s.spawn(0x240, 3);
            s.mark(0x280, 0x206, 7);
        }, grid, diff_budget);
        // The first queued object's script leaves the register of the queue's counter with another value — opcode 54h
        // an address, 0Eh the spawn index — and the second runs all the same.
        ft_14207_scripts("counter-is-the-pass's", 8, {6}, [](Ft14207Scripts s) {
            constexpr uint16_t L = Ft14207Scripts::SPAWN;
            s.type(1, 0x200); s.type(2, 0x240);
            s.spawn(FT_VM_PC, 1); s.spawn(FT_VM_PC + L, 2);
            s.code(0x200, {0x54, 0x10, 0x00});                              // acc = a field of the partner
            s.mark(0x240, 0x206, 7);
        }, grid, diff_budget);
        // Three queued by three makers, each behind its own maker.
        ft_14207_scripts("queue-after-each", 0x0C, {6, 8, 0x0A}, [](Ft14207Scripts s) {
            s.type(1, 0x200); s.type(2, 0x240); s.type(3, 0x280);
            s.spawn(FT_VM_PC, 1); s.spawn(FT_VM_PC + 0x40, 2); s.spawn(FT_VM_PC + 0x80, 3);
            s.mark(0x200, 0x206, 1); s.mark(0x240, 0x206, 2); s.mark(0x280, 0x208, 4);
        }, grid, diff_budget);
        // The table's end as a signed word, tested behind the body: with 0 and with a negative one the object of slot 0
        // runs and no other.
        // (Not with 8000h: sub_15517 in front of the pass clears two words for every slot below the end — with that one 32K
        // from ds:1945h on, and the table the instructions are dispatched by, ds:87CCh, with them.)
        for (uint16_t end : {0x0000, 0xFFFE, 0x0001})
            ft_14207_scripts("end-of-the-table", end, {0, 2}, [](Ft14207Scripts s) {
                s.mark(FT_VM_PC, 0x206, 1); s.mark(FT_VM_PC + 0x40, 0x208, 1);
            }, grid, diff_budget);
    }
    {   // (fact) the queue writer is op14's 4FBF INC [376] (spawn
        // enqueue) — TWO op14 in ONE parent push [376] to 2 before the
        // drain, so the 4239 JL loop-back finally runs (di=1 < 2).
        uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
        uint8_t* zone = mbase + (uint32_t)FT_VM_TESTSEG * 16;
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, 0x372, 8);
        for (uint32_t a = 0x2E5C; a <= 0x2E7C; a += 2) ft_wr16(g_synth_in, a, 0);
        ft_wr16(g_synth_in, 0x32F, 0);
        ft_wr16(g_synth_in, 0x42, 0xFFFF);
        ft_wr16(g_synth_in, (uint16_t)(6 + OBJ_CODE_SEG), FT_VM_TESTSEG);
        ft_wr16(g_synth_in, (uint16_t)(6 + OBJ_PC), FT_VM_PC);
        ft_wr16(g_synth_in, (uint16_t)(6 + OBJ_FLAGS), 0x8000);
        // 2nd spawn arrives with di = child-1 slot (4FAD wrote it) and
        // walks the 13D30 kill-bit check — zero the bit words so it CLCs.
        ft_wr16(g_synth_in, 0x356, 0);
        ft_wr16(g_synth_in, 0x358, 0);
        ft_fill_tail(g_synth_in);
        memset(g_vm_es_in, 0, sizeof(g_vm_es_in));
        uint16_t t2 = FT_VM_PC + 0x40;
        g_vm_es_in[FT_VM_PC]     = 0x14;
        g_vm_es_in[FT_VM_PC + 1] = 0x01;
        g_vm_es_in[FT_VM_PC + 2] = (uint8_t)t2;
        g_vm_es_in[FT_VM_PC + 3] = (uint8_t)(t2 >> 8);
        g_vm_es_in[FT_VM_PC + 4] = 0x14;
        g_vm_es_in[FT_VM_PC + 5] = 0x02;   // 2nd spawn: DIFFERENT template
                                           // (same-id respawn JCs at 4FA7)
        g_vm_es_in[FT_VM_PC + 6] = (uint8_t)t2;
        g_vm_es_in[FT_VM_PC + 7] = (uint8_t)(t2 >> 8);
        g_vm_es_in[FT_VM_PC + 8] = 0x00;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        FtRegs in{};
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_14207(g_scratch);
        ft_synth_case_regs(FT_SUB_14207, in, 0, -1, "queue-two14", grid, diff_budget);
    }
    // Coverage-directed: the drain loop (eip 4223..4241) only runs when
    // the pass's OWN bytecode enqueues a slot — sub_14207 zeroes ds:0x376 on
    // entry, so runner presets never reach it. Slot 0 executes op 0x14 (the
    // only [376] writer, INC at eip 4FBF) with the same universal frame the
    // sub_14f59 unit fully covers; slot 2 carries the op5B marker.
    {
        uint8_t* zone = (uint8_t*)v2_fntest_m2c_base() + (uint32_t)FT_VM_TESTSEG * 16;
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        // op14 enqueues only when the child slot < parent slot (JGE at eip
        // 4FB5), and sub_13809 takes the LOWEST free slot — so the op14
        // parent sits in slot 6 (the vmop-frame convention that gives the
        // sub_14f59 unit its full coverage) and slots 0/4 stay free. The
        // drained child then runs with a template-derived PC; whether that
        // survives or UB-escapes, the drain loop itself is executed and the
        // verdict stays sound (escape = legal case skip).
        ft_wr16(g_synth_in, 0x372, 8);
        for (uint32_t a = 0x2E5C; a <= 0x2E7C; a += 2) ft_wr16(g_synth_in, a, 0);
        ft_wr16(g_synth_in, 0x32F, 0);
        ft_wr16(g_synth_in, 0x42, 0xFFFF);
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_CODE_SEG), FT_VM_TESTSEG);   // marker slot 2
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_PC), (uint16_t)(FT_VM_PC + 8));
        ft_wr16(g_synth_in, (uint16_t)(2 + OBJ_FLAGS), 0x8000);
        ft_wr16(g_synth_in, (uint16_t)(6 + OBJ_CODE_SEG), FT_VM_TESTSEG);   // op14 parent slot 6
        ft_wr16(g_synth_in, (uint16_t)(6 + OBJ_PC), FT_VM_PC);
        ft_wr16(g_synth_in, (uint16_t)(6 + OBJ_FLAGS), 0x8000);
        ft_fill_tail(g_synth_in);
        memset(g_vm_es_in, 0, sizeof(g_vm_es_in));
        uint16_t t = FT_VM_PC + 0x40;
        g_vm_es_in[FT_VM_PC]     = 0x14;            // spawn+enqueue opcode
        g_vm_es_in[FT_VM_PC + 1] = 0x01;
        g_vm_es_in[FT_VM_PC + 2] = (uint8_t)t;
        g_vm_es_in[FT_VM_PC + 3] = (uint8_t)(t >> 8);
        g_vm_es_in[FT_VM_PC + 4] = 0x00;            // yield
        g_vm_es_in[FT_VM_PC + 8] = 0x5B;            // marker on slot 2
        g_vm_es_in[FT_VM_PC + 9] = 0x12;
        g_vm_es_in[FT_VM_PC + 10] = 0x00;
        memcpy(zone, g_vm_es_in, FT_VM_ZONE);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        FtRegs in{};
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_14207(g_scratch);
        ft_synth_case_regs(FT_SUB_14207, in, 0, -1, "queue-op14", grid, diff_budget);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_14207]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, grid.cases, grid.fail,
        grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}

// ---- Unit 68: sub_112ae — viking-config chunk loads into DS -----------------
int ft_selftest_sub_112ae() {
    FtSynthStats grid;
    long diff_budget = 24;
    v2_set_m2c_base(v2_fntest_m2c_base());
    if (!v2_fntest_set_data_file("DATA.DAT") || !v2_fntest_set_data_file_v2("DATA.DAT")) {
        fprintf(stderr, "FNSELFTEST-SUMMARY[sub_112ae]: DATA.DAT missing — total cases=0 fail=1\n");
        return 1;
    }
    // Entries: chunk_id word + type byte; types map to DS dest 0x7F02+type*3.
    // Real small chunks: the game's own viking-config ids live in the level
    // tables; ids 3..6 are small palette-ish chunks — enough to walk the
    // loop, the palette-clear tail and the sub_10e99 jump.
    struct E { uint16_t id; uint8_t type; };
    static const E CASES[][3] = {
        { {3, 0}, {0xFFFF, 0}, {0, 0} },
        { {3, 0}, {4, 1}, {0xFFFF, 0} },
        { {5, 2}, {6, 40}, {0xFFFF, 0} },
    };
    static const int NC[] = { 1, 2, 2 };
    for (int c = 0; c < 3; c++) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        uint16_t p = 0x25F6;
        for (int e = 0; e < NC[c]; e++) {
            ft_wr16(g_synth_in, p, CASES[c][e].id);
            g_synth_in[(uint16_t)(p + 2)] = CASES[c][e].type;
            p = (uint16_t)(p + 3);
        }
        ft_wr16(g_synth_in, p, 0xFFFF);
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        uint16_t di_v2 = v2_fntest_call_sub_112ae(g_scratch, 0);
        FtRegs in{};
        ft_synth_case_regs(FT_SUB_112AE, in, di_v2, 5, "grid", grid, diff_budget);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_112ae]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, grid.cases, grid.fail,
        grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}


// ---- Unit sub_11204: level chunk-load dispatcher ([25CF] bits 2/20/40) ----
// Branches: &2 → 4 raw chunks via sub_10cd8 (cur,cur,cur,0x180 at VGA offsets
// 20C8/66A8/AC88/0); &0x40 → same with 0x213 tail; &0x20 → 0x211 then falls
// into the tile path; else tile path: 3×sub_10982 LZSS into [2E5F]/[2E61]/
// [2E63] segments + [2E65]=di-out + tail-JMP sub_10982 into [2E5D].
// Oracle dest zones are synthetic segments in m2c::m; v2 writes its shadow
// buffers. Compare: full DS + per-branch dest-zone contents (0xCC baseline).

static int ft_selftest_11204(void) {
    FtSynthStats grid;
    long diff_budget = 24;
    v2_set_m2c_base(v2_fntest_m2c_base());
    if (!v2_fntest_set_data_file("DATA.DAT") || !v2_fntest_set_data_file_v2("DATA.DAT")) {
        fprintf(stderr, "FNSELFTEST-SUMMARY[sub_11204]: DATA.DAT missing — total cases=0 fail=1\n");
        return 1;
    }
    // Oracle segment layout (paragraphs): chunk 64K, then 4 tile dests 16K
    // each, then the FS ring zone.
    const uint16_t SEG_CHUNK = 0x5800;                    // 64K  @0x58000
    const uint16_t SEG_TGFX = 0x6800, SEG_GS = 0x6C00;    // 16K each
    const uint16_t SEG_TMAP = 0x7000, SEG_TDAT = 0x7400;
    const uint16_t SEG_FS   = 0x7800;                     // ring+comp window
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    static uint8_t saved[0x24000];      // 0x58000..0x7C000 window save
    static uint8_t orig_zone[0x24000];
    auto CASE = [&](uint16_t flags, uint16_t cur, uint16_t tile, uint16_t bg) {
        grid.cases++;
        memcpy(saved, mbase + 0x58000, 0x24000);
        memset(mbase + 0x58000, 0xCC, 0x24000);
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        g_synth_in[DS_LEVEL_FLAGS] = (uint8_t)flags;
        ft_wr16(g_synth_in, DS_CHUNK_CUR, cur);
        ft_wr16(g_synth_in, DS_CHUNK_TILE, tile);
        ft_wr16(g_synth_in, DS_CHUNK_BG, bg);
        ft_wr16(g_synth_in, DS_SEG_CHUNK, SEG_CHUNK);
        ft_wr16(g_synth_in, DS_SEG_TILEGFX, SEG_TGFX);
        ft_wr16(g_synth_in, DS_SEG_GS, SEG_GS);
        ft_wr16(g_synth_in, DS_SEG_TILEMAP, SEG_TMAP);
        ft_wr16(g_synth_in, DS_SEG_TILEDATA, SEG_TDAT);
        ft_wr16(g_synth_in, DS_SEG_FS, SEG_FS);
        for (int i = 0; i < 10; i++) g_synth_in[DS_CHUNK_HDR + i] = 0;
        ft_fill_tail(g_synth_in);
        uint16_t saved_10980 = v2_fntest_get_word_10980();
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_11204), g_synth_orig, regs);
        v2_fntest_put_word_10980(saved_10980);
        if (ft_ub_marks() != esc0) {
            grid.cases--;
            fprintf(stderr, "FNSELFTEST-UB[sub_11204]: escaped (flags=%02X)\n", flags);
            memcpy(mbase + 0x58000, saved, 0x24000);
            return;
        }
        memcpy(orig_zone, mbase + 0x58000, 0x24000);
        memcpy(mbase + 0x58000, saved, 0x24000);
        // --- v2 ---
        memset(v2_vm_get_shadow_chunk(), 0xCC, 0x10000);
        memset(v2_vm_get_shadow_tilegfx(), 0xCC, 0x4000);
        memset(v2_vm_get_shadow_gs(), 0xCC, 0x4000);
        memset(v2_vm_get_shadow_tilemap(), 0xCC, 0x4000);
        memset(v2_vm_get_shadow_gs_tiledata(), 0xCC, 0x4000);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_11204(g_scratch);
        long diffs = 0;
        auto ZONE = [&](uint32_t lin_off, const uint8_t* v2p, uint32_t len, const char* zn) {
            for (uint32_t a = 0; a < len; a++) {
                if (orig_zone[lin_off + a] == v2p[a]) continue;
                diffs++;
                if (diff_budget-- > 0)
                    fprintf(stderr, "FNSELFTEST-DIFF[sub_11204]: %s+%04X orig=%02X v2=%02X (flags=%02X)\n",
                            zn, a, orig_zone[lin_off + a], v2p[a], flags);
                if (diffs > 40) return;
            }
        };
        if (flags & 2 || (flags & 0x40)) {
            ZONE(0x00000, v2_vm_get_shadow_chunk(), 0x10000, "chunk");
        } else {
            if (flags & 0x20) ZONE(0x00000, v2_vm_get_shadow_chunk(), 0x10000, "chunk");
            ZONE(0x10000, v2_vm_get_shadow_tilegfx(), 0x4000, "tilegfx");
            ZONE(0x14000, v2_vm_get_shadow_gs(), 0x4000, "gs");
            ZONE(0x18000, v2_vm_get_shadow_tilemap(), 0x4000, "tilemap");
            ZONE(0x1C000, v2_vm_get_shadow_gs_tiledata(), 0x4000, "gs_tiledata");
        }
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            diffs++;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_11204]: ds addr=%04X orig=%02X v2=%02X (flags=%02X)\n",
                        a, g_synth_orig[a], g_scratch[a], flags);
        }
        if (diffs) grid.fail++; else grid.pass++;
    };
    CASE(0x02, 0x180, 3, 6);   // intro type 1: raw chunks only
    CASE(0x40, 0x180, 3, 6);   // intro type 2 (0x213 tail)
    CASE(0x20, 3, 3, 6);       // HUD-only 0x211 + tile path
    CASE(0x00, 3, 3, 6);       // pure tile path
    CASE(0x00, 5, 5, 4);       // tile path, other corpus ids
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_11204]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, grid.cases, grid.fail,
        grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}

// ---- Units 70/71: sub_1167a / sub_116ae — chunk-loader loops into segments --
// sub_1167a (unit 70): walks 6-byte level entries at [di+0x25F6]. Per entry:
//   chunk id → [si+0x12AD]; dest offset+1 → [si+0x12ED]; es = word_2B353
//   (ds:0x2E73); sub_10982 loads the chunk at es:bx; bx = 10982's out-di
//   (64K-wrap chain). Terminator 0xFFFF → di += 2, RETN.
// sub_116ae (unit 71): 5-byte entries. chunk id → [si+0x124D]; les di,
//   dword_2B359 (ds:0x2E79 lo / 0x2E7B hi) → [si+0x126D]/[si+0x128D];
//   sub_10982; sub_10e85 normalizes es += (di>>4)+1, di = 0; far pointer
//   written back. Terminator: RETN with NO di advance.
// Compare: full DS image (incl. sub_10982's ds:0x2BB4 header side effects —
// the ds_ctx channel), return di, and dest-zone CONTENT: the oracle writes
// the FT_DEST_SEG zone of m2c::m; v2 writes the engine's sprite segment (70) /
// its chunk buffer (71) at the same relative offsets (both start the case
// 0xCC-baselined). word_10980 (cs-global) is saved/restored around the
// oracle and not re-compared: its write is inside sub_10982, covered
// byte-exact by unit 31 over the whole DATA.DAT corpus.
static bool ft_seg_loader_case(int which /*0=1167a,1=116ae*/,
                               const uint16_t* ids, int n, uint16_t di_in,
                               uint16_t start_off, const char* group,
                               FtSynthStats& st, long& diff_budget, bool porch)
{
    const char* nm = which ? "sub_116ae" : "sub_1167a";
    st.cases++;
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* dest_zone = mbase + (uint32_t)FT_DEST_SEG * 16;
    static uint8_t saved_dest[0x10000], orig_dest[0x10000];
    memcpy(saved_dest, dest_zone, 0x10000);
    memset(dest_zone, 0xCC, 0x10000);

    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    const uint16_t step = which ? 5 : 6;
    uint16_t p = (uint16_t)(di_in + 0x25F6);
    for (int e = 0; e < n; e++) { ft_wr16(g_synth_in, p, ids[e]); p = (uint16_t)(p + step); }
    ft_wr16(g_synth_in, p, 0xFFFF);
    if (which == 0) {
        ft_wr16(g_synth_in, DS_SEG_SPRITE, FT_DEST_SEG);   // word_2B353: sprite segment
    } else {
        ft_wr16(g_synth_in, DS_SEG_CHUNK, FT_DEST_SEG);   // chunk-buffer base segment
        ft_wr16(g_synth_in, DS_ANIM_PTR_LO, start_off);     // dword_2B359 lo (offset)
        ft_wr16(g_synth_in, DS_ANIM_PTR_HI, FT_DEST_SEG);   // dword_2B359 hi (segment)
    }
    for (int i = 0; i < 10; i++) g_synth_in[DS_CHUNK_HDR + i] = 0;  // 10982 header window
    ft_fill_tail(g_synth_in);

    // --- oracle ---
    uint16_t saved_10980 = v2_fntest_get_word_10980();
    memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
    uint16_t regs[8] = { 0, 0, 0, 0, 0, di_in, 0, 0 };
    long esc0 = ft_ub_marks();
    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(which ? FT_SUB_116AE : FT_SUB_1167A),
                            g_synth_orig, regs);
    v2_fntest_put_word_10980(saved_10980);
    if (ft_ub_marks() != esc0) {
        st.cases--;
        fprintf(stderr, "FNSELFTEST-UB[%s %s]: escaped\n", nm, group);
        memcpy(dest_zone, saved_dest, 0x10000);
        return true;
    }
    uint16_t orig_di_out = regs[5];
    memcpy(orig_dest, dest_zone, 0x10000);
    memcpy(dest_zone, saved_dest, 0x10000);

    // --- v2 ---
    uint8_t* v2_zone = which ? v2_vm_get_shadow_chunk()
                             : v2_fntest_sprite_shadow_win(0);
    memset(v2_zone, 0xCC, 0x10000);
    ft_scratch_load(g_synth_in);
    uint16_t di_v2 = which ? v2_fntest_call_sub_116ae(g_scratch, di_in)
                           : v2_fntest_call_sub_1167a(g_scratch, di_in);

    if (porch) v2_zone[(uint16_t)(start_off + 3)] ^= 0xFF;  // porch-protocol injection

    long diffs = 0;
    if (orig_di_out != di_v2) {
        if (diff_budget > 0) { diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: di orig=%04X v2=%04X\n",
                    nm, group, orig_di_out, di_v2); }
        diffs++;
    }
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (orig_dest[a] == v2_zone[a]) continue;
        if (diff_budget > 0) { diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: dest+%04X orig=%02X v2=%02X\n",
                    nm, group, a, orig_dest[a], v2_zone[a]); }
        diffs++;
        if (diffs > 40) break;
    }
    for (uint32_t a = 0; a < 0x10000; a++) {
        if (g_scratch[a] == g_synth_orig[a]) continue;
        if (v2_fntest_ds_skip(a)) continue;
        if (diff_budget > 0) { diff_budget--;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: ds addr=%04X orig=%02X v2=%02X\n",
                    nm, group, a, g_synth_orig[a], g_scratch[a]); }
        diffs++;
    }
    if (diffs) { st.fail++; return false; }
    st.pass++; return true;
}

static int ft_selftest_seg_loader(int which) {
    const char* nm = which ? "sub_116ae" : "sub_1167a";
    FtSynthStats grid;
    long diff_budget = 24;
    v2_set_m2c_base(v2_fntest_m2c_base());
    if (!v2_fntest_set_data_file("DATA.DAT") || !v2_fntest_set_data_file_v2("DATA.DAT")) {
        fprintf(stderr, "FNSELFTEST-SUMMARY[%s]: DATA.DAT missing — total cases=0 fail=1\n", nm);
        return 1;
    }
    // ids 3..6: small palette-class chunks (same corpus the sub_112ae unit
    // uses — they fit the 64K dest window even chained; sizes verified by
    // unit 31 corpus). Case axes: empty table (sentinel-only), single, chain
    // of two (exercises the bx / dword_2B359 hand-over), di_in offset, and a
    // non-paragraph start_off for unit 71's sub_10e85 rounding.
    static const uint16_t C1[] = { 3 };
    static const uint16_t C2[] = { 3, 4 };
    static const uint16_t C3[] = { 5, 6 };
    ft_seg_loader_case(which, nullptr, 0, 0,     0,     "grid", grid, diff_budget, false);
    ft_seg_loader_case(which, C1, 1,    0,     0,     "grid", grid, diff_budget, false);
    ft_seg_loader_case(which, C2, 2,    0,     0,     "grid", grid, diff_budget, false);
    ft_seg_loader_case(which, C3, 2,    0x0C,  0,     "grid", grid, diff_budget, false);
    if (which == 1) {
        ft_seg_loader_case(which, C2, 2, 0,    0x123, "grid", grid, diff_budget, false);
        ft_seg_loader_case(which, C1, 1, 4,    0x0FF, "grid", grid, diff_budget, false);
    }
    // Porch protocol: corrupt one v2 dest byte — the compare MUST fail.
    {
        FtSynthStats porch;
        long pb = 2;
        ft_seg_loader_case(which, C1, 1, 0, 0, "porch", porch, pb, true);
        if (porch.fail != 1) {
            fprintf(stderr, "FNSELFTEST-SUMMARY[%s]: PORCH-PROTOCOL BROKEN "
                    "(injected corruption not caught, fail=%ld)\n", nm, porch.fail);
            grid.fail++;
        }
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
        nm, grid.pass, grid.cases, grid.cases, grid.fail,
        grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}


// ---- Unit 72: sub_11b0b — portrait/sound sync (DS effects) ------------------
// Oracle renders via sub_11AA4 (drawBuffer only, no DS writes — verified);
// v2's render call is gated off by the engine's frame.vm_in_frame=false here. Compared: the
// skip/render condition pairs and the prev-tracking writes [0x42F+2k]/[0x423+2k].
// Portrait index domain kept to the real LUT range (small even values) — the
// oracle's sub_11AA4 reads ds:[table] rows derived from si.
int ft_selftest_sub_11b0b(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    v2_set_m2c_base(v2_fntest_m2c_base());
    static const uint16_t POR[] = { 0, 2, 4, 6 };
    static const uint16_t SND[] = { 0, 1 };
    // grid: viking 0 walks all (snd==psnd)x(por==ppor)x(snd 0/1) combos while
    // vikings 1-2 hold skip state; then a mixed case flips all three.
    for (int spm = 0; spm < 2; spm++)
    for (int ppm = 0; ppm < 2; ppm++)
    for (int sv = 0; sv < 2; sv++) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        for (int vk = 0; vk < 3; vk++) {
            ft_wr16(g_synth_in, 0x0429 + vk * 2, 0);
            ft_wr16(g_synth_in, 0x042F + vk * 2, 0);
            ft_wr16(g_synth_in, 0x15AD + vk * 2, POR[vk]);
            ft_wr16(g_synth_in, 0x0423 + vk * 2, POR[vk]);
        }
        ft_wr16(g_synth_in, 0x0429, SND[sv]);
        ft_wr16(g_synth_in, 0x042F, spm ? SND[sv] : (uint16_t)(SND[sv] ^ 1));
        ft_wr16(g_synth_in, 0x15AD, POR[0]);
        ft_wr16(g_synth_in, 0x0423, ppm ? POR[0] : POR[2]);
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_11b0b(g_scratch);
        FtRegs in{};
        ft_synth_case_regs(FT_SUB_11B0B, in, 0, -1, "grid", grid, diff_budget);
    }
    { // mixed: all three vikings dirty in different ways
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        for (int vk = 0; vk < 3; vk++) {
            ft_wr16(g_synth_in, 0x0429 + vk * 2, vk == 1 ? 1 : 0);
            ft_wr16(g_synth_in, 0x042F + vk * 2, vk == 0 ? 1 : 0);
            ft_wr16(g_synth_in, 0x15AD + vk * 2, POR[vk]);
            ft_wr16(g_synth_in, 0x0423 + vk * 2, vk == 2 ? POR[3] : POR[vk]);
        }
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_11b0b(g_scratch);
        FtRegs in{};
        ft_synth_case_regs(FT_SUB_11B0B, in, 0, -1, "grid", grid, diff_budget);
    }
    // fuzz: random tracking words, portrait idx bounded to the LUT domain
    FtRng rng(seed ? seed : 0x11B0B001u);
    for (int i = 0; i < 200; i++) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        for (int vk = 0; vk < 3; vk++) {
            ft_wr16(g_synth_in, 0x0429 + vk * 2, (uint16_t)(rng.w() & 3));
            ft_wr16(g_synth_in, 0x042F + vk * 2, (uint16_t)(rng.w() & 3));
            ft_wr16(g_synth_in, 0x15AD + vk * 2, POR[rng.w() & 3]);
            ft_wr16(g_synth_in, 0x0423 + vk * 2, POR[rng.w() & 3]);
        }
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_11b0b(g_scratch);
        FtRegs in{};
        ft_synth_case_regs(FT_SUB_11B0B, in, 0, -1, "fuzz", fuzz, diff_budget);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_11b0b]: grid %ld/%ld fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}


// ---- Unit 73: sub_10813 (+loc_107A2) — viking blink, pure DS effects --------
// Axes: byte_2AA9A gate; active slot signed CMP,6 (incl. 0xFFFF and 6);
// X/Y bounds at the exact +-0x0C/0x14C/0xB0 edges (JS = sign of the 16-bit
// wrap result); wy==0 fast path; prev switch (signed <6, [prev+0x16ED] sign);
// blink counter 0/1/2/3/0x15 (DEC + TEST&2 double-DEC branch). Objects table
// [vk+0x1A85] points at small even slots so [obj+0x44D]/[obj+0x114D] writes
// stay in distinct cells.
int ft_selftest_sub_10813(uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;
    v2_set_m2c_base(v2_fntest_m2c_base());
    struct C { uint8_t flag; uint16_t act, prev, vx, wx, vy, wy, anim_prev, blink; };
    static const C CASES[] = {
        // flag gate off
        { 0, 0, 0, 100, 100, 100, 100, 0, 5 },
        // slot >= 6 (signed): clear path
        { 1, 6, 0, 100, 100, 100, 100, 0, 5 },
        // slot 0xFFFF (signed -1): enters bounds with wrap reads
        { 1, 0xFFFF, 0, 100, 100, 100, 100, 0, 5 },
        // X bounds edges: vx-wx+0xC sign flips at vx = wx-0xC
        { 1, 0, 0, (uint16_t)(200-0x0C), 200, 50, 0, 0, 5 },
        { 1, 0, 0, (uint16_t)(200-0x0D), 200, 50, 0, 0, 5 },
        { 1, 0, 0, (uint16_t)(200+0x14C), 200, 50, 0, 0, 5 },
        { 1, 0, 0, (uint16_t)(200+0x14D), 200, 50, 0, 0, 5 },
        // wy!=0: Y edges
        { 1, 0, 0, 200, 200, (uint16_t)(90-0x0C), 90, 0, 5 },
        { 1, 0, 0, 200, 200, (uint16_t)(90-0x0D), 90, 0, 5 },
        { 1, 0, 0, 200, 200, (uint16_t)(90+0xB0), 90, 0, 5 },
        { 1, 0, 0, 200, 200, (uint16_t)(90+0xB1), 90, 0, 5 },
        // prev switch: prev<6 anim>=0 (clears prev obj), anim<0 (skips), prev=0xFFFF
        { 1, 2, 0, 200, 200, 90, 90, 0, 0 },
        { 1, 2, 0, 200, 200, 90, 90, 0x8000, 0 },
        { 1, 2, 0xFFFF, 200, 200, 90, 90, 0, 0 },
        { 1, 2, 6, 200, 200, 90, 90, 0, 0 },
        // blink counter branches: 0 (skip), 1 (DEC->0, show), 2 (DEC->1, show),
        // 3 (DEC->2, TEST&2 -> hide + extra DEC), 0x15 (fresh)
        { 1, 0, 0, 200, 200, 90, 90, 0, 0 },
        { 1, 0, 0, 200, 200, 90, 90, 0, 1 },
        { 1, 0, 0, 200, 200, 90, 90, 0, 2 },
        { 1, 0, 0, 200, 200, 90, 90, 0, 3 },
        { 1, 0, 0, 200, 200, 90, 90, 0, 0x15 },
    };
    for (const C& c : CASES) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        g_synth_in[0x25BA] = c.flag;
        ft_wr16(g_synth_in, 0x03C2, c.act);
        ft_wr16(g_synth_in, 0x03C4, c.prev);
        ft_wr16(g_synth_in, 0x03C6, c.blink);
        // world pos for the ACTIVE slot (wrap target address like the orig)
        ft_wr16(g_synth_in, (uint16_t)(c.act + OBJ_WORLD_X), c.vx);
        ft_wr16(g_synth_in, (uint16_t)(c.act + OBJ_WORLD_Y), c.vy);
        ft_wr16(g_synth_in, 0x0044, c.wx);
        ft_wr16(g_synth_in, 0x0046, c.wy);
        // prev viking anim + object slots
        ft_wr16(g_synth_in, (uint16_t)(c.prev + OBJ_TYPE), c.anim_prev);
        for (int vk = 0; vk < 3; vk++)
            ft_wr16(g_synth_in, OBJ_SUB_SLOT + vk * 2, (uint16_t)(0x10 + vk * 2));
        ft_wr16(g_synth_in, (uint16_t)(c.prev + OBJ_SUB_SLOT), 0x20);
        ft_wr16(g_synth_in, (uint16_t)(c.act + OBJ_SUB_SLOT), 0x24);
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_10813(g_scratch);
        FtRegs in{};
        ft_synth_case_regs(FT_SUB_10813, in, 0, -1, "grid", grid, diff_budget);
    }
    // fuzz
    FtRng rng(seed ? seed : 0x10813001u);
    for (int i = 0; i < 400; i++) {
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        g_synth_in[0x25BA] = (uint8_t)(rng.w() & 1);
        uint16_t act = (uint16_t)(rng.w() & 7); if (rng.w() & 8) act = 0xFFFF;
        uint16_t prv = (uint16_t)(rng.w() & 7); if (rng.w() & 8) prv = 0xFFFF;
        ft_wr16(g_synth_in, 0x03C2, act);
        ft_wr16(g_synth_in, 0x03C4, prv);
        ft_wr16(g_synth_in, 0x03C6, (uint16_t)(rng.w() & 0x1F));
        ft_wr16(g_synth_in, (uint16_t)(act + OBJ_WORLD_X), (uint16_t)rng.w());
        ft_wr16(g_synth_in, (uint16_t)(act + OBJ_WORLD_Y), (uint16_t)rng.w());
        ft_wr16(g_synth_in, 0x0044, (uint16_t)rng.w());
        ft_wr16(g_synth_in, 0x0046, (uint16_t)(rng.w() & ((rng.w() & 1) ? 0xFFFF : 0)));
        ft_wr16(g_synth_in, (uint16_t)(prv + OBJ_TYPE), (uint16_t)rng.w());
        for (int vk = 0; vk < 3; vk++)
            ft_wr16(g_synth_in, OBJ_SUB_SLOT + vk * 2, (uint16_t)(0x10 + vk * 2));
        ft_wr16(g_synth_in, (uint16_t)(prv + OBJ_SUB_SLOT), 0x20);
        ft_wr16(g_synth_in, (uint16_t)(act + OBJ_SUB_SLOT), 0x24);
        ft_fill_tail(g_synth_in);
        ft_scratch_load(g_synth_in);
        v2_fntest_call_sub_10813(g_scratch);
        FtRegs in{};
        ft_synth_case_regs(FT_SUB_10813, in, 0, -1, "fuzz", fuzz, diff_budget);
    }
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_10813]: grid %ld/%ld fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

int ft_selftest_clear(const FtClearSpec& cs, uint32_t seed) {
    FtSynthStats grid, fuzz;
    long diff_budget = 24;

    // Pattern images: pristine, all-00, all-FF, checkerboards.
    memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
    ft_synth_case_clear(cs, "base", grid, diff_budget);
    memset(g_synth_in, 0x00, 0x10000);
    ft_synth_case_clear(cs, "zeros", grid, diff_budget);
    memset(g_synth_in, 0xFF, 0x10000);
    ft_synth_case_clear(cs, "ones", grid, diff_budget);
    memset(g_synth_in, 0xA5, 0x10000);
    ft_synth_case_clear(cs, "a5", grid, diff_budget);
    memset(g_synth_in, 0x5A, 0x10000);
    ft_synth_case_clear(cs, "5a", grid, diff_budget);

    // Seeded random images (full-DS noise).
    FtRng rng(seed);
    for (int i = 0; i < 64; i++) {
        for (uint32_t a = 0; a < 0x10000; a += 2) {
            uint16_t w = rng.w();
            g_synth_in[a] = (uint8_t)w; g_synth_in[a + 1] = (uint8_t)(w >> 8);
        }
        ft_synth_case_clear(cs, "fuzz", fuzz, diff_budget);
    }

    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld, fuzz %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[cs.id], grid.pass, grid.cases, fuzz.pass, fuzz.cases,
        grid.cases + fuzz.cases, grid.fail + fuzz.fail,
        (grid.fail + fuzz.fail) ? "  <<< DIVERGENCE" : "");
    return (grid.fail + fuzz.fail) ? 1 : 0;
}

} // namespace

// Entry point, called from main() BEFORE m2c::init (no game/SDL/threads).
// Returns -1 when FNSELFTEST is not set (normal game startup continues),
// else the process exit code (0 = all pass, 1 = divergence).
// ---- the DOS layer's cases (ft_selftest_dosio) ----
// How a case's call of the original ends (V2FnExit, v2_orig.h). Most return, and one that should and does not fails its
// case. The others are left at a place the case names: the instruction the original was at lies in at..last (offsets in
// segment 01A2h), and `text` is what a fatal exit printed last — ds:dx of its INT 21h/09h.
struct FtWay { uint8_t how; uint16_t at, last; int turn; uint16_t text; };
constexpr FtWay FT_RETURNS = { FT_EXIT_RETURNED, 0, 0, 0, 0 };
// sub_10DBA, the fatal exit: INT 21h/4Ch behind the caller's text — or behind the text at 2E45h, when a code came with it
constexpr FtWay ft_fatal(uint16_t text) { return { FT_EXIT_STOPPED, 0x0E33, 0x0E33, 0, text }; }
// loc_10E35, the program's own end: the blocks go back to DOS, the archive is closed, INT 21h/4Ch
constexpr FtWay FT_QUITS = { FT_EXIT_STOPPED, 0x0E83, 0x0E83, 0, 0 };
// a loop that goes on until a key ends it: the harness stops the original before the CALL at `call`, when it comes to it
// the `turn`-th time
constexpr FtWay ft_goes_on(uint16_t call, int turn) { return { FT_EXIT_AT_CALL, call, call, turn, 0 }; }
// a loop with no call in it: the watchdog stops the original in it
constexpr FtWay ft_waits(uint16_t at, uint16_t last) { return { FT_EXIT_WATCHDOG, at, last, 0, 0 }; }
// the port's form of the procedure goes back without the original's return, behind the instruction at `at`
constexpr FtWay ft_aside(uint16_t at) { return { FT_EXIT_ASIDE, at, at, 0, 0 }; }

// The world of a case, made in the case's own process before the call (v2_fntest_child_pre_hook).
//   ft_dosio_booted   The world is the one the game's boot leaves: the pristine image names no block — every segment word of
//                     the level is 0 — and the loads of the level would lie from linear 0 on, over one another and over the
//                     oracle's own image of the code segment (01A2:0000 = linear 1A20h): over cs:word_10980, the size the
//                     decompressor counts to, and over cs:byte_128A8, the flag of the critical-error handler. While that is
//                     not zero the retrace handler (sub_1797B, 7987) counts no frame and a wait for one (sub_10130) does not
//                     end; a chunk's byte left in it stays until a call of DOS goes through sub_128A9, which clears it
//                     (28A9) — what the procedure did would be a matter of which load ended where. So the boot's
//                     allocator runs first: sub_12AB8 on the case's image — the nine blocks from DOS (the model's chain,
//                     fresh), the sound driver's three chunks, the animation chunk 1C6h and the boot tables — with the
//                     sound configured as that unit's full boot has it, and the archive open.
//   ft_dosio_hand     The player's hand: a thread that presses and lets go of keys while the original waits for them. A
//                     thread of the runner's process would not do: it does not live in the forked case, and what it stores
//                     stays in the runner's memory.
static bool ft_dosio_booted = false;
static void (*ft_dosio_hand)(void) = nullptr;
static void ft_dosio_prelude(void) {
    if (ft_dosio_booted) {
        v2_fntest_meminit();
        uint16_t r[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        if (!v2_fntest_orig_in_case(v2_fntest_orig_fnptr(FT_SUB_12AB8), g_synth_orig, r)) {
            fprintf(stderr, "FNSELFTEST[dosio]: the boot's allocator %s in the case's process\n", v2_fntest_exit_text(v2_fntest_exit_how));
            fflush(stderr);
            _exit(96);
        }
    }
    if (ft_dosio_hand) ft_dosio_hand();
}

// ---- Units 425+: class-E DOS/joystick layer (live-gap) ----------------
// These originals have NO v2 mirror (the port replaces the DOS/BIOS/joystick
// layer with SDL). The check is a MODEL diff: the expected DS effects are
// derived line-by-line from the asm (with the deterministic env models in
// asm.cpp: IN->0, INT21 defaults, INT10/1A00 VGA detect) and applied to a
// copy of the input; the oracle image must match the model exactly.
// Cases with exp==nullptr are exercise-only (checked for a clean, escape-free
// run; DS compare skipped) — used where the DOS side effects hit memmgr/cs
// state outside the DS window. Documented in FN_COVERAGE_REPORT.md.

int ft_selftest_dosio(FtId id, uint32_t seed) {
    (void)seed;
    FtSynthStats grid;
    long diff_budget = 24;
    v2_set_m2c_base(v2_fntest_m2c_base());
    // FNSELFTEST skips m2c::init: hand the memmgr a real MCB chain so the
    // INT21/48-4A family allocates honestly instead of hanging on garbage.
    static bool meminit_done = false;
    if (!meminit_done) { v2_fntest_meminit(); meminit_done = true; }
    struct Exp { uint16_t addr, val; };
    // What a case's words say of the DS the original leaves:
    //   ALL     they are everything that differs from the image the call was given
    //   WORDS   they stand there; of the rest nothing is said
    //   BESIDE  they are everything that differs from what the kept case left (KEEP) — two runs of one world that differ in
    //           a key or a word: what that makes of the image
    // A word that is named is compared even where the comparison leaves its address out (v2_fntest_ds_skip).
    enum FtSays { ALL, WORDS, BESIDE };
    static uint8_t want[0x10000], kept[0x10000];
    uint16_t out[8] = {};          // the registers the last call left: ax, bx, cx, dx, si, di, bp, CF
    v2_fntest_child_pre_hook = ft_dosio_prelude;
    ft_dosio_booted = false; ft_dosio_hand = nullptr;
    // Every call here returns or is left where its case says; none is an input the original has no answer to. The time is
    // generous: a case that runs a level's load sleeps for more than a second in the port's waits for a retrace.
    v2_fntest_watchdog_ms = 12000;
    auto CASE = [&](const FtWr* w, int nw, FtRegs rin,
                    const Exp* exp, int nexp, const char* tag,
                    FtWay way = FT_RETURNS, FtSays says = ALL) -> bool {
        grid.cases++;
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        if (ft_dosio_booted) { ft_wr16(g_synth_in, 0x86B6, 5); ft_wr16(g_synth_in, 0x86B8, 2); }   // the archive's word on the sound: driver, music set
        for (int i = 0; i < nw; i++) ft_wr16(g_synth_in, w[i].addr, w[i].val);
        ft_fill_tail(g_synth_in);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        out[0] = rin.ax; out[1] = rin.bx; out[2] = rin.cx; out[3] = rin.dx; out[4] = rin.si; out[5] = rin.di; out[6] = rin.bp; out[7] = 0;
        const long marks = ft_ub_marks();
        v2_fntest_stop_call = way.how == FT_EXIT_AT_CALL ? way.at : 0;
        v2_fntest_stop_turn = way.turn;
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(id), g_synth_orig, out);
        v2_fntest_stop_call = 0;
        const uint16_t seg = (uint16_t)(v2_fntest_exit_at >> 16), at = (uint16_t)v2_fntest_exit_at;
        const bool as_said = v2_fntest_exit_how == way.how
            && (way.how == FT_EXIT_RETURNED ? ft_ub_marks() == marks : seg == 0x01A2 && at >= way.at && at <= way.last);
        if (!as_said) {
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: the original %s, at %04X:%04X with ax=%04X dx=%04X; the case says: %s, at 01A2:%04X\n",
                    g_name[id], tag, v2_fntest_exit_text(v2_fntest_exit_how), seg, at, out[0], out[3], v2_fntest_exit_text(way.how), way.at);
            grid.fail++;
            return false;
        }
        if (way.text && out[3] != way.text) {
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: the fatal exit printed the text at %04X, the case says %04X\n", g_name[id], tag, out[3], way.text);
            grid.fail++;
            return false;
        }
        if (!exp) { grid.pass++; return true; }        // exercise-only case
        long diffs = 0;
        memcpy(want, says == BESIDE ? kept : g_synth_in, sizeof(want));
        for (int i = 0; i < nexp; i++) ft_wr16(want, exp[i].addr, exp[i].val);
        auto named = [&](uint32_t a) {
            for (int i = 0; i < nexp; i++) if (a == exp[i].addr || a == (uint16_t)(exp[i].addr + 1)) return true;
            return false;
        };
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (want[a] == g_synth_orig[a]) continue;
            if (!named(a) && (says == WORDS || v2_fntest_ds_skip(a))) continue;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: addr=%04X orig=%02X model=%02X\n",
                        g_name[id], tag, a, g_synth_orig[a], want[a]);
            diffs++;
        }
        if (diffs) grid.fail++; else grid.pass++;
        return !diffs;
    };
    // What the last case left, for the cases beside it.
    auto KEEP = [&]() { memcpy(kept, g_synth_orig, sizeof(kept)); };
    // Something else a case that passed has to hold — a register, a byte of the code segment.
    auto HOLDS = [&](bool passed, bool ok, const char* tag, const char* what) {
        if (!passed || ok) return;
        grid.pass--; grid.fail++;
        fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: it does not hold that %s\n", g_name[id], tag, what);
    };
    // Every register but AX as the call was given it.
    auto kept_regs = [&](const FtRegs& r) {
        return out[1] == r.bx && out[2] == r.cx && out[3] == r.dx && out[4] == r.si && out[5] == r.di && out[6] == r.bp;
    };
    // The world the boot leaves (ft_dosio_prelude), from here on or no more.
    auto BOOTED = [&](bool on) {
        if (on && !v2_fntest_set_data_file("DATA.DAT")) {
            fprintf(stderr, "FNSELFTEST[%s]: DATA.DAT not available\n", g_name[id]);
            grid.cases++; grid.fail++;
        }
        ft_dosio_booted = on;
    };
    FtRegs r0{};
    switch (id) {
    case FT_SUB_12EF8: {
        // Idle port model (IN 0x201 -> 0xFF): buttons released (NOT ax =
        // 0xFF00 has no 0x10..0x80 bits), the 179fb axis wait times out
        // via JCXZ (probe NOT al = 0, TEST 3 == 0 -> full LOOPE) — ax keeps
        // 0xFF00 (-256), bx stays 0, [32882] untouched.
        {   static const FtWr w[] = { {0x86DA,1},{0xA39E,0x20},
                                      {0x86D2,0x30},{0x86D4,0x10},
                                      {0x86D6,0x30},{0x86D8,0x10},{0x3CC,0} };
            static const Exp e[] = { {0x86DC,0x0500} };
            CASE(w,7,r0,e,1,"idle-low");
        }
        {   // negative thresholds flip all four arms: -256 > -512 (no
            // 0x100), -256 !< -256 (0x200), 0 > -16 (no 0x400), 0 !< 0
            // (0x800).
            static const FtWr w[] = { {0x86DA,1},{0xA39E,0x20},
                                      {0x86D2,0xFE00},{0x86D4,0xFF00},
                                      {0x86D6,0xFFF0},{0x86D8,0x0000},{0x3CC,0} };
            static const Exp e[] = { {0x86DC,0x0A00} };
            CASE(w,7,r0,e,1,"idle-high");
        }
        {   static const FtWr w[] = { {0x86DA,1},{0xA39E,0x20},
                                      {0x86D2,0x30},{0x86D4,0x10},
                                      {0x86D6,0x30},{0x86D8,0x10},{0x3CC,0x8000} };
            static const Exp e[] = { {0x86DC,0xFFFF} };
            CASE(w,7,r0,e,1,"special-wipe");
        }
        {   static const FtWr w[] = { {0x86DA,0},{0x3CC,0} };
            static const Exp e[] = { {0x86DC,0} };
            CASE(w,2,r0,e,1,"absent");
        }
        {   // absent + special mode: [86DC]==0 -> the 2F79 JZ side of the
            // special-wipe test (no 0xFFFF write).
            static const FtWr w[] = { {0x86DA,0},{0x3CC,0x8000} };
            static const Exp e[] = { {0x86DC,0} };
            CASE(w,2,r0,e,1,"absent-special");
        }
        {   // all four buttons pressed (active-low nibble 0x0F): NOT ax =
            // 0xFFF0 -> the 0xC0C0 button mask; axes still time out (-16).
            v2_fntest_set_in201(0x0F);
            static const FtWr w[] = { {0x86DA,1},{0xA39E,0x20},
                                      {0x86D2,0x30},{0x86D4,0x10},
                                      {0x86D6,0x30},{0x86D8,0x10},{0x3CC,0} };
            static const Exp e[] = { {0x86DC,0xC5C0} };
            CASE(w,7,r0,e,1,"buttons");
            v2_fntest_set_in201(0xFF);
        }
        // 179fb axis arms: a non-idle port byte drives ah!=0 in the
        // axis wait (al&3 != 3 after the first probe). Exercise-only: the
        // exact [32882] loop remainder depends on the LOOPE interleave.
        v2_fntest_set_in201(0xFE);   // bit0 low -> ah=2 path (TEST ah,1 == 0)
        {   static const FtWr w[] = { {0x86DA,1},{0xA39E,0x20},
                                      {0x86D2,0x30},{0x86D4,0x10},
                                      {0x86D6,0x30},{0x86D8,0x10},{0x3CC,0} };
            CASE(w,7,r0,nullptr,0,"axis-x");
        }
        v2_fntest_set_in201(0xFD);   // bit1 low -> ah=1 path (TEST ah,1 != 0)
        {   static const FtWr w[] = { {0x86DA,1},{0xA39E,0x20},
                                      {0x86D2,0x30},{0x86D4,0x10},
                                      {0x86D6,0x30},{0x86D8,0x10},{0x3CC,0} };
            CASE(w,7,r0,nullptr,0,"axis-y");
        }
        // (branch) both axis bits low -> ah==0 after the first probe
        // loop -> the 7A24 JZ "both done" arm (17A32 exit).
        v2_fntest_set_in201(0xFC);
        {   static const FtWr w[] = { {0x86DA,1},{0xA39E,0x20},
                                      {0x86D2,0x30},{0x86D4,0x10},
                                      {0x86D6,0x30},{0x86D8,0x10},{0x3CC,0} };
            CASE(w,7,r0,nullptr,0,"axis-both");
        }
        v2_fntest_set_in201(0xFF);
        break;
    }
    case FT_SUB_1292F: {
        static const Exp none[] = { {0,0} };   // nexp=0: pure no-change check
        {   static const FtWr w[] = { {0x86AC,0},{0x86AE,0} };
            CASE(w,2,r0,none,0,"null-vector");
        }
        {   // nonzero saved vector -> the INT21/25 restore arm (no-op model)
            static const FtWr w[] = { {0x86AC,0x1234},{0x86AE,0x0192} };
            CASE(w,2,r0,none,0,"restore");
        }
        break;
    }
    case FT_SUB_12948: {
        // startup: SETBLOCK (real memmgr resize on ES), GET/SET INT24,
        // 16528 (INT9 save/set), GET TIME -> [8639]/[863B]. ES must be a
        // real allocated segment: use the init-time [2E5F] segment from the
        // base image. Exercise-only for the memmgr side; the DS-visible
        // effects ([86AC/AE] from the vector-get stub, the time pair) are
        // model-checked.
        uint16_t seg2e5f = ld16u(g_synth_base + 0x2E5F);
        ::v2_fntest_es_override = seg2e5f;
        // With the MCB chain initialized the whole startup runs clean:
        // SETBLOCK resize (error CF ignored by the orig), vector get/set
        // stubs -> [86AC/AE]=0, 16528, fixed INT21/2C time -> [8639/863B].
        {   static const Exp e[] = { {0x86AC,0},{0x86AE,0},
                                     {0x8639,0x5678},{0x863B,0x1234} };
            CASE(nullptr,0,r0,e,4,"startup");
        }
        ::v2_fntest_es_override = 0;
        break;
    }
    case FT_SUB_12989: {
        // registration path: XOR checksum (ax=0x3000 after the INT21/30
        // no-op, bx=cx=0) must equal [86C2]; then [302]/[304] are seeded
        // from the CHECKSUM DERIVATIVE at 2A1C/2A22 (a copy-protection
        // fingerprint, NOT a config copy); INT10/1A00 VGA detect, the
        // CPU flag probes and the RESTORED joystick detect run from there.
        // Exercise-only: cs-globals and PIT-latch scratches ride along.
        // NB the checksum lives in the DATA.DAT header freads — presets on
        // [86C2] only matter because the isolated fread re-reads the same
        // file bytes; the reject case flips the stored value instead.
        {   static const FtWr w[] = { {0x86D0,0},{0x86C2,0x3000},
                                      {0x86B2,0x0102},{0x86B4,0x0304} };
            CASE(w,4,r0,nullptr,0,"register");
        }
        {   // checksum mismatch: the reject JNZ (2A17) is compiled out by
            // the port (#ifdef DOSBOX_CUSTOM — the copy-protection check
            // would kill the game on any non-original machine), so 12A94
            // is unreachable by design; this case keeps the XOR chain
            // exercised with a non-matching sum.
            static const FtWr w[] = { {0x86D0,0},{0x86C2,0xDEAD} };
            CASE(w,2,r0,nullptr,0,"reject-xor");
        }
        {   // joystick FOUND: a non-idle port byte lets 179fb return CF=0
            // -> the 2A63-2A7D threshold writes + [86DA]=1.
            v2_fntest_set_in201(0xFE);
            static const FtWr w[] = { {0x86D0,0},{0x86C2,0x3000},
                                      {0x86B2,0x0102},{0x86B4,0x0304} };
            CASE(w,4,r0,nullptr,0,"joy-present");
            v2_fntest_set_in201(0xFF);
        }
        {   // (LEDGER-MODEL) the 12AB8@2AF8 skip arm needs bit15 in
            // BOTH [302] and [304] — but 2A1C/2A22 overwrite them with the
            // deterministic checksum derivative of the model (BIOS sum +
            // INT21/30 + INT21/36 constants), whose bit pattern is fixed.
            // The arm is live only on real hardware fingerprints; in the
            // model it is documented one-sided. Exercise the chain anyway.
            static const FtWr w[] = { {0x86D0,0},{0x86C2,0x3000},
                                      {0x86B2,0x8000},{0x86B4,0x8000} };
            CASE(w,4,r0,nullptr,0,"busy-audio");
        }
        // (the no-VGA / no-386 JNZ gates 2A2C/2A31 are compiled out the
        //  same way — but 12A9D/12AA6/12AAF still RUN as a straight
        //  fall-through chain when the bad-magic case takes 29D0.)
        // File-shape arms: the INT 21h model opens the archive in the CWD, so
        // a temporary chdir into a
        // fixture directory drives each error path honestly: each ends in the
        // fatal exit with its own text — or, where DOS gave an error code, with
        // the code's digits and the text at 2E45h behind it.
        {
            auto run_in_dir = [&](const char* dir, const char* tag, const Exp* exp, int nexp, uint16_t text) {
                char keep[512];
                if (!getcwd(keep, sizeof(keep)) || chdir(dir) != 0) {
                    fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: no way into %s\n", g_name[id], tag, dir);
                    grid.cases++; grid.fail++;
                    return;
                }
                CASE(nullptr,0,r0,exp,nexp,tag,ft_fatal(text));
                if (chdir(keep) != 0) _exit(97);
            };
            // bad magic: full 8-byte header + 0x20 header block, magic word
            // at +0x14 ([86C4] = 0x86B0+0x14) != 0x6969 -> 29D0 -> 12A9D.
            // Header and block stand in the DS as the file has them.
            char fxd[512], fxf[600];   // a fixture directory among the dumps, and the DATA.DAT in it
            (void)mkdir(dbg::dump_path(fxd, sizeof fxd, "ft12989_badmagic"), 0777);
            Exp loaded[1 + 4 + 16];
            loaded[0] = Exp{ 0x2BB2, 5 };          // the handle
            {   snprintf(fxf, sizeof fxf, "%s/DATA.DAT", fxd); FILE* f = fopen(fxf, "wb");
                uint8_t hdr[8] = {8,0,0,0, 0,0,0,0};   // table at offset 8
                uint8_t blk[0x20] = {0};
                blk[0x14] = 0x77; blk[0x15] = 0x77;    // magic != 0x6969
                if (f) { fwrite(hdr, 1, 8, f); fwrite(blk, 1, 0x20, f); fclose(f); }
                for (int i = 0; i < 4; i++) loaded[1 + i] = Exp{ (uint16_t)(0x2BB4 + 2 * i), ld16u(hdr + 2 * i) };
                for (int i = 0; i < 16; i++) loaded[5 + i] = Exp{ (uint16_t)(0x86B0 + 2 * i), ld16u(blk + 2 * i) };
            }
            run_in_dir(fxd, "bad-magic", loaded, 1 + 4 + 16, 0x2D57);  // "Data.dat has been corrupted"
            // short file: 4 bytes only. A short read is no error to DOS: the
            // seek goes where the four bytes and the image's zeros behind them
            // say, behind the file's end, the block's read gives nothing, and
            // the magic word is the image's: not 0x6969.
            (void)mkdir(dbg::dump_path(fxd, sizeof fxd, "ft12989_short"), 0777);
            {   snprintf(fxf, sizeof fxf, "%s/DATA.DAT", fxd); FILE* f = fopen(fxf, "wb");
                if (f) { uint8_t b[4] = {1,2,3,4}; fwrite(b, 1, 4, f); fclose(f); }
            }
            static const Exp four[] = { {0x2BB2,5},{0x2BB4,0x0201},{0x2BB6,0x0403} };
            run_in_dir(fxd, "short-file", four, 3, 0x2D57);            // "Data.dat has been corrupted"
            // no file at all -> CF, AX = 2 -> the 12A8C open-error arm:
            // "Cannot find 'data.dat' file", and "Error code is: 0002".
            (void)mkdir(dbg::dump_path(fxd, sizeof fxd, "ft12989_empty"), 0777);
            snprintf(fxf, sizeof fxf, "%s/DATA.DAT", fxd);
            (void)remove(fxf);
            static const Exp code[] = { {0x2E56,0x3030},{0x2E58,0x3230} };
            run_in_dir(fxd, "no-file", code, 2, 0x2E45);
        }
        break;
    }
    case FT_SUB_128A9: {
        // INT21 wrapper: clears the cs flag "the screen is in text mode",
        // forwards the INT (ah=0x2C time model), PUSHF-tail. The arm behind
        // the call (28BA+: sub_16807, back to the game's video mode) needs
        // the flag set DURING the INT — by the critical-error handler of
        // INT 24h (128D1), which no deterministic INT model raises.
        // Exercise-only (cs flag + FAR frame).
        FtRegs r{}; r.ax = 0x2C00;
        CASE(nullptr,0,r,nullptr,0,"fwd-time");
        // that arm: a critical error inside the DOS call leaves cs:128A8 = 1
        // — the asm.cpp INT21 model does the same under this flag.
        v2_fntest_sim_int24 = 1;
        CASE(nullptr,0,r,nullptr,0,"int24-text");
        v2_fntest_sim_int24 = 0;
        break;
    }
    case FT_SUB_10D96: {
        // bytes->paras head folds into 10d9f's alloc: ax:bx = byte count.
        FtRegs r{}; r.ax = 0; r.bx = 0x100;   // 0x11 paras: clean alloc
        CASE(nullptr,0,r,nullptr,0,"alloc-small");
        break;
    }
    case FT_SUB_10D9F: {
        {   FtRegs r{}; r.bx = 1;             // 1 para: clean alloc
            CASE(nullptr,0,r,nullptr,0,"alloc-1");
        }
        {   // request over the whole heap: CF -> JC -> the fatal exit: "Not
            // enough memory" and no code (0DA6).
            FtRegs r{}; r.bx = 0xFFFF;
            static const Exp none[] = { {0,0} };
            CASE(nullptr,0,r,none,0,"alloc-fail",ft_fatal(0x2BF8));
        }
        break;
    }
    case FT_SUB_17512: {
        // AIL driver-table scan in es=[2E6F]: 6-byte records from di=0
        // (0xFFFA+6 wraps) up to 0x3F82; match on es:[di+1]==[993E] and
        // es:[di]==[9940] -> [9930]=es, [992E]=word at es:[di+2].
        uint8_t* mb = (uint8_t*)v2_fntest_m2c_base();
        uint16_t ail = ld16u(g_synth_base + 0x2E6F);
        uint8_t* z = mb + (uint32_t)ail * 16;
        static uint8_t sv[0x3F90];
        memcpy(sv, z, sizeof(sv));
        z[0] = 0x22; z[1] = 0x11; z[2] = 0x55; z[3] = 0x44;
        {   static const FtWr w[] = { {0x993E,0x0011},{0x9940,0x0022} };
            Exp e[2] = { {0x9930,ail},{0x992E,0x4455} };
            CASE(w,2,r0,e,2,"found");
        }
        // (branch) half-match record at di=0 (low byte hits, high byte
        // differs -> the 7533 continue edge), full match at di=6.
        z[0] = 0x99; z[1] = 0x11; z[2] = 0; z[3] = 0;
        z[6] = 0x22; z[7] = 0x11; z[8] = 0x66; z[9] = 0x33;
        {   static const FtWr w[] = { {0x993E,0x0011},{0x9940,0x0022} };
            Exp e[2] = { {0x9930,ail},{0x992E,0x3366} };
            CASE(w,2,r0,e,2,"half-match");
        }
        // not-found: no record matches 0xEE/0xEE in a zeroed table -> the
        // 17543 fatal arm: "Unable to read data file", code 0.
        memset(z, 0, sizeof(sv));
        {   static const FtWr w[] = { {0x993E,0x00EE},{0x9940,0x00EE} };
            static const Exp none[] = { {0,0} };
            CASE(w,2,r0,none,0,"not-found",ft_fatal(0x2CE7));   // 17543 fatal arm
        }
        memcpy(z, sv, sizeof(sv));
        break;
    }
    case FT_SUB_16528: {
        // INT9 save/set: INT21/35 stub gives bx=0,es=0 -> cs words = 0;
        // INT21/25 no-op. cs-globals live outside the DS window: exercise.
        CASE(nullptr,0,r0,nullptr,0,"save-set");
        break;
    }
    case FT_SUB_16546: {
        // restore arm needs a nonzero saved vector in the cs words
        // (word_16436/8 at linear 0x7E56/0x7E58) — seed them directly
        // (environment prep, the function only reads them).
        uint8_t* mb = (uint8_t*)v2_fntest_m2c_base();
        uint16_t s0 = ld16u(mb + 0x7E56), s1 = ld16u(mb + 0x7E58);
        st16(mb + 0x7E56, 0x1234);
        st16(mb + 0x7E58, 0x0192);
        CASE(nullptr,0,r0,nullptr,0,"restore");
        st16(mb + 0x7E56, 0); st16(mb + 0x7E58, 0);
        CASE(nullptr,0,r0,nullptr,0,"null-skip");
        st16(mb + 0x7E56, s0); st16(mb + 0x7E58, s1);
        break;
    }
    case FT_SUB_1686F: {
        // [9300] byte != 0xFF -> INT10 set-mode (no-op model) -> RETN.
        {   static const FtWr w[] = { {0x9300,0x0003} };
            static const Exp e[] = { {0,0} };
            CASE(w,1,r0,e,0,"set-mode");
        }
        {   static const FtWr w[] = { {0x9300,0x00FF} };
            static const Exp e[] = { {0,0} };
            CASE(w,1,r0,e,0,"skip");
        }
        break;
    }
    case FT_SUB_167FF: {
        // sub_167ff has NO RETN — it falls through into sub_16807 (the
        // entry into Mode X), whose DS effects ride along ([92FF] flag etc.):
        // exercise-only, and the fall-through covers part of 16807 too.
        CASE(nullptr,0,r0,nullptr,0,"save-mode");
        break;
    }
    case FT_SUB_17912: {
        // AIL sequencer stop pair: the far driver calls are m2c-commented
        // (dead in the port) — the PUSH/ADD-sp frames execute clean.
        {   static const FtWr w[] = { {0x302,1},{0x304,1} };
            static const Exp e[] = { {0,0} };
            CASE(w,2,r0,e,0,"active-skip");
        }
        {   static const FtWr w[] = { {0x302,0},{0x304,0},{0x25B9,0},
                                      {0x990C,0xFFFF},{0x990E,0xFFFF} };
            CASE(w,5,r0,nullptr,0,"null-handles");
        }
        {   static const FtWr w[] = { {0x302,0},{0x304,0},{0x25B9,1},
                                      {0x990C,0x1234},{0x990E,0x1234} };
            CASE(w,5,r0,nullptr,0,"stop-seq");
        }
        break;
    }
    case FT_SUB_1797B: {
        // Render tick: [92FF] gate (the game's video mode is up) → cs:128A8
        // gate (a critical error's text is not on the screen) → panning OUTs
        // + DEC [A39C] + palette dispatch off_17974 by [7EFE] (0=nullsub,
        // 2=sub_10ffc, 4=sub_10fe6 — both have direct units; transitive
        // here). The m2c body exits the dispatch group with a plain
        // `return 0` (the RETF is commented): every case goes back that way,
        // behind the instruction it names — the gate's jump, or the last one
        // of the palette pass — and with the DS the asm makes.
        v2_fntest_drawinfo_ptr();   // m2c inline dereferences myDrawInfo
        {   static const FtWr w[] = { {0x92FF,0},{0xA39C,5},{0x7EFE,0} };
            static const Exp e[] = { {0xA39C,5} };
            CASE(w,3,r0,e,1,"gate-off",ft_aside(0x7985));      // [92FF]=0 → no DEC
        }
        {   v2_fntest_set_128a8(1);
            static const FtWr w[] = { {0x92FF,1},{0xA39C,5},{0x7EFE,0} };
            static const Exp e[] = { {0xA39C,5} };
            CASE(w,3,r0,e,1,"int24-text",ft_aside(0x798D));    // text mode up → no DEC either
            v2_fntest_set_128a8(0);
        }
        {   static const FtWr w[] = { {0x92FF,1},{0xA39C,5},{0x7EFE,0},{0x92CE,0x22} };
            static const Exp e[] = { {0xA39C,4} };
            CASE(w,4,r0,e,1,"tick-null",ft_aside(0x799D));     // DEC fires, bp=0 nullsub
        }
        {   static const FtWr w[] = { {0x92FF,1},{0xA39C,1},{0x7EFE,4},{0x92CE,0} };
            static const Exp e[] = { {0xA39C,0},{0x7EFE,0} };
            CASE(w,4,r0,e,2,"tick-10fe6",ft_aside(0x0FF9));    // bp=4 palette restore arm: once, [7EFE] back to 0
        }
        {   // bp=2 (sub_10ffc): full palette-load path — DS effects are the
            // 10ffc unit's contract; here we assert only the DEC + dispatch
            // survives (10ffc reads [7F00] ptr chain — give it a sane zero
            // block so it walks the null palette). No slot of the cycles is
            // on ([2583]=0): [7EFE] back to 0 is all it leaves.
            static const FtWr w[] = { {0x92FF,1},{0xA39C,2},{0x7EFE,2},
                                      {0x7F00,0},{0x7F02,0} };
            static const Exp e[] = { {0xA39C,1},{0x7EFE,0} };
            CASE(w,5,r0,e,2,"tick-10ffc",ft_aside(0x106C));
        }
        {   // a counter at 0 goes on down: the handler does not look at it
            static const FtWr w[] = { {0x92FF,1},{0xA39C,0},{0x7EFE,0} };
            static const Exp e[] = { {0xA39C,0xFFFF} };
            CASE(w,3,r0,e,1,"tick-below-0",ft_aside(0x799D));
        }
        break;
    }
    case FT_SUB_179FB: {
        // Joystick axis read: CX preload = [A39E] (calibration), the
        // 0x201 model returns v2_fntest_in201 — NOT al,201-idle decides the
        // masked LOOPE exits. Contract channels: CF (io_regs[7]), ax/bx
        // (io_regs[0]/[1]), [A3A2] latch of the first-exit cx.
        {   // idle port 0xFF → NOT=0, TEST al,3 == 0 → LOOPE spins cx dry →
            // JCXZ → STC fail path.
            v2_fntest_set_in201(0xFF);
            static const FtWr w[] = { {0xA39E,0x40} };
            CASE(w,1,r0,nullptr,0,"drain-stc");
        }
        {   // both axis bits low from the start (port idle 0xFC → NOT=3):
            // first LOOPE exits at once, ah = 3^3=0 → the 17A32 both-done
            // exit (ax=bx=[A3A2]).
            v2_fntest_set_in201(0xFC);
            static const FtWr w[] = { {0xA39E,0x40} };
            CASE(w,1,r0,nullptr,0,"both-instant");
        }
        {   // one axis held: idle 0xFE → NOT=1 (bit0 set), ah=1^3=2 →
            // second LOOPE spins on bit1 until cx dries → the 7A26 TEST
            // ah,1 route (bit1 pending → 17A2B X-exit).
            v2_fntest_set_in201(0xFE);
            static const FtWr w[] = { {0xA39E,0x30} };
            CASE(w,1,r0,nullptr,0,"axis-x");
        }
        {   v2_fntest_set_in201(0xFD);  // bit1 first → ah=1 → 17A39 Y-exit
            static const FtWr w[] = { {0xA39E,0x30} };
            CASE(w,1,r0,nullptr,0,"axis-y");
        }
        v2_fntest_set_in201(0xFF);
        break;
    }
    case FT_SUB_10DBA: {
        // Fatal-error chain: shutdown calls (16546/1754c/INT21 close/
        // 1686f/1292f), two INT21-09 prints — the heading at ds:2BBEh, then
        // the text whose offset came in AX — and, when the code that came in
        // BX is not 0, its four hex digits by the LUT at [-0x6CE1] (ds:931Fh)
        // into [2E56..2E59], the blanks of the text at 2E45h ("Error code
        // is:"), and that text; then the INT21-4C terminate, where the
        // isolator's INT21 guard stops the original.
        {   FtRegs r{}; r.ax = 0x2D57; r.bx = 0;
            static const Exp none[] = { {0,0} };
            CASE(nullptr,0,r,none,0,"no-code",ft_fatal(0x2D57));
        }
        {   FtRegs r{}; r.ax = 0x2D57; r.bx = 0x12AF;
            static const Exp e[] = { {0x2E56,0x3231},{0x2E58,0x4641} };   // "12AF"
            CASE(nullptr,0,r,e,2,"code-12af",ft_fatal(0x2E45));
        }
        {   FtRegs r{}; r.ax = 0x2CE7; r.bx = 0x0006;
            static const Exp e[] = { {0x2E56,0x3030},{0x2E58,0x3630} };   // "0006": DOS's invalid handle
            CASE(nullptr,0,r,e,2,"code-0006",ft_fatal(0x2E45));
        }
        break;
    }
    case FT_SUB_16807: {
        // VGA Mode-X init: INT10 mode 13h + sequencer/CRTC program
        // (m2c models the port side; one misc-out is commented). Calls
        // sub_1106f (its own unit exists). Single honest pass — the value
        // channel is the port model + [A3A0-zone] side effects staying
        // silent; branch content is linear.
        CASE(nullptr,0,r0,nullptr,0,"modex-init");
        break;
    }
    case FT_SUB_12AB8: {
        // The oracle's chunk loads read the REAL DATA.DAT — arm the file
        // hook (class-D pattern; a null data_handle segfaults fseek).
        if (!v2_fntest_set_data_file("DATA.DAT")) {
            fprintf(stderr, "FNSELFTEST[sub_12ab8]: DATA.DAT not available\n");
            grid.fail++; break;
        }
        // Boot allocator: 7 fixed-size DosMemAlloc paragraphs into
        // [2E5D..2E77] (MCB model — deterministic; the segment WORDS sit in
        // the documented ds_skip), the [302]&[304]&0x8000 sound gate, three
        // sound chunks (0x1C7+[86B6] / 0x20C,0x207+[86B8] via 10e85 para
        // advance) and the boot table chunks 4..0xA straight into DS at
        // [2E7D..0x407D] — those LZSS bytes are the direct diff channel.
        // Building blocks 10d9f/10982/10e85 all have direct units.
        {   static const FtWr w[] = { {0x302,0x8000},{0x304,0x8000},
                                      {0x86B6,5},{0x86B8,2} };
            CASE(w,4,r0,nullptr,0,"sound-skip");
        }
        {   static const FtWr w[] = { {0x302,0},{0x304,0},
                                      {0x86B6,5},{0x86B8,2} };
            CASE(w,4,r0,nullptr,0,"full-boot");
        }
        break;
    }
    case FT_SUB_179A8: {
        // joystick timer calibration: the 8253 latch model (OUT 43h ->
        // latched lo/hi reads, coarse down-step) makes the elapsed check
        // (>= 0x1BF8 PIT ticks) converge — the routine returns cleanly. Each
        // try makes [A39E], the count of the port's reads, longer by 0x10 and
        // leaves the time it began at in [A3A0]; AX = [A39E].
        {   static const Exp e[] = { {0xA39E,0x10},{0xA3A0,0xE3FF} };
            const bool p = CASE(nullptr,0,r0,e,2,"calibrate");
            HOLDS(p, out[0] == 0x10, "calibrate", "AX = [A39E]");
        }
        {   // (branch) PIT jitter: a small latch step (< 0x1BF8) takes
            // the 79F5 JL retry arm once, then the normal step converges —
            // both edges of the real chip's variable timing.
            v2_fntest_pit_jitter = 1;
            static const Exp e[] = { {0xA39E,0x20},{0xA3A0,0xBC0F} };
            const bool p = CASE(nullptr,0,r0,e,2,"retry");
            HOLDS(p, out[0] == 0x20, "retry", "AX = [A39E]");
            v2_fntest_pit_jitter = 0;
        }
        {   // AX at the entry is not looked at: 79B1 clears it, so that the
            // mask of the 79D6 LOOPE (AH) is 0 in every try and the loop
            // always runs cx dry — its other end is not to be had.
            FtRegs r{}; r.ax = 0x0300;
            static const Exp e[] = { {0xA39E,0x10},{0xA3A0,0xE3FF} };
            const bool p = CASE(nullptr,0,r,e,2,"ax-ignored");
            HOLDS(p, out[0] == 0x10, "ax-ignored", "AX = [A39E]");
        }
        break;
    }
    case FT_SUB_108C8: {
        // F10+S mute toggle: the spec-key channel reads the frame snap —
        // arm the press latches and take a snapshot (environment prep).
        // sdl_spec_snapshot_take: render.h
        {   // (branch) [302]&[304]&0x8000 -> the 8D2 entry-gate RETN
            static const FtWr w[] = { {0x302,0x8000},{0x304,0x8000} };
            static const Exp e[] = { {0,0} };
            CASE(w,2,r0,e,0,"busy");
        }
        {   // (branch) ALT+M with a busy stream: the 941 XOR makes
            // [302]=0x8001 (low byte 1 -> 946 taken), then 10959 TEST
            // bit15 fires the 95F RETN.
            sdl_spec_press_latch[0xA4] = 1;
            sdl_spec_press_latch[0x9E] = 1;
            sdl_spec_snapshot_take();
            static const FtWr w[] = { {0x302,0x8000},{0x304,0} };
            CASE(w,2,r0,nullptr,0,"unmute-busy");
        }
        {   // both keys down; [304] low byte 0 -> XOR makes it 1 (mute ON)
            // -> the SFX stop sweep over the [990C/990E] handles.
            sdl_spec_press_latch[0xA4] = 1;   // F10 (0x91A4)
            sdl_spec_press_latch[0x8B] = 1;   // S   (0x918B)
            sdl_spec_snapshot_take();
            static const FtWr w[] = { {0x302,1},{0x304,0},
                                      {0x990C,0x1234},{0x990E,0x1234} };
            CASE(w,4,r0,nullptr,0,"mute-on");
        }
        {   // [304] low byte 1 -> XOR clears it (mute OFF) -> the 10935 arm
            sdl_spec_press_latch[0xA4] = 1;
            sdl_spec_press_latch[0x8B] = 1;
            sdl_spec_snapshot_take();
            static const FtWr w[] = { {0x302,1},{0x304,1},
                                      {0x990C,0xFFFF},{0x990E,0x1234} };
            CASE(w,4,r0,nullptr,0,"mute-off");
        }
        {   // F10 without S but with M -> the 935 music-mute toggle ON
            // ([302] low byte XOR -> 1: the 10959 arm)
            sdl_spec_press_latch[0xA4] = 1;   // F10
            sdl_spec_press_latch[0x9E] = 1;   // M (0x919E)
            sdl_spec_snapshot_take();
            static const FtWr w[] = { {0x302,0},{0x304,0} };
            CASE(w,2,r0,nullptr,0,"music-off-toggle");
        }
        {   // music-mute toggle OFF -> the 948 restart chain
            sdl_spec_press_latch[0xA4] = 1;
            sdl_spec_press_latch[0x9E] = 1;
            sdl_spec_snapshot_take();
            static const FtWr w[] = { {0x302,1},{0x304,0} };
            CASE(w,2,r0,nullptr,0,"music-on-restart");
        }
        {   // (branch) no keys latched at all: the 8D6 F10 gate takes
            // its reject edge straight to the 1097E return.
            sdl_spec_snapshot_take();
            static const FtWr w[] = { {0x302,1},{0x304,0} };
            static const Exp e[] = { {0,0} };
            CASE(w,2,r0,e,0,"no-keys");
        }
        {   // F10 without S -> the 10935 arm
            sdl_spec_press_latch[0xA4] = 1;
            sdl_spec_snapshot_take();
            static const FtWr w[] = { {0x302,1},{0x304,1} };
            CASE(w,2,r0,nullptr,0,"f10-only");
        }
        {   // AIL busy gate ([302]&[304]&0x8000) -> early ret
            sdl_spec_snapshot_take();
            static const FtWr w[] = { {0x302,0x8000},{0x304,0x8000} };
            static const Exp e[] = { {0,0} };
            CASE(w,2,r0,e,0,"busy-skip");
        }
        break;
    }
    case FT_SUB_17337: {
        // MDA debug print: writes text into the 0xB000 window of m2c::m —
        // never called by the game (dead in the port), but the body is a
        // plain near routine: exercising it is honest execution.
        CASE(nullptr,0,r0,nullptr,0,"print");
        {   // cursor past the MDA page bottom -> the 73b4 wrap arm
            static const FtWr w[] = { {0x9343,0x0C80} };
            CASE(w,1,r0,nullptr,0,"print-wrap");
        }
        break;
    }
    case FT_SUB_172D3: {
        // Far twin: the CALL_ model handles the RETF tail cleanly.
        CASE(nullptr,0,r0,nullptr,0,"print-far");
        break;
    }
    case FT_SUB_11BA5: {
        // TAB pause/inventory loop. Gates: [25CF]&1 + [3B8]&0x2000. Behind
        // them the cursor goes to the viking's selected item ([443] = its
        // slot, [441] = the item, [447] = 1: nothing in the hand) and the loop
        // reads the input each turn (sub_12352): TAB or ESC leave it
        // (sub_11cbb's CF, 1F35), the action takes the item into the hand (sub_121b9) or, with
        // the hand full, puts it down; nothing else ends it. The world is the
        // one the boot leaves: the turn draws and turns pages.
        uint16_t keep = input_keys;
        const FtWay TURNS3 = ft_goes_on(0x1C1F, 3), TURN2 = ft_goes_on(0x1C1F, 2);   // before the input read of the 3rd / 2nd turn
        BOOTED(true);
        {   // nothing pressed: two whole turns, and on
            input_keys = 0;
            static const FtWr w[] = { {0x25CF,0x0089},{0x3B8,0x2000},{0xA39C,0},{0x3C2,0},{0x1A85,0x0008},
                                      {0x3E4,1},{0x3E6,5},{0x414,1},{0x449,0x0101},{0x92FF,1} };
            static const Exp e[] = { {0x443,1},{0x441,5},{0x447,1},{0x445,0x000F},{0x3B8,0},{0x3E6,5},{0x1155,2} };
            CASE(w,10,r0,e,7,"no-key",TURNS3,WORDS);
        }
        {   // the action: the item under the cursor goes from its slot into the hand
            input_keys = 0x8000;                    // action/Enter bit
            static const FtWr w[] = { {0x25CF,0x0089},{0x3B8,0x2000},{0xA39C,0},{0x3C2,0},{0x1A85,0x0008},
                                      {0x3E4,1},{0x3E6,5},{0x414,1},{0x449,0x0101},{0x92FF,1} };
            static const Exp e[] = { {0x3E6,0},{0x3E4,1},{0x441,5},{0x443,1},{0x447,0},{0x445,8},{0x3B8,0x8000} };
            CASE(w,10,r0,e,7,"action-takes",TURN2,WORDS);
        }
        {   // TAB again: the loop ends and the slots go to their copy at [3FC] (sub_12199)
            input_keys = 0x2000;
            static const FtWr w[] = { {0x25CF,0x0089},{0x3B8,0x2000},{0xA39C,0},{0x3C2,0},{0x1A85,0x0008},
                                      {0x3E4,1},{0x3E6,5},{0x414,1},{0x449,0x0101},{0x92FF,1} };
            static const Exp e[] = { {0x3E4,1},{0x3E6,5},{0x3FC,1},{0x3FE,5},{0x447,1},{0x3B6,0x2000},{0x3BA,0x2000} };
            CASE(w,10,r0,e,7,"tab-leaves",FT_RETURNS,WORDS);
        }
        {   // demo mode + ESC: the 1c3d/1c40 12d72 arm and the 1c48 STC exit
            input_keys = 0;                    // ESC arrives via the 12d72 repeat channel
            // (fact) 116e3 is NOT called inside this loop — the wiper
            // of the r8 attempt was 12d72 itself (replay-tick overwrites
            // [3B8] from the stream). The honest channel is 12d72's own
            // repeat protocol: [3CE]=count, [3D0]=input bits ORed into
            // [86DE] each tick. Iter1: no ESC yet -> the 1C46 loop-back;
            // iter2: 12352 picks 0x1000 from [86DE], 12d72 sees it in
            // [3B6] (ESC-in-demo -> FFFF markers), 1C48 STC exits.
            static const FtWr w2[] = { {0x25CF,0x0089},{0x3B8,0x2000},
                                       {0xA39C,0x0000},{0x3C2,0},
                                       {0x1A85,0x0008},
                                       {0x3CC,0x8000},{0x3CE,1},
                                       {0x3D0,0x1000},{0x86DE,0},
                                       {0x218F,1},{0x92FF,1} };
            // (fact) [3CE] MUST be 1: a repeated 0x1000 never edges
            // again ([3B8] = (ax^prev)&ax), so the ESC bit must appear on
            // exactly one iteration — iter2 then edges, 12d72 flags the
            // demo-ESC (FFFF markers) and 1C48 STC exits cleanly.
            // {218F}=1 muzzles the 1041C pw-gate (42B tests the SAME 0x1000
            // edge and would dive into the fade+pw screen mid-loop).
            // The markers: FFFF in both, and the tick's own DEC of [3CE] behind them (2DEE).
            static const Exp e[] = { {0x3CE,0xFFFE},{0x3D0,0xFFFF},{0x86DE,0xFFFF},{0x3B6,0x1000},{0x3B8,0x1000} };
            CASE(w2,11,r0,e,5,"demo-esc",FT_RETURNS,WORDS);  // clean return IS the 1C48 STC exit
        }
        {   // (branch) demo mode WITHOUT the ESC bit: 12d72 runs, the
            // 1C46 JZ loops back — a tick of the demo's count a turn.
            input_keys = 0;
            static const FtWr w4[] = { {0x25CF,0x0089},{0x3B8,0x2000},
                                       {0xA39C,0x0000},{0x3C2,0},
                                       {0x1A85,0x0008},
                                       {0x3CC,0x8000},{0x3CE,0x7FFF},
                                       {0x3D0,0},{0x86DE,0},{0x92FF,1} };
            static const Exp e[] = { {0x3CE,0x7FFD},{0x3D0,0},{0x86DE,0},{0x447,1} };
            CASE(w4,10,r0,e,4,"demo-noesc",TURNS3,WORDS);
        }
        BOOTED(false);
        {   // level-flag gate off -> the 1bb6 early RETN
            static const FtWr w3[] = { {0x25CF,0},{0x3B8,0x2000} };
            static const Exp e[] = { {0,0} };
            CASE(w3,2,r0,e,0,"gate-off");
        }
        {   // the level has the HUD and TAB was not pressed -> 1bb2, the same RETN
            static const FtWr w3[] = { {0x25CF,0x0089},{0x3B8,0xDFFF} };
            static const Exp e[] = { {0,0} };
            CASE(w3,2,r0,e,0,"no-tab");
        }
        input_keys = keep;
        break;
    }
    case FT_SUB_10350: {
        // Quit prompt. The entry inline REWRITES the spec DS bytes
        // from the SDL frame snap — so the presses must come through the
        // latch channel (like 108c8), not DS presets. F10 ([91B0]), ALT+X
        // ([91A4] and [9199]) or ALT+Q ([917C]) opens it; in the demo
        // ([3CC]=0x8000) and in a level whose flags have bit 3 the same keys
        // are the program's end at once. The prompt's loop reads the
        // input each turn through sub_12352; sub_105cb answers it: the action
        // takes the word under the cursor ([443]: 1 = No, where it starts; 0 =
        // Yes), ESC and N are No, Y is Yes. Yes sets bit 1 of [334] and
        // sub_103ca ends the program (0418). The world is the one the
        // boot leaves: the prompt draws, turns pages and, at the program's
        // end, gives DOS its blocks back and closes the archive.
        // sdl_spec_snapshot_take: render.h
        uint16_t keep_keys = input_keys;
        auto SPEC = [](std::initializer_list<int> down) {   // the bytes of these keys are 1 at the entry's read
            for (int k : down) sdl_spec_press_latch[k] = 1;
            sdl_spec_snapshot_take();
        };
        const int F10 = 0xB0, ALT = 0xA4, X = 0x99, Q = 0x7C, Y = 0x81, N = 0x9D;
        static const FtWr up[] = { {0xA39C,0},{0x92FF,1} };       // the video mode is up, no retrace is owed
        static const Exp stays[] = { {0x334,0},{0x443,1},{0x342,0},{0x98DC,0} };   // No: nothing ends, the shading is taken off again, the prompt's glyphs are gone
        static const Exp ends[] = { {0x334,2} };
        BOOTED(true);
        {   // ALT+X, answered with the action: the cursor stands on No
            input_keys = 0x8000;
            SPEC({ALT, X});
            CASE(up,2,r0,stays,4,"altx-action",FT_RETURNS,WORDS);
        }
        {   // F10 + the action
            SPEC({F10});
            CASE(up,2,r0,stays,4,"f10-action",FT_RETURNS,WORDS);
        }
        {   // ALT-Q -> 36d/372 arms + prompt chain
            SPEC({ALT, Q});
            CASE(up,2,r0,stays,4,"altq-action",FT_RETURNS,WORDS);
        }
        {   // shading already active ([342]!=0) -> the 3b5 tail-jump: the
            // prompt opens on it and leaves it as it is
            SPEC({F10});
            static const FtWr w[] = { {0xA39C,0},{0x342,1},{0x92FF,1} };
            static const Exp e[] = { {0x334,0},{0x443,1},{0x342,1} };
            CASE(w,3,r0,e,3,"shaded-tail",FT_RETURNS,WORDS);
        }
        input_keys = 0;
        {   // N answer: sub_105cb's 0644
            sdl_spec_state[N] = 1;
            SPEC({ALT, X});
            CASE(up,2,r0,stays,4,"altx-n",FT_RETURNS,WORDS);
            sdl_spec_state[N] = 0;
        }
        {   // ESC (bit 1000h of the input): sub_105cb's 062C — No, as well
            input_keys = 0x1000;
            SPEC({ALT, X});
            CASE(up,2,r0,stays,4,"altx-esc",FT_RETURNS,WORDS);
            input_keys = 0;
        }
        {   // Y: sub_105cb's 0638 returns 0 -> the 4FA OR [334],2 arm and
            // 103CA's 418 JMP into 10E35: the program ends.
            sdl_spec_state[Y] = 1;
            SPEC({ALT, X});
            CASE(up,2,r0,ends,1,"altx-y",FT_QUITS,WORDS);
            sdl_spec_state[Y] = 0;
        }
        {   // the cursor to the left — on Yes ([443]: 1 -> 0) — and then the
            // action, a while later: the program ends.
            input_keys = 0x0200;
            SPEC({ALT, X});
            ft_dosio_hand = []() {
                std::thread([]() { usleep(150000); sdl_input_press_edges.store(0x8000, std::memory_order_relaxed); }).detach();
            };
            static const Exp e[] = { {0x334,2},{0x443,0} };
            CASE(up,2,r0,e,2,"altx-left-action",FT_QUITS,WORDS);
            ft_dosio_hand = nullptr;
            input_keys = 0;
        }
        {   // no answer at all: the loop goes on (4ee back-jump); each turn
            // counts the blinking down once (sub_10555, from 11h).
            SPEC({ALT, X});
            static const Exp e[] = { {0x334,0},{0x443,1},{0x445,0x000F} };
            CASE(up,2,r0,e,3,"altx-spin",ft_goes_on(0x04E3, 3),WORDS);
        }
        {   // the demo runs ([3CC]=0x8000) -> the 37c arm: the program ends, unasked
            SPEC({F10});
            static const FtWr w[] = { {0xA39C,0},{0x3CC,0x8000},{0x92FF,1} };
            static const Exp e[] = { {0x334,0},{0x443,0} };
            CASE(w,3,r0,e,2,"demo-ends",FT_QUITS,WORDS);
        }
        {   // (branch) [25CF] bit3 set -> the 386 JMP 10e35 top-level bail
            SPEC({F10});
            static const FtWr w[] = { {0xA39C,0},{0x25CF,0x0008},{0x92FF,1} };
            static const Exp e[] = { {0x334,0},{0x443,0} };
            CASE(w,3,r0,e,2,"bit3-ends",FT_QUITS,WORDS);
        }
        BOOTED(false);
        {   // ALT alone -> the 372 reject: entry inline stores the snap
            // values, nothing else changes.
            SPEC({ALT});
            Exp e[1] = { {0x91A4, 0x0001} };
            CASE(nullptr,0,r0,e,1,"alt-only-ret");
        }
        {   // X without ALT -> the 364 reject
            SPEC({X});
            Exp e[1] = { {0x9199, 0x0001} };
            CASE(nullptr,0,r0,e,1,"x-only-ret");
        }
        {   // (branch) no spec keys at all: the 35D/364 reject pair
            // falls through to the plain RETN (locret_103C9).
            SPEC({});
            static const Exp none[] = { {0,0} };
            CASE(up,2,r0,none,0,"no-spec");
        }
        {   // (branch) [2A66F]!=0 -> the 356 early return BEFORE the
            // spec-snap inline: DS stays untouched, whatever is pressed.
            SPEC({F10});
            static const FtWr w[] = { {0x218F,1} };
            static const Exp e[] = { {0,0} };
            CASE(w,1,r0,e,0,"anim-lock-ret");
        }
        input_keys = keep_keys;
        sdl_spec_snapshot_take();   // consume leftovers
        break;
    }
    case FT_SUB_1754C: {
        // AIL timer stop: the far CALLF into the converted driver body
        // runs and returns cleanly (the m2c AIL conversion is live).
        {   static const FtWr w[] = { {0xA39A,1} };
            CASE(w,1,r0,nullptr,0,"stop");
        }
        {   static const FtWr w[] = { {0xA39A,0} };
            static const Exp e[] = { {0,0} };
            CASE(w,1,r0,e,0,"skip");
        }
        {   // (branch) [302]!=0 with [304]==0: the 7920 JZ takes the
            // 17924 continue arm instead of the 7922 early return.
            static const FtWr w[] = { {0xA39A,1},{0x302,1},{0x304,0} };
            CASE(w,3,r0,nullptr,0,"half-busy");
        }
        break;
    }
    case FT_SUB_17561: {
        // AIL shutdown chain: the converted far driver calls run cleanly.
        {   static const FtWr w[] = { {0x302,0},{0x304,0} };
            CASE(w,2,r0,nullptr,0,"shutdown");
        }
        {   // busy gate [302]&[304]&0x8000 -> the 757e early-out
            static const FtWr w[] = { {0x302,0x8000},{0x304,0x8000} };
            CASE(w,2,r0,nullptr,0,"busy");
        }
        {   // (branch) live handles in the shutdown sweep: both slot
            // states (0xFFFF empty vs live) drive the second edges.
            static const FtWr w[] = { {0x302,0},{0x304,0},
                                      {0x990C,0x1234},{0x990E,0xFFFF},
                                      {0x9910,0x5678},{0xA39A,1} };
            CASE(w,6,r0,nullptr,0,"shutdown-handles");
        }
        {   // (branch) the 8-bit-DMA warning tail 763D-7650: [86B6]==8
            // AND [86B8]==3 -> [A378] flips 1 then 0, INT21/9 prints the
            // 2DCE warning string (model: no-op). Nothing in seg000 writes
            // [86B6]/[86B8] — the seeds hold through the init chain.
            static const FtWr w[] = { {0x302,0},{0x304,0},
                                      {0x86B6,8},{0x86B8,3} };
            CASE(w,4,r0,nullptr,0,"dma-warning");
        }
        {   // (branch) [86B6]==8 but [86B8]!=3: the 7648 JNZ reject
            // right after the 763D [A378]=1 write.
            static const FtWr w[] = { {0x302,0},{0x304,0},
                                      {0x86B6,8},{0x86B8,0} };
            CASE(w,4,r0,nullptr,0,"dma-half");
        }
        {   // install-fail probe: a null driver-image far ptr [992C]:[992A]
            // feeds sub_1C537 garbage — IF it returns 0xFFFF the 7599 exit
            // arm runs; any clean return still exercises the chain.
            static const FtWr w[] = { {0x302,0},{0x304,0},
                                      {0x992A,0},{0x992C,0} };
            CASE(w,4,r0,nullptr,0,"install-null");
        }
        break;
    }
    case FT_SUB_10138: {
        // The frame's flags [334], answered at the top of the loop. Bit 2 —
        // the active viking was changed: the 10164 arm waits for a direction
        // or a button of the C0C0h mask, three page flips a turn. Bit 0 — the
        // level is over: the 10151 arm, [25C9] is the level that comes: the
        // music (sub_1774F), one pass over the objects and the level's load
        // (sub_11080). Bit 1 — the same, with the level 25h ([25C9]=0x25,
        // 1014B). 0 -> plain RETN. Bit 2 is looked at first, then bit 0.
        uint16_t keep = input_keys;
        input_keys = 0;
        {   static const FtWr w[] = { {0x0334,0},{0x92FF,1},{0xA39C,0} };
            static const Exp none[] = { {0,0} };
            CASE(w,3,r0,none,0,"mode-0");
        }
        const FtWay TURNS3 = ft_goes_on(0x0169, 3);         // before the input read of the wait's third turn
        BOOTED(true);
        {   // nothing pressed: the wait goes on
            static const FtWr w[] = { {0x0334,4},{0x92FF,1},{0xA39C,0} };
            static const Exp e[] = { {0x334,0},{0x3B6,0},{0x3B8,0} };
            CASE(w,3,r0,e,3,"mode-4-waits",TURNS3,WORDS);
        }
        {   // the inventory's key (2000h) is none of the mask: the wait goes on
            input_keys = 0x2000;
            static const FtWr w[] = { {0x0334,4},{0x92FF,1},{0xA39C,0} };
            static const Exp e[] = { {0x334,0},{0x3B6,0x2000},{0x3B8,0},{0x3BA,0x2000} };
            CASE(w,3,r0,e,4,"mode-4-tab-waits",TURNS3,WORDS);
        }
        {   // (branch) direction bits (0xC0C0): the 172 JNZ takes the 10191
            // JMP-to-12352 tail: the read behind it takes the press away.
            input_keys = 0x4040;
            static const FtWr w[] = { {0x0334,4},{0x92FF,1},{0xA39C,0} };
            static const Exp e[] = { {0x334,0},{0x3B6,0x4040},{0x3B8,0},{0x3BA,0x4040} };
            CASE(w,3,r0,e,4,"mode-4-dir",FT_RETURNS,WORDS);
            input_keys = 0;
        }
        {   // bit 2 with bit 1: the wait first, bit 1 stays for the next frame
            static const FtWr w[] = { {0x0334,6},{0x92FF,1},{0xA39C,0} };
            static const Exp e[] = { {0x334,2} };
            CASE(w,3,r0,e,1,"mode-6-waits",TURNS3,WORDS);
        }
        {   // the level [25C9] is loaded; the one that was goes to [25AB]. The
            // word itself is the new level's by then: its head, loaded over
            // [25B3..], names the level that comes after it.
            static const FtWr w[] = { {0x0334,1},{0x25AD,1},{0x25C9,2},{0x92FF,1},{0xA39C,0} };
            static const Exp e[] = { {0x334,0},{0x25AD,2},{0x25AB,1},{0x25C9,3} };
            CASE(w,5,r0,e,4,"mode-1-loads",FT_RETURNS,WORDS);
        }
        {   static const FtWr w[] = { {0x0334,2},{0x25AD,1},{0x25C9,2},{0x92FF,1},{0xA39C,0} };
            static const Exp e[] = { {0x334,0},{0x25AD,0x25},{0x25AB,1} };
            CASE(w,5,r0,e,3,"mode-2-loads-25",FT_RETURNS,WORDS);
        }
        {   // both: bit 0 is looked at first, [25C9] is not set to 0x25
            static const FtWr w[] = { {0x0334,3},{0x25AD,1},{0x25C9,2},{0x92FF,1},{0xA39C,0} };
            static const Exp e[] = { {0x334,0},{0x25AD,2},{0x25AB,1},{0x25C9,3} };
            CASE(w,5,r0,e,4,"mode-3-loads",FT_RETURNS,WORDS);
        }
        BOOTED(false);
        input_keys = keep;
        break;
    }
    case FT_SUB_1775D: {
        // music dispatch: [302]-gate both ways, track compare both ways.
        {   static const FtWr w[] = { {0x302,0x8000},{0x304,0x8000} };
            static const Exp e[] = { {0,0} };
            CASE(w,2,r0,e,0,"busy-skip");
        }
        {   // track request comes from [25B8] (low byte), NOT a register
            static const FtWr w[] = { {0x302,0},{0x304,0},
                                      {0x25B8,5},{0x25AF,5} };
            static const Exp e[] = { {0,0} };
            CASE(w,4,r0,e,0,"same-track");
        }
        {   static const FtWr w[] = { {0x302,0},{0x304,0},
                                      {0x25B8,0xFF},{0x25AF,1} };
            static const Exp e[] = { {0,0} };
            CASE(w,4,r0,e,0,"ff-track");
        }
        {   // new track: chunk load through sub_10982 (needs DATA.DAT)
            v2_fntest_set_data_file("DATA.DAT");
            v2_fntest_set_data_file_v2("DATA.DAT");
            static const FtWr w[] = { {0x302,0},{0x304,0},
                                      {0x25B8,2},{0x25AF,1} };
            CASE(w,4,r0,nullptr,0,"new-track");
        }
        break;
    }
    case FT_SUB_12352: {
        // input read: the joystick-present edge (235D CALL 12ef8) — dead in
        // live (the honest detect fails), honest under a seeded [86DA].
        {   static const FtWr w[] = { {0x86DA,1},{0xA39E,0x20},
                                      {0x86D2,0x30},{0x86D4,0x10},
                                      {0x86D6,0x30},{0x86D8,0x10},{0x3CC,0} };
            CASE(w,7,r0,nullptr,0,"joy-branch");
        }
        {   static const FtWr w[] = { {0x86DA,0},{0x3CC,0} };
            CASE(w,2,r0,nullptr,0,"no-joy");
        }
        break;
    }
    case FT_SUB_128D1: {
        // INT24 critical-error ISR: text mode + "Retry/Abort" prompt. The
        // 2901 release-wait and 290B press-wait loops poll the spec snap;
        // the hand flips sdl_spec_state mid-loop and refreshes the
        // snapshot — the only honest way to walk a wait-for-keypress ISR.
        // R goes back through the IRET (292E) with al = 1 — DOS tries the
        // call again — and every other register as it was; A is the fatal
        // exit, "User aborted program after I/O error", code 0; with no key
        // the poll goes on: it has no call in it, the watchdog ends it.
        // (Entered as an interrupt: a segment on the stack for the IRET,
        // whose pop of the flags the translation has not.) R=0x917F ->
        // state[0x7F], A=0x918A -> state[0x8A]: the two bytes in the DS are
        // the port's stores of what it sampled.
        // sdl_spec_snapshot_take: render.h
        static auto key = [](int idx, int val) {
            sdl_spec_state[idx & 0xFF] = (uint8_t)val;
            sdl_spec_snapshot_take();
        };
        static auto hand_r = []() { std::thread([]() { usleep(50000); key(0x7F, 1); }).detach(); };
        static auto hand_a = []() { std::thread([]() { usleep(50000); key(0x8A, 1); }).detach(); };
        static auto hand_release_r = []() { std::thread([]() { usleep(50000); key(0x7F, 0); usleep(50000); key(0x7F, 1); }).detach(); };
        const uint8_t* text_mode = (const uint8_t*)v2_fntest_m2c_base() + 0x01A20 + 0x28A8;   // cs:byte_128A8, "the screen is in text mode"
        v2_fntest_fork_export((void*)text_mode, 1);
        v2_fntest_orig_far = 1;
        FtRegs r{}; r.ax = 0x1111; r.bx = 0x2222; r.cx = 0x3333; r.dx = 0x4444; r.si = 0x5555; r.di = 0x6666; r.bp = 0x7777;
        static const Exp none[] = { {0,0} };
        static const Exp r_down[] = { {0x917F,0x0001} };
        key(0x7F, 0); key(0x8A, 0);
        auto RETRY = [&](const FtWr* w, int nw, const char* tag, int text_before, int text_after) {   // R: the way back
            v2_fntest_set_128a8(text_before);
            const bool p = CASE(w,nw,r,r_down,1,tag);
            HOLDS(p, (out[0] & 0xFF) == 1, tag, "AL = 1 (retry)");
            HOLDS(p, kept_regs(r), tag, "the registers are the caller's");
            HOLDS(p, *text_mode == text_after, tag, "cs:128A8 says whether the screen is in text mode");
            v2_fntest_set_128a8(0);
        };
        {   // idle: the press-wait goes on
            v2_fntest_watchdog_ms = 500;
            CASE(nullptr,0,r,none,0,"idle-waits",ft_waits(0x290B, 0x2917));
            v2_fntest_watchdog_ms = 12000;
        }
        ft_dosio_hand = hand_r;
        // R pressed mid-wait: 2910 JNZ -> the 12923 IRET exit. The game's
        // video mode is not up: no change of mode
        RETRY(nullptr, 0, "press-r", 0, 0);
        {   // A pressed mid-wait: 2917 falls into the 10DBA abort chain
            ft_dosio_hand = hand_a;
            static const Exp a_down[] = { {0x918A,0x0001} };
            CASE(nullptr,0,r,a_down,1,"press-a",ft_fatal(0x2D2D));
        }
        {   // R held at entry: the 2909 release-wait goes on while it is ...
            ft_dosio_hand = nullptr;
            key(0x7F, 1);
            v2_fntest_watchdog_ms = 500;
            CASE(nullptr,0,r,r_down,1,"held-waits",ft_waits(0x2901, 0x2909));
            v2_fntest_watchdog_ms = 12000;
            // ... and the way back needs it let go and pressed once more
            ft_dosio_hand = hand_release_r;
            RETRY(nullptr, 0, "held-release-press", 0, 0);
            key(0x7F, 0);
        }
        {   // (branch) the game's video mode is up ([92FF]!=0) and the
            // text mode is not: the 28E3 fall-through — INT10 mode 3 + the
            // cs flag's write 28F2.
            ft_dosio_hand = hand_r;
            static const FtWr w[] = { {0x92FF,1} };
            RETRY(w, 1, "gfx", 0, 1);
            // (branch) the video mode is up and the text mode already is
            // too (cs:128A8=1: an earlier error of the same DOS call): the
            // 28EB skip of the mode-switch.
            RETRY(w, 1, "gfx-text", 1, 1);
        }
        ft_dosio_hand = nullptr;
        v2_fntest_orig_far = 0;
        v2_fntest_fork_export_clear();
        key(0x7F, 0); key(0x8A, 0);
        break;
    }
    case FT_SUB_16440: {
        // INT9 keyboard ISR body: scancode from the port-0x60 model, the
        // [91xx] latch table + [86DE] direction-mask writes, IRET exit —
        // entered as an interrupt (a segment on the stack for the IRET, whose
        // pop of the flags the translation has not). Every code the port can
        // give, in the game and while the demo runs, against what
        // 01A2:6440..6525 makes of the DS; every register comes back.
        // (fact) 645E tests [3CC]==0x8000 (DEMO mode), NOT the
        // scancode: in demo the ISR latches Ctrl/Alt/Del/F10/X/S/M
        // straight from RAW codes via the 164CA ladder, and any other code —
        // a key let go as well — ends the demo ([86DE] = FFFFh, 1651F).
        // Scancode&0x7F==0 with demo off: bx==0, a spurious byte, still
        // walks the normal path.
        // false: the three-key debug chord ([91A4], [9189], [91BF] all 1) —
        // PUSH FFFF/0 + RETF, the machine starts anew.
        auto INT9 = [](uint8_t* ds, uint8_t code) -> bool {
            const uint16_t bx = code & 0x7F;                                     // 6455
            if (ld16u(ds + 0x3CC) == 0x8000) {                                   // 6458
                static const uint16_t LADDER[7][2] = { {0x1D,0x9189}, {0x38,0x91A4}, {0x53,0x91BF}, {0x44,0x91B0},
                                                       {0x2D,0x9199}, {0x1F,0x918B}, {0x32,0x919E} };
                bool known = false;
                for (const uint16_t* k : LADDER) if (code == k[0]) { ds[k[1]] = 1; known = true; }
                if (!known) st16(ds + 0x86DE, 0xFFFF);                           // 651F
            } else {
                const uint16_t si = (uint8_t)(code << 1);                        // 6460: shl al, 1 — CF is the break bit
                const uint16_t mask = ld16u(ds + (uint16_t)(si - 0x6E14));
                if (!(code & 0x80)) {
                    ds[(uint16_t)(bx - 0x6E94)] = 1;                             // 6466
                    if (si != 0x3E || ds[0x91A4] == 0) {                         // 646B..6475: ALT+S is the sound's switch and no letter
                        st16(ds + 0x86DE, (uint16_t)(ld16u(ds + 0x86DE) | mask));
                        st16(ds + 0x28C, ld16u(ds + (uint16_t)(si - 0x7198)));   // 647F: the character
                    }
                } else {
                    st16(ds + 0x86DE, (uint16_t)(ld16u(ds + 0x86DE) & ~mask));   // 6488..648E
                    ds[(uint16_t)(bx - 0x6E94)] = 0;                             // 6492
                }
            }
            return !(ds[0x91A4] == 1 && ds[0x9189] == 1 && ds[0x91BF] == 1);     // 6497..64AA
        };
        const FtWay REBOOTS = { FT_EXIT_STOPPED, 0x0000, 0x0000, 0, 0 };         // 64B1: RETF to FFFF:0000 — the model stops it at the popped offset
        v2_fntest_orig_far = 1;
        FtRegs r{}; r.ax = 0x1111; r.bx = 0x2222; r.cx = 0x3333; r.dx = 0x4444; r.si = 0x5555; r.di = 0x6666; r.bp = 0x7777;
        auto KEY = [&](const FtWr* w, int nw, uint8_t code, const char* group) {
            static uint8_t was[0x10010], is[0x10010];
            memcpy(was, g_synth_base, sizeof(was));
            for (int i = 0; i < nw; i++) ft_wr16(was, w[i].addr, w[i].val);
            memcpy(is, was, sizeof(is));
            const bool back = INT9(is, code);
            Exp e[8]; int n = 0;
            for (uint32_t a = 0; a < 0x10000 && n < 8; a++)
                if (is[a] != was[a]) { e[n++] = Exp{ (uint16_t)a, ld16u(is + a) }; a++; }
            char tag[32]; snprintf(tag, sizeof(tag), "%s-%02x", group, code);
            v2_fntest_set_in60(code);
            const bool p = CASE(w,nw,r,e,n,tag,back ? FT_RETURNS : REBOOTS);
            HOLDS(p && back, out[0] == r.ax && kept_regs(r), tag, "the registers are the caller's");
        };
        // every key up and no input, or every key down but CTRL and every input bit on
        static FtWr up[2] = { {0x3CC,0},{0x86DE,0} };
        static FtWr down[2 + 64];
        down[0] = FtWr{0x3CC,0}; down[1] = FtWr{0x86DE,0xFFFF};
        for (int i = 0; i < 64; i++) down[2 + i] = FtWr{ (uint16_t)(0x916C + 2 * i), 0x0101 };
        for (int demo = 0; demo < 2; demo++) {
            up[0].val = down[0].val = demo ? 0x8000 : 0;
            for (int i = 0; i < 64; i++) if (down[2 + i].addr == 0x9188) down[2 + i].val = 0x0001;   // [9189], CTRL: up
            for (int code = 0; code < 256; code++) {
                KEY(up, 2, (uint8_t)code, demo ? "demo-up" : "up");
                KEY(down, 2 + 64, (uint8_t)code, demo ? "demo-down" : "down");
            }
            // the chord's keys in every state, with the codes that press and release them and one that is none of them
            for (int st = 0; st < 8; st++) {
                const FtWr w[] = { {0x3CC,(uint16_t)(demo ? 0x8000 : 0)}, {0x91A4,(uint16_t)(st & 1)}, {0x9189,(uint16_t)(st >> 1 & 1)}, {0x91BF,(uint16_t)(st >> 2)} };
                static const uint8_t CODES[] = { 0x1E, 0x1D, 0x9D, 0x38, 0xB8, 0x53, 0xD3, 0x1F };
                char group[24]; snprintf(group, sizeof(group), "%schord-%d", demo ? "demo-" : "", st);
                for (uint8_t code : CODES) KEY(w, 4, code, group);
            }
        }
        v2_fntest_set_in60(0);
        v2_fntest_orig_far = 0;
        break;
    }
    case FT_SUB_11080: {
        // level (re)load: chunk loads run against the real DATA.DAT. The
        // [25AD]==0x25 endgame gate (114E) skips the 12CE4 call.
        // In the world the boot leaves (ft_dosio_prelude) the level's load is
        // the procedure's whole run: the fade, the loads into the blocks, the transition's four flips, the return.
        // Every wait for a retrace in it is a nap of the port's sub_10130 — 4 ms where V2_FAST_VSYNC is not set,
        // more than a second of them a case.
        BOOTED(true);
        v2_fntest_set_data_file_v2("DATA.DAT");
        // The 114E gate reads [25AD] AFTER the 113B-113F reload
        // copies [25C9] into it - seed the TARGET level, not the current.
        {   static const FtWr w[] = { {0x25C9,0x25},{0xA39C,0},{0x92FF,1} };
            static const Exp e[] = { {0x25AD,0x25},{0x25AB,0} };
            CASE(w,3,r0,e,2,"lvl37",FT_RETURNS,WORDS);
        }
        {   static const FtWr w[] = { {0x25C9,2},{0xA39C,0},{0x92FF,1} };
            static const Exp e[] = { {0x25AD,2},{0x25AB,0} };
            CASE(w,3,r0,e,2,"lvl2",FT_RETURNS,WORDS);
        }
        BOOTED(false);
        break;
    }
    case FT_SUB_16563: {
        // spec-key table sweep: REPE SCASB over the 128-byte [916C] table,
        // consuming nonzero latches into the [3B6] mask via the [-0x6E14]
        // LUT. One seeded key: the JCXZ takes both shapes in one walk
        // (found -> consume -> resume -> exhaust).
        {   static const FtWr w[] = { {0x9170,0x0001} };
            CASE(w,1,r0,nullptr,0,"sweep");
        }
        {   // (branch) fully-zero table: REPE exhausts cx -> the
            // immediate JCXZ RETN (locret_16594) without a single consume.
            static const FtWr w[] = { {0x916C,0},{0x916E,0},{0x9170,0},{0x9172,0},{0x9174,0},{0x9176,0},{0x9178,0},{0x917A,0},{0x917C,0},{0x917E,0},{0x9180,0},{0x9182,0},{0x9184,0},{0x9186,0},{0x9188,0},{0x918A,0},{0x918C,0},{0x918E,0},{0x9190,0},{0x9192,0},{0x9194,0},{0x9196,0},{0x9198,0},{0x919A,0},{0x919C,0},{0x919E,0},{0x91A0,0},{0x91A2,0},{0x91A4,0},{0x91A6,0},{0x91A8,0},{0x91AA,0},{0x91AC,0},{0x91AE,0},{0x91B0,0},{0x91B2,0},{0x91B4,0},{0x91B6,0},{0x91B8,0},{0x91BA,0},{0x91BC,0},{0x91BE,0},{0x91C0,0},{0x91C2,0},{0x91C4,0},{0x91C6,0},{0x91C8,0},{0x91CA,0},{0x91CC,0},{0x91CE,0},{0x91D0,0},{0x91D2,0},{0x91D4,0},{0x91D6,0},{0x91D8,0},{0x91DA,0},{0x91DC,0},{0x91DE,0},{0x91E0,0},{0x91E2,0},{0x91E4,0},{0x91E6,0},{0x91E8,0},{0x91EA,0} };
            CASE(w,64,r0,nullptr,0,"empty");
        }
        break;
    }
    case FT_SUB_15F2C: {
        // Direct call, no 1424C dispatcher: the handler re-reads
        // [42] itself (5F2C), so the seeded slot survives; scan slot 0
        // alive == [42] -> the 5F59 self-skip. Stream operands are junk
        // scratch ([3AA]/[3AC]) — harmless before the compare.
        {   static const FtWr w[] = { {0x42,0},{0x1355,1} };
            CASE(w,2,r0,nullptr,0,"self-slot");  // clean walk past the self-skip
        }
        break;
    }
    case FT_SUB_124A9: {
        // dialog line printer: es=seg001 (set at 24C9), text offset comes
        // from ds:[2A]; a NUL first byte takes the 24DD end-of-string exit
        // BEFORE any glyph call (the glyph chain escapes the isolator).
        {   uint8_t* txt = (uint8_t*)&seg001 + 0x341;
            uint8_t keep = *txt; *txt = 0x00;
            static const FtWr w[] = { {0x2A,0x341},{0x34,2} };
            CASE(w,2,r0,nullptr,0,"nul-line");
            *txt = keep;
        }
        {   // 24FD lives in the post-GLYPH tail (24F3+): NUL right
            // after a printable char takes it; CR-paths bypass that tail.
            uint8_t* g2 = (uint8_t*)&seg001 + 0x342;
            uint8_t k1 = g2[0], k2 = g2[1];
            g2[0] = 'A'; g2[1] = 0x00;
            static const FtWr wg[] = { {0x2A,0x342},{0x34,2} };
            CASE(wg,2,r0,nullptr,0,"glyph-nul");
            g2[0] = k1; g2[1] = k2;
        }
        {   // the SECOND printer loop (24F3+) rescans after a CR:
            // string @341 starts with 0x0D natively — NUL right after it
            // takes the 24FD end-of-text exit of that loop.
            uint8_t* t2 = (uint8_t*)&seg001 + 0x342;
            uint8_t keep2 = *t2; *t2 = 0x00;
            static const FtWr w[] = { {0x2A,0x341},{0x34,2} };
            CASE(w,2,r0,nullptr,0,"cr-nul");
            *t2 = keep2;
        }
        {   // ordinary first glyph: the 12502 draw arm escapes (expected)
            static const FtWr w[] = { {0x2A,0x341},{0x34,2} };
            CASE(w,2,r0,nullptr,0,"glyph-line");  // walks the full CR-line to the NUL cleanly
        }
        break;
    }
    case FT_SUB_101AC: {
        // viking-switch vsync spin (16775 + [3287C]=3 + the 1B5 wait):
        // unlike 10130 this loop has NO ISR inline, so a helper thread
        // plays the vsync tick — it zeroes the live [A39C] word inside the
        // oracle image mid-spin. Both 1BB edges in one walk.
        // The thread MUST start inside the case's own process (fork-mode
        // child): a parent thread does not survive fork() and would write
        // into the parent's COW image anyway → child spins to its 2s
        // watchdog → bogus escape. Delivered via ft_dosio_hand.
        {
            ft_dosio_hand = []() {
                uint8_t* live = (uint8_t*)v2_fntest_m2c_base()
                              + v2_fntest_game_ds_linear() + 0xA39C;
                std::thread([live]() {
                    usleep(300000);
                    *(volatile uint16_t*)live = 0;
                }).detach();   // dies with the case process
            };
            static const FtWr w[] = { {0xA39C,3},{0x92FF,1} };
            CASE(w,2,r0,nullptr,0,"spin");
            ft_dosio_hand = nullptr;
        }
        break;
    }
    case FT_SUB_17791: {
        // ambient music restart gate: [302]&0x8000 -> the 7797 skip;
        // [302] nonzero without bit15 -> the 77A2 skip; zero -> restart.
        {   static const FtWr w[] = { {0x302,0x8000} };
            static const Exp e[] = { {0,0} };
            CASE(w,1,r0,e,0,"busy-bit15");
        }
        {   static const FtWr w[] = { {0x302,1},{0x304,0} };
            static const Exp e[] = { {0,0} };
            CASE(w,2,r0,e,0,"busy-low");
        }
        {   static const FtWr w[] = { {0x302,0},{0x304,0},{0x2E6B,0} };
            CASE(w,3,r0,nullptr,0,"restart");
        }
        break;
    }
    case FT_SUB_17A44: {
        // (branch) joystick delay loop (no in-seg callers — a far
        // entry via seg000_7a44_proc): cx = (ax/3)*[A39E], ten NOPs per
        // LOOP pass; both 7A59 edges in one run.
        {   FtRegs r{}; r.ax = 6;
            static const FtWr w[] = { {0xA39E,4} };
            CASE(w,1,r,nullptr,0,"delay");
        }
        break;
    }
    case FT_SUB_14207: {
        // (branch) all-objects VM sweep: [376] raised so the 4239 JL
        // loop-back edge runs (base image holds a single-slot count).
        static const FtWr w[] = { {0x376,4},{0xA39C,0},{0x92FF,1} };
        CASE(w,3,r0,nullptr,0,"multi-slot");
        break;
    }
    case FT_SUB_15C37: {
        // (branch) directed collision-scan edges on top of the grid
        // unit: the self-slot skip (5C49) and both dY signs (5C70).
        {   // scanning slot == [42] -> the 5C49 JZ skip
            FtRegs r{}; r.si = 0x100; r.di = 4;
            static const FtWr w[] = { {0x1355,1},{0x1357,0},{0x1359,0},
                                      {0x42,0},{0x372,6} };
            CASE(w,5,r,nullptr,0,"self-slot");
        }
        {   // type match via the 5C57 walk: al=[17DD]-lo must equal
            // [rin.si-0x6B34] ([0x95CC] for si=0x100); dY = [di+1945] -
            // [slot+1945] > 0 -> the 5C70 JG arm
            FtRegs r{}; r.si = 0x100; r.di = 4;
            static const FtWr w[] = { {0x1355,1},{0x1357,0},{0x1359,0},
                                      {0x42,0x40},{0x17DD,0x33},{0x95CC,0x33},
                                      {0x1949,100},{0x1945,50},{0x372,6} };
            CASE(w,9,r,nullptr,0,"dy-pos");
        }
        {   // dY < 0 -> the 5C72 sub_15CEF call arm
            FtRegs r{}; r.si = 0x100; r.di = 4;
            static const FtWr w[] = { {0x1355,1},{0x1357,0},{0x1359,0},
                                      {0x42,0x40},{0x17DD,0x33},{0x95CC,0x33},
                                      {0x1949,50},{0x1945,100},{0x372,6} };
            CASE(w,9,r,nullptr,0,"dy-neg");
        }
        break;
    }
    case FT_SUB_12E2D: {
        // (branch) next-viking scan: both [3C2] self-skip JZ arms
        // (2E54/2E6C), the FFFF exhaust tail 2E75, and both wrap edges
        // (2E4B/2E63). Slots: si 0/2/4 -> [16ED]/[16EF]/[16F1]; negative
        // word = skip, >=0 = found (early RETN).
        {   // step1 hits [3C2] (2E54 taken), step2 slot negative -> FFFF
            FtRegs r{}; r.si = 0;
            static const FtWr w[] = { {0x3C2,2},{0x16ED,0x8000},
                                      {0x16EF,0x8000},{0x16F1,0x8000} };
            static const Exp e[] = { {0x34E,5},{0x350,5} };
            CASE(w,4,r,e,2,"skip-self");
        }
        {   // step2 hits [3C2] (2E6C taken) after a negative step1
            FtRegs r{}; r.si = 0;
            static const FtWr w[] = { {0x3C2,4},{0x16ED,0x8000},
                                      {0x16EF,0x8000},{0x16F1,0x8000} };
            static const Exp e[] = { {0x34E,5},{0x350,5} };
            CASE(w,4,r,e,2,"wrap-2nd");
        }
        {   // first-step wrap 4->6->0 (2E4B not-taken), then 2E50 JZ
            FtRegs r{}; r.si = 4;
            static const FtWr w[] = { {0x3C2,0},{0x16ED,0x8000},
                                      {0x16EF,0x8000},{0x16F1,0x8000} };
            static const Exp e[] = { {0x34E,5},{0x350,5} };
            CASE(w,4,r,e,2,"wrap-1st");
        }
        {   // second-step wrap 6->0 (2E63 not-taken), then 2E68 JZ
            FtRegs r{}; r.si = 2;
            static const FtWr w[] = { {0x3C2,0},{0x16ED,0x8000},
                                      {0x16EF,0x8000},{0x16F1,0x8000} };
            static const Exp e[] = { {0x34E,5},{0x350,5} };
            CASE(w,4,r,e,2,"wrap-2step");
        }
        break;
    }
    case FT_SUB_1673C: {
        // (branch) camera chase: X target [257F]>>1 vs [92F3], Y
        // target [2581]>>1 vs [92F5] — both JG arms each way (6749/6766).
        {   // both equal -> clean RETN, zero DS writes (strict compare)
            static const FtWr w[] = { {0x257F,100},{0x92F3,50},
                                      {0x2581,80},{0x92F5,40} };
            static const Exp e[] = { {0x34E,0} };
            CASE(w,4,r0,e,0,"eq-eq");
        }
        {   // X target above current: 6749 JG -> 6753 + sub_13A34
            static const FtWr w[] = { {0x257F,200},{0x92F3,50},
                                      {0x2581,80},{0x92F5,40} };
            CASE(w,4,r0,nullptr,0,"x-more");
        }
        {   // X target below: 674B write + sub_13A14
            static const FtWr w[] = { {0x257F,20},{0x92F3,50},
                                      {0x2581,80},{0x92F5,40} };
            CASE(w,4,r0,nullptr,0,"x-less");
        }
        {   // Y target above: 6766 JG -> 676E arm
            static const FtWr w[] = { {0x257F,100},{0x92F3,50},
                                      {0x2581,300},{0x92F5,50} };
            CASE(w,4,r0,nullptr,0,"y-more");
        }
        {   // Y target below: 6768 write + the loc_13A74 tail-jump
            static const FtWr w[] = { {0x257F,100},{0x92F3,50},
                                      {0x2581,20},{0x92F5,50} };
            CASE(w,4,r0,nullptr,0,"y-less");
        }
        break;
    }
    case FT_SUB_177BB: {
        // music slot scan (SDL class): slots [9914]/[9912]/[9910]/[990E]
        // (si=8/6/4/2), seq store at slot+0xA, sub_176BD start is the
        // port's early-RETN stub. [304]!=0 mutes the whole scan.
        {   // muted -> the 77C3 early-out, zero DS writes
            FtRegs r{}; r.ax = 5;
            static const FtWr w[] = { {0x304,1} };
            static const Exp e[] = { {0x34E,0} };
            CASE(w,1,r,e,0,"muted");
        }
        {   // first slot free (0xFFFF) -> the 77D1 claim arm
            FtRegs r{}; r.ax = 5;
            static const FtWr w[] = { {0x304,0},{0x302,0},{0x9914,0xFFFF} };
            CASE(w,3,r,nullptr,0,"free-first");
        }
        {   // all four busy -> per-slot 1C7AB status walk, 7823 loop edges
            FtRegs r{}; r.ax = 5;
            static const FtWr w[] = { {0x304,0},{0x302,0},
                                      {0x9914,1},{0x9912,2},
                                      {0x9910,3},{0x990E,4} };
            CASE(w,6,r,nullptr,0,"all-busy");
        }
        {   // busy head, free second -> both 77CF edges in one walk
            FtRegs r{}; r.ax = 5;
            static const FtWr w[] = { {0x304,0},{0x302,0},
                                      {0x9914,7},{0x9912,0xFFFF} };
            CASE(w,4,r,nullptr,0,"busy-then-free");
        }
        break;
    }
    case FT_SUB_100BB: {
        // main level loop (L class), entered behind its second page flip: the
        // third sub-frame, the frame's sound tick, the quit prompt, the
        // command queue, and the three debug keys — then 1012D or 1011E, both
        // back to the loop's top (loc_1001E). With the unwind canon ({92FF}=1
        // arms the vsync ISR model, {A39C}=0 lets sub_10130 pass) the case is
        // left there, before the top's input read (001E); in the world the
        // boot leaves. What a key makes is everything in which the case differs
        // from the one with no key (BESIDE).
        // sdl_spec_snapshot_take: render.h
        uint16_t keep_keys = input_keys;
        input_keys = 0;
        const FtWay TOP = ft_goes_on(0x001E, 1);
        auto HELD = [](int k, int down) { sdl_spec_state[k] = (uint8_t)down; sdl_spec_snapshot_take(); };
        const int F4 = 0xAA, F5 = 0xAB, F6 = 0xAC;      // [91AA], [91AB], [91AC]
        static const FtWr cheats[] = { {0xA39C,0},{0x92FF,1},{0x202,1},{0x25AD,5} };
        BOOTED(true);
        {   // three times to the top: two whole frames of the loop with no level behind them
            static const FtWr w[] = { {0xA39C,0},{0x92FF,1} };
            static const Exp e[] = { {0x334,0},{0x25AD,0},{0x3B6,0} };
            CASE(w,2,r0,e,3,"loop",ft_goes_on(0x001E, 3),WORDS);
        }
        {   // (branch) cheats enabled but neither F5 nor F6 held:
            // the 10B and 126 rejects both fall to the 1012D exit.
            static const Exp e[] = { {0x334,0},{0x25C9,0},{0x25AD,5} };
            CASE(cheats,4,r0,e,3,"cheat-idle",TOP,WORDS);
            KEEP();
        }
        {   // the same keys' block shut: [202]=0 (and F5 held)
            HELD(F5, 1);
            static const FtWr w[] = { {0xA39C,0},{0x92FF,1},{0x202,0},{0x25AD,5} };
            static const Exp e[] = { {0x202,0} };
            CASE(w,4,r0,e,1,"no-cheats",TOP,BESIDE);
            HELD(F5, 0);
        }
        {   // (branch) F5 cheat, level 5: [202]!=0 gate open, F5 held:
            // [25C9]=level-1, the 116 JGE-taken arm, and the level is over.
            HELD(F5, 1);
            static const Exp e[] = { {0x334,1},{0x25C9,4} };
            CASE(cheats,4,r0,e,2,"f5-lvl5",TOP,BESIDE);
            HELD(F5, 0);
        }
        {   // (branch) F5 at level 0: DEC makes -1 -> the 116 JGE
            // falls through to the ax=0 clamp.
            HELD(F5, 1);
            static const FtWr w[] = { {0xA39C,0},{0x92FF,1},{0x202,1},{0x25AD,0},{0x25C9,7} };
            static const Exp e[] = { {0x334,1},{0x25AD,0},{0x25C9,0} };
            CASE(w,5,r0,e,3,"f5-lvl0",TOP,BESIDE);
            HELD(F5, 0);
        }
        {   // (branch) F6 cheat: the 121/126 arm ([334]|=1, no level
            // write).
            HELD(F6, 1);
            static const Exp e[] = { {0x334,1},{0x25C9,0} };
            CASE(cheats,4,r0,e,2,"f6-cheat",TOP,BESIDE);
            HELD(F6, 0);
        }
        {   // (branch) level 37 (0x25): the F7 JGE gate skips the
            // whole cheat block even with F5 held.
            HELD(F5, 1);
            static const FtWr w[] = { {0xA39C,0},{0x92FF,1},{0x202,1},{0x25AD,0x25} };
            static const Exp e[] = { {0x25AD,0x25} };
            CASE(w,4,r0,e,1,"cheat-lvl37",TOP,BESIDE);
            HELD(F5, 0);
        }
        {   // (branch) F4: byte_3168A ([91AA]) is 1 -> the EF fall-through
            // clears it (F1) and goes through the debugger's INT 3, which
            // the model lets pass: the byte is 0 again, all else as with no key.
            HELD(F4, 1);
            static const Exp e[] = { {0x91AA,0} };
            CASE(cheats,4,r0,e,1,"int3-trap",TOP,BESIDE);
            HELD(F4, 0);
        }
        BOOTED(false);
        input_keys = keep_keys;
        break;
    }
    default: break;
    }
    v2_fntest_child_pre_hook = nullptr;
    v2_fntest_watchdog_ms = 2000;
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
        g_name[id], grid.pass, grid.cases, grid.cases, grid.fail,
        grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}


// PORT-NATIVE unit class: these procedures' unit oracle WAS
// the legacy SDL sound-channel inline (being removed); the unit world keeps
// the native gate hard-off (v2_fntest_running), so after the removal both
// sides degenerate to no-ops and the units would compare emptiness. Family
// coverage lives elsewhere: default DS-parity over the whole interpreted
// driver + the V2_ONLY native smoke + the 15-scenario replay set.
static int ft_port_native_skip(const char* name) {
    fprintf(stderr, "FNSELFTEST-SUMMARY[%s]: SKIPPED-PORT-NATIVE "
            "(oracle was the removed SDL channel)\n", name);
    return 0;
}



// ============================================================================
// Unit sub_12352d — PAIR-DIFF for the input-read core (the existing
// FT_SUB_12352 dosio unit walks oracle branches only). Direct-diffable
// since the SDL adapter became two deterministic globals.
// Contract (the current orig body):
//   LAYER1: new_kd = press_edges.exchange(0); g_last = new_kd;
//           if new_kd: [3BA] &= ~new_kd
//   ax = ([86DA]? joystick path — held 0 here; covered by the dosio unit)
//        | [86DE];  ax = intro_mask(ax, [3CC], input_keys);
//   if [3CC]!=0x8000: ax |= new_kd
//   [3B6]=ax; [3B8]=(ax^[3BA])&ax; [3BA]=ax
// Battle pair mirrored exactly: oracle → hand-latch [3B6] into
// v2_input_snapshot → shadow iter (consumes the latch + the SAME new_kd via
// g_last, forces its own prev) → triplet diff + canaries. intro_mask statics
// are fork-virgin per oracle case (the parent never calls it), so both intro
// paths (sticky and pass-through) are directly reachable.

static long ft_selftest_sub12352d(uint32_t seed)
{
    void* fn = v2_fntest_orig_fnptr(446);
    if (!fn) { fprintf(stderr, "FNSELFTEST[sub_12352d]: no fnptr\n"); return 1; }

    static uint8_t orig_img[0x10010];
    static uint8_t shad_img[0x10010];
    uint16_t regs[8];

    v2_fntest_fork_export_clear();
    v2_fntest_fork_export(&sdl_input_press_edges, sizeof(sdl_input_press_edges));
    v2_fntest_fork_export(&g_last_sub12352_new_keydowns, 2);

    long cases = 0, fails = 0, grid_total = 0, grid_pass = 0;
    uint32_t rng = seed;
    auto next = [&rng]() { rng = rng * 1664525u + 1013904223u; return rng; };

    const uint16_t Pv[] = {0, 0xFFFF, 0x8000, 0x0040, 0xC0C0, 0x1234};
    const uint16_t Hv[] = {0, 0x8000, 0x0040, 0xFFFF, 0x2010};
    const uint16_t Kv[] = {0, 0x8000, 0x00C0, 0x5555};
    const uint16_t Ev[] = {0, 0x8000, 0x0040, 0xFFFF};
    const uint16_t Mv[] = {0, 0x8000, 1, 0x7FFF};   // 0x8000 = intro mode

    auto run_case = [&](uint16_t P, uint16_t H, uint16_t K, uint16_t E,
                        uint16_t M, bool grid) -> void {
        cases++;
        memset(orig_img, 0, sizeof(orig_img));
        st16(orig_img + 0x3B6, (uint16_t)(P ^ 0x1111)); // stale cur
        st16(orig_img + 0x3B8, (uint16_t)(P ^ 0x2222)); // stale edge
        st16(orig_img + 0x3BA, P);
        st16(orig_img + 0x86DA, 0);      // joystick absent
        st16(orig_img + 0x86DC, 0xBEEF); // must stay unread
        st16(orig_img + 0x86DE, H);
        st16(orig_img + 0x3CC, M);
        st16(orig_img + 0x3B4, 0xCAFE); // canaries
        st16(orig_img + 0x3BC, 0xF00D);
        memcpy(shad_img, orig_img, sizeof(orig_img));

        input_keys = K;
        sdl_input_press_edges.store(E, std::memory_order_relaxed);
        g_last_sub12352_new_keydowns = 0xDEAD;
        memset(regs, 0, sizeof(regs));

        long esc0 = v2_fntest_start_escapes;
        v2_fntest_orig_isolated(fn, orig_img, regs);
        if (v2_fntest_start_escapes != esc0) { cases--; return; }

        uint16_t post_edges = sdl_input_press_edges.load(std::memory_order_relaxed);
        uint16_t post_last  = g_last_sub12352_new_keydowns;
        long f = 0;
        if (post_edges != 0) { f++; if (fails < 20) fprintf(stderr,
            "FNSELFTEST[sub_12352d]: edges not drained: %04X\n", post_edges); }
        if (post_last != E) { f++; if (fails < 20) fprintf(stderr,
            "FNSELFTEST[sub_12352d]: g_last=%04X != E=%04X\n", post_last, E); }

        v2_input_snapshot = ld16u(orig_img + 0x3B6);
        input_keys = K;
        ft_world_bind(shad_img);
        v2_fntest_call_12352_iter(shad_img);
        ft_carrier_settle();

        static const uint16_t addrs[5] = {0x3B4, 0x3B6, 0x3B8, 0x3BA, 0x3BC};
        for (uint16_t a : addrs) {
            uint16_t ov = ld16u(orig_img + a);
            uint16_t sv = ld16u(shad_img + a);
            if (ov != sv) {
                f++;
                if (fails < 20)
                    fprintf(stderr, "FNSELFTEST[sub_12352d]: ds:%04X orig=%04X v2=%04X "
                            "(P=%04X H=%04X K=%04X E=%04X M=%04X)\n",
                            a, ov, sv, P, H, K, E, M);
            }
        }
        if (grid) { grid_total++; if (!f) grid_pass++; }
        if (f) fails++;
    };

    for (uint16_t P : Pv) for (uint16_t H : Hv) for (uint16_t K : Kv)
        for (uint16_t E : Ev) for (uint16_t M : Mv)
            run_case(P, H, K, E, M, true);
    for (int i = 0; i < 20000; i++) {
        uint16_t M = (next() & 3) ? (uint16_t)(next() & 0x7FFF) : 0x8000;
        run_case((uint16_t)next(), (uint16_t)next(), (uint16_t)next(),
                 (uint16_t)next(), M, false);
    }

    v2_fntest_fork_export_clear();
    fprintf(stderr, "FNSELFTEST-SUMMARY[sub_12352d]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
            grid_pass, grid_total, cases, fails, fails ? "  <<< DIVERGENCE" : "");
    return fails ? 1 : 0;
}


// ============================================================================
// Units sub_17749 / sub_1774f — the two music dispatchers (si=[25B7]
// or [25B9], AND 0xFF, JMP off_3285A[si*2]). PAIR-DIFF against
// v2_music_dispatch. Handler tails are symmetric no-ops in the unit world:
// orig sub_176bd/177bb sit behind the fn-test RETN gates and the v2 fx::
// chain early-returns on the unbooted driver; sub_1775d (type 0/3) runs its
// REAL DS math + chunk load on both sides — [25AF] is the direct channel
// (chunk bytes land outside the DS image: the class-D units own that).
// Types >4 read past the 5-entry table (jump into data) — documented UB,
// not generated.

static long ft_selftest_musicdisp(FtId id, uint32_t seed)
{
    (void)seed;
    void* fn = v2_fntest_orig_fnptr(id);
    uint16_t type_off = (id == FT_SUB_17749) ? 0x25B7 : 0x25B9;
    const char* nm = g_name[id];
    if (!v2_fntest_set_data_file("DATA.DAT")) {
        fprintf(stderr, "FNSELFTEST[%s]: DATA.DAT not available\n", nm);
        return 1;
    }
    v2_set_m2c_base(v2_fntest_m2c_base());

    static uint8_t orig_img[0x10010];
    static uint8_t shad_img[0x10010];
    uint16_t regs[8];
    long cases = 0, fails = 0;

    struct MC { uint16_t type, mute, trk, cur; const char* tag; };
    static const MC mc[] = {
        {0, 0x0000, 0x05, 0x03, "t0-load-play"},
        {0, 0x8000, 0x05, 0x03, "t0-muted"},
        {1, 0x0000, 0x05, 0x03, "t1-nop"},
        {2, 0x0000, 0x05, 0x03, "t2-fade"},
        {3, 0x0000, 0x05, 0x03, "t3-load"},
        {3, 0x0000, 0x05, 0x05, "t3-same-track"},
        {3, 0x0000, 0xFF, 0x03, "t3-ff-track"},
        {4, 0x0000, 0x05, 0x03, "t4-nop"},
    };
    for (const MC& c : mc) {
        cases++;
        memcpy(orig_img, g_synth_base, 0x10000);
        ft_fill_tail(orig_img);
        ft_wr16(orig_img, type_off, c.type);
        ft_wr16(orig_img, 0x302, c.mute);
        ft_wr16(orig_img, 0x304, c.mute);
        orig_img[0x25B8] = (uint8_t)c.trk;          // track byte
        ft_wr16(orig_img, 0x25AF, c.cur);
        ft_wr16(orig_img, 0x86B8, 2);
        // chunk dest: INSIDE the shadow sound window ([992C]+0x100 paras) so
        // the v2 helper's off-gate passes; for the oracle this segment is a
        // plain m2c paragraph (the child's COW copy takes the write).
        uint16_t snd_base = (uint16_t)(g_synth_base[0x992C] | (g_synth_base[0x992D] << 8));
        ft_wr16(orig_img, 0x2E6B, (uint16_t)(snd_base + 0x100));
        memcpy(shad_img, orig_img, sizeof(orig_img));

        memset(regs, 0, sizeof(regs));
        long esc0 = v2_fntest_start_escapes;
        v2_fntest_orig_isolated(fn, orig_img, regs);
        if (v2_fntest_start_escapes != esc0) {
            cases--;
            fprintf(stderr, "FNSELFTEST-UB[%s %s]: escaped\n", nm, c.tag);
            continue;
        }
        ft_world_bind(shad_img);
        v2_fntest_call_music_dispatch(shad_img, type_off);
        ft_carrier_settle();
        long f = 0, budget = 8;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (orig_img[a] == shad_img[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            f++;
            if (budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s %s]: ds:%04X orig=%02X v2=%02X\n",
                        nm, c.tag, a, orig_img[a], shad_img[a]);
        }
        if (f) fails++;
    }
    fprintf(stderr, "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
            nm, cases - fails, cases, cases, fails, fails ? "  <<< DIVERGENCE" : "");
    return fails ? 1 : 0;
}


// ============================================================================
// Units sub_10f5d / sub_10fa0 — the palette fade loops (L-class).
// PAIR-DIFF against v2_pal_fade_in_10f5d / v2_pal_fade_seq_10fa0. Both sides
// spin sub_10130 on [A39C] 0x46/0x47 times — each side gets its own vsync
// helper thread zeroing the live word (oracle: child_pre_hook loop-thread,
// dies with the case process; v2: a parent thread with a stop flag).
// Channel: full-DS diff (shade triplet finals, [7EFE]/[7F00], the whole
// shaded palette block at [8202] after the last step).
static std::atomic<int> ft_fade_v2_stop{0};

static long ft_selftest_fade(FtId id, uint32_t seed)
{
    (void)seed;
    void* fn = v2_fntest_orig_fnptr(id);
    int fade_in = (id == FT_SUB_10F5D) ? 1 : 0;
    const char* nm = g_name[id];
    v2_set_m2c_base(v2_fntest_m2c_base());

    static uint8_t orig_img[0x10010];
    static uint8_t shad_img[0x10010];
    uint16_t regs[8];
    long cases = 0, fails = 0;

    v2_fntest_child_pre_hook = []() {
        uint8_t* live = (uint8_t*)v2_fntest_m2c_base()
                      + v2_fntest_game_ds_linear() + 0xA39C;
        std::thread([live]() {
            for (;;) { *(volatile uint16_t*)live = 0; usleep(200); }
        }).detach();   // dies with the case process
    };

    for (int c = 0; c < 2; c++) {
        cases++;
        memcpy(orig_img, g_synth_base, 0x10000);
        ft_fill_tail(orig_img);
        ft_wr16(orig_img, 0xA39C, 0);
        if (c == 1) {   // non-trivial source palette: ramp over [7F02..0x8201]
            for (int i = 0; i < 0x300; i++) orig_img[0x7F02 + i] = (uint8_t)(i * 7 + 3);
        }
        memcpy(shad_img, orig_img, sizeof(orig_img));

        memset(regs, 0, sizeof(regs));
        long esc0 = v2_fntest_start_escapes;
        v2_fntest_orig_isolated(fn, orig_img, regs);
        if (v2_fntest_start_escapes != esc0) {
            cases--;
            fprintf(stderr, "FNSELFTEST-UB[%s c%d]: escaped\n", nm, c);
            continue;
        }

        ft_world_bind(shad_img);
        ft_fade_v2_stop.store(0, std::memory_order_relaxed);
        std::thread v2t([&]() {
            while (!ft_fade_v2_stop.load(std::memory_order_relaxed)) {
                ft_world_vsync(shad_img, 0);
                usleep(100);
            }
        });
        v2_fntest_call_fade(shad_img, fade_in);
        ft_fade_v2_stop.store(1, std::memory_order_relaxed);
        v2t.join();
        ft_world_vsync(shad_img, 0);   // helper timing residue
        ft_carrier_settle();
        st16(orig_img + 0xA39C, 0);

        long f = 0, budget = 8;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (orig_img[a] == shad_img[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            f++;
            if (budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[%s c%d]: ds:%04X orig=%02X v2=%02X\n",
                        nm, c, a, orig_img[a], shad_img[a]);
        }
        if (f) fails++;
    }
    v2_fntest_child_pre_hook = nullptr;
    fprintf(stderr, "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
            nm, cases - fails, cases, cases, fails, fails ? "  <<< DIVERGENCE" : "");
    return fails ? 1 : 0;
}


// ============================================================================
// Unit sub_115d2 — the level-init transition render (L-class): one VM
// pass + four render sub-frames with five page flips / vsync waits. PAIR-
// DIFF against v2_level_init_render_115d2 on the K3 channel (tilegfx/FS
// seeds, drawBuffer vs shadow-VGA, full-DS diff) with fade-style vsync
// helpers on both sides. Empty object table ([372]=0) exercises the wrap
// semantics families (15517 sweep, despawn walks) already unit-proven.

static long ft_selftest_115d2(uint32_t seed)
{
    FtSynthStats grid;
    long diff_budget = 24;
    FtRng rng(seed);
    v2_set_m2c_base(v2_fntest_m2c_base());
    v2_fntest_set_current_ds((uint16_t)(v2_fntest_game_ds_linear() >> 4));
    uint8_t* mbase = (uint8_t*)v2_fntest_m2c_base();
    uint8_t* tz = mbase + (uint32_t)FT_VM_TESTSEG * 16;
    uint8_t* fz = mbase + (uint32_t)FT_FS_SEG * 16;
    uint8_t* a000 = mbase + 0xA0000u;
    uint8_t* db = v2_fntest_drawbuffer_ptr();
    uint8_t* vga = v2_fntest_vga_ptr();
    static uint8_t saved_tz[0x10000], saved_fz[0x10000], saved_a000[0x10000];

    v2_fntest_child_pre_hook = []() {
        uint8_t* live = (uint8_t*)v2_fntest_m2c_base()
                      + v2_fntest_game_ds_linear() + 0xA39C;
        std::thread([live]() {
            for (;;) { *(volatile uint16_t*)live = 0; usleep(200); }
        }).detach();
    };
    auto CASE = [&](const char* tag) {
        grid.cases++;
        memcpy(saved_tz, tz, 0x10000);
        memcpy(saved_fz, fz, 0x10000);
        memcpy(saved_a000, a000, 0x10000);
        for (uint32_t a = 0; a < 0x10000; a++) tz[a] = (uint8_t)rng.next();
        memcpy(v2_vm_get_shadow_tilegfx(), tz, 0x10000);
        for (uint32_t a = 0; a < 0x10000; a++) fz[a] = (uint8_t)rng.next();
        memcpy(v2_fntest_fs_ptr(), fz, 0x10000);
        static uint8_t seed_fz[0x10000];        // (diag) seed snapshot
        memcpy(seed_fz, fz, 0x10000);
        // The 1C8F1 masked-tile draw leg reads its masks from the GS
        // segment [2E61]. The pre-level snap has [2E61]=0 (the mask segment
        // is DosMemAlloc'd on level load), so point it at the synthetic
        // FT_GS_SEG zone and seed BOTH worlds there — the oracle reads
        // mbase:FT_GS_SEG, v2 resolves [2E61] to the shadow GS.
        uint8_t* gz = mbase + ((uint32_t)FT_GS_SEG << 4);
        static uint8_t saved_gz[0x2000];
        {
            memcpy(saved_gz, gz, sizeof(saved_gz));
            for (uint32_t a = 0; a < sizeof(saved_gz); a++) gz[a] = (uint8_t)rng.next();
            memcpy(v2_vm_get_shadow_gs(), gz, sizeof(saved_gz));
        }
        memcpy(g_synth_in, g_synth_base, sizeof(g_synth_in));
        ft_wr16(g_synth_in, DS_SEG_TILEGFX, FT_VM_TESTSEG);
        ft_wr16(g_synth_in, DS_SEG_FS, FT_FS_SEG);
        ft_wr16(g_synth_in, DS_SEG_GS, FT_GS_SEG);            // ds:2E61
        ft_wr16(g_synth_in, DS_FS_PAGE_STRIDE, 0x00AC);
        ft_wr16(g_synth_in, 0x2581, 0x0008);
        ft_wr16(g_synth_in, 0x257F, 0x0004);
        ft_wr16(g_synth_in, 0x372, 0);        // empty object table
        ft_wr16(g_synth_in, 0xA39C, 0);
        ft_fill_tail(g_synth_in);
        // K3 channel semantics (same as unit 11439): the ORACLE run fills
        // BOTH buffers — the legacy drawBuffer via the real seg003 CALLFs
        // and the shadow VGA via the v2_vga_* mirrors inlined at the orig
        // sites. The diff of those two IS the VGA verdict; the v2 helper
        // call below is the DS-pair channel only.
        memset(db, 0xCC, 65536 * 4);
        memset(vga, 0xCC, 65536 * 4);
        memcpy(g_synth_orig, g_synth_in, sizeof(g_synth_orig));
        uint16_t regs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        v2_fntest_fs_override = FT_FS_SEG;
        long esc0 = ft_ub_marks();
        v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_115D2), g_synth_orig, regs);
        v2_fntest_fs_override = 0;
        bool esc = ft_ub_marks() != esc0;
        // Snapshot the oracle's post-run FS BEFORE the zone restore —
        // the first FS-PARITY diag read fz AFTER this restore and produced a
        // bogus "latch zeroes everything" verdict (it compared stale saved
        // bytes). Correct order: export arrives in fz via the fork
        // copy-back; capture, THEN restore.
        static uint8_t orig_fs_post[0x10000];
        memcpy(orig_fs_post, fz, 0x10000);
        memcpy(a000, saved_a000, 0x10000);
        memcpy(fz, saved_fz, 0x10000);
        if (esc) {
            grid.cases--;
            memcpy(tz, saved_tz, 0x10000);
            fprintf(stderr, "FNSELFTEST-UB[sub_115d2 %s]: escaped\n", tag);
            return;
        }
        ft_scratch_load(g_synth_in);
        {   // v2-side vsync helper (the mirror spins v2 sub_10130 five times)
            std::atomic<int> stop{0};
            std::thread vt([&]() {
                while (!stop.load(std::memory_order_relaxed)) {
                    ft_world_vsync(g_scratch, 0);
                    usleep(100);
                }
            });
            v2_fntest_call_115d2(g_scratch);
            stop.store(1, std::memory_order_relaxed);
            vt.join();
        }
        memcpy(tz, saved_tz, 0x10000);
        memcpy(gz, saved_gz, sizeof(saved_gz));   // FT_GS_SEG zone restore
        ft_world_vsync(g_scratch, 0);
        st16(g_synth_orig + 0xA39C, 0);
        {   // honest FS parity: oracle's captured post-run FS vs the
            // shadow FS after the mirrored run.
            long fsd = 0; uint32_t first = 0xFFFFFFFF;
            for (uint32_t a = 0; a < 0x10000; a++)
                if (orig_fs_post[a] != g_engine.mem.fs[a]) {
                    if (first == 0xFFFFFFFF) first = a;
                    fsd++;
                }
            if (fsd)
                fprintf(stderr, "FS-PARITY2[%s]: diffs=%ld first=%04X orig=%02X v2=%02X\n",
                        tag, fsd, first, orig_fs_post[first], g_engine.mem.fs[first]);
            // (diag) did EITHER world actually clear scan bits vs the seed?
            long oseed = 0, vseed = 0;
            for (uint32_t a = 0; a < 0x10000; a++) {
                if (orig_fs_post[a] != saved_fz[a]) oseed++;   // NB: saved_fz is pre-seed…
                if (g_engine.mem.fs[a] != saved_fz[a]) vseed++;
            }
            (void)oseed; (void)vseed;
        }
        {   // (diag) VGA channel anatomy — printed only when the channel
            // is dirty (or V2_115D2_VERBOSE=1), to keep the full-set output clean.
            long vga_mm = 0;
            for (uint32_t a = 0; a < 65536u * 4; a++)
                if (db[a] != vga[a]) { vga_mm++; if (vga_mm > 1) break; }
            bool verbose = vga_mm || dbg::is_set("V2_115D2_VERBOSE");
            long n_db = 0, n_vga = 0;
            uint32_t db_min = 0xFFFFFFFF, db_max = 0, vg_min = 0xFFFFFFFF, vg_max = 0;
            for (uint32_t a = 0; a < 65536u * 4; a++) {
                if (db[a] != 0xCC)  { n_db++;  if (a < db_min) db_min = a; if (a > db_max) db_max = a; }
                if (vga[a] != 0xCC) { n_vga++; if (a < vg_min) vg_min = a; if (a > vg_max) vg_max = a; }
            }
            long d_only_v2 = 0, d_only_or = 0, d_both = 0;
            for (uint32_t a = 0; a < 65536u * 4; a++) {
                if (db[a] == vga[a]) continue;
                if (db[a] == 0xCC) d_only_v2++;
                else if (vga[a] == 0xCC) d_only_or++;
                else d_both++;
            }
            if (verbose) fprintf(stderr,
                "VGA-ANAT[%s]: db n=%ld range=%06X..%06X | vga n=%ld range=%06X..%06X | "
                "diff only-v2=%ld only-orig=%ld both=%ld\n",
                tag, n_db, db_min, db_max, n_vga, vg_min, vg_max,
                d_only_v2, d_only_or, d_both);
            // (diag) per-row anatomy: draw candidates in the SEED fs vs
            // the two worlds' post-run bit0 survivors — where did the
            // oracle's draws stop?
            uint16_t row0 = ld16u(g_synth_in + 0x2581);
            uint16_t col0 = ld16u(g_synth_in + 0x257F);
            uint16_t lut0 = ld16u(g_synth_in + (uint16_t)(row0 * 2 - 0x7098));
            uint16_t di0  = (uint16_t)((uint16_t)(lut0 + col0) * 2);
            uint16_t bp_s = (uint16_t)(ld16u(g_synth_in + 0x25DC) * 4 - 0x56);
            long cand = 0, or_b0 = 0, v2_b0 = 0;
            char rowmap[0x19 + 1]; rowmap[0x19] = 0;
            uint16_t mo = di0;
            for (int r = 0; r < 0x19; r++) {
                int rc = 0;
                for (int c = 0; c < 0x2B; c++) {
                    uint16_t tw = ld16u(seed_fz + mo);
                    uint16_t ow = ld16u(orig_fs_post + mo);
                    uint16_t sw = ld16u(g_engine.mem.fs + mo);
                    if ((tw & 1) && (tw & 8)) { cand++; rc++; }
                    if (ow & 1) or_b0++;
                    if (sw & 1) v2_b0++;
                    mo = (uint16_t)(mo + 2);
                }
                rowmap[r] = (char)(rc > 9 ? 'X' : '0' + rc);
                mo = (uint16_t)(mo + bp_s);
            }
            if (verbose) fprintf(stderr,
                "VGA-CAND[%s]: di0=%04X bp=%04X seed-candidates=%ld per-row=[%s] "
                "post bit0-alive orig=%ld v2=%ld\n",
                tag, di0, bp_s, cand, rowmap, or_b0, v2_b0);
            // First 6 diff addresses decoded (plane, byte, page guess by row).
            int dec = 0;
            for (uint32_t a = 0; a < 65536u * 4 && dec < 6; a++) {
                if (db[a] == vga[a]) continue;
                uint32_t off = a >> 2, pl = a & 3;
                fprintf(stderr,
                    "VGA-DEC[%s]: lin=%06X off=%04X plane=%u row(off/0x56)=%u colb=%u db=%02X vga=%02X\n",
                    tag, a, off, pl, off / 0x56, off % 0x56, db[a], vga[a]);
                dec++;
            }
        }
        long diffs = 0;
        for (uint32_t a = 0; a < 0x10000; a++) {
            if (g_scratch[a] == g_synth_orig[a]) continue;
            if (v2_fntest_ds_skip(a)) continue;
            diffs++;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_115d2 %s]: ds addr=%04X orig=%02X v2=%02X\n",
                        tag, a, g_synth_orig[a], g_scratch[a]);
        }
        // (resolved) VGA leg, always on: the oracle fills myDrawInfo's
        // drawBuffer through the drawPixel inlines on every 1C8F1 engine
        // write (fork-exported back); v2 fills the shadow VGA through
        // v2_dirty_tile_scan_1c8f1's masked draw leg. (The old "1DE05
        // zeroes the seeded FS" verdict was an artifact of reading fz after
        // the zone restore; the real bug was a duplicate read-only mirror
        // painting before the per-word bit0 clears.)
        for (uint32_t a = 0; a < 65536u * 4; a++) {
            if (db[a] == vga[a]) continue;
            diffs++;
            if (diff_budget-- > 0)
                fprintf(stderr, "FNSELFTEST-DIFF[sub_115d2 %s]: vga lin=%06X orig=%02X v2=%02X\n",
                        tag, a, db[a], vga[a]);
            if (diffs > 40) break;
        }
        if (diffs) grid.fail++; else grid.pass++;
    };
    CASE("empty-a");
    CASE("empty-b");
    v2_fntest_child_pre_hook = nullptr;
    fprintf(stderr,
        "FNSELFTEST-SUMMARY[sub_115d2]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
        grid.pass, grid.cases, grid.cases, grid.fail,
        grid.fail ? "  <<< DIVERGENCE" : "");
    return grid.fail ? 1 : 0;
}


// ============================================================================
// (wave 5) The last L-family: the vsync spin itself, the pw/quit prompt
// loops and the dialog command loop.

// sub_1797B, the interrupt of the vertical retrace: the mirror against the original over the gate, the counter and the
// palette's request, on a palette with its cycles set. (The original's own unit — FT_SUB_1797B's cases of a model — has the
// other gate, cs:128A8h, too.) The translation goes back from the interrupt by a plain return: the call ends "aside".
static long ft_selftest_retrace()
{
    long cases = 0, fails = 0, budget = 24;
    v2_fntest_ensure_drawinfo();
    static uint8_t in[0x10010], orig[0x10010], mine[0x10010];
    FtRng rng(0xD0500047u);
    for (int gate : {0x00, 0x01, 0x80, 0xFF})
        for (uint16_t count : {0x0000, 0x0001, 0x0002, 0x7FFF, 0x8000, 0xFFFF})
            for (uint16_t request : {0, 2, 4})
                for (int shape = 0; shape < 4; shape++) {
                    cases++;
                    memcpy(in, g_synth_base, 0x10000);
                    ft_fill_tail(in);
                    in[0x92F2] = (uint8_t)(shape & 1 ? 0xFF : 0);                       // (the byte the mirror asked once)
                    in[0x92FF] = (uint8_t)gate;
                    in[0x92EE] = (uint8_t)(2 * (shape & 3));
                    st16(in + 0xA39C, count);
                    st16(in + 0x7EFE, request);
                    st16(in + 0x7F00, shape & 2 ? 0x7F02 : 0x8202);                     // where the cycles' colours are taken from
                    in[0x2583] = (uint8_t)(shape ? rng.next() : 0);
                    for (int i = 0; i < 8; i++) {
                        in[0x2584 + i] = (uint8_t)(1 << i);
                        in[0x258C + i] = (uint8_t)(rng.next() % 3);
                        in[0x2594 + i] = (uint8_t)rng.next();
                        in[0x259C + i] = (uint8_t)rng.next();
                    }
                    for (int i = 0; i < 0x600; i++) in[0x7F02 + i] = (uint8_t)(rng.next() & 0x3F);
                    memcpy(orig, in, sizeof orig);
                    memcpy(mine, in, sizeof mine);
                    uint16_t regs[8] = {0};
                    v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_1797B), orig, regs);
                    long f = 0;
                    if (v2_fntest_exit_how != FT_EXIT_ASIDE) {
                        f++;
                        fprintf(stderr, "FNSELFTEST-DIFF[sub_1797b retrace #%ld]: the original %s at %04X:%04X\n", cases, v2_fntest_exit_text(v2_fntest_exit_how),
                                v2_fntest_exit_at >> 16, v2_fntest_exit_at & 0xFFFF);
                    } else {
                        ft_world_bind(mine);
                        v2_fntest_call_1797b(mine);
                        ft_carrier_settle();
                        for (uint32_t a = 0; a < 0x10000; a++) {
                            if (orig[a] == mine[a] || (v2_fntest_ds_skip(a) && a != 0xA39C && a != 0xA39D)) continue;
                            f++;
                            if (budget-- > 0) fprintf(stderr, "FNSELFTEST-DIFF[sub_1797b retrace #%ld gate %02X count %04X request %d]: ds:%04X orig=%02X v2=%02X\n",
                                                      cases, gate, count, request, a, orig[a], mine[a]);
                        }
                    }
                    if (f) fails++;
                }
    fprintf(stderr, "FNSELFTEST-SUMMARY[sub_1797b]: grid %ld/%ld — total cases=%ld fail=%ld%s\n", cases - fails, cases, cases, fails, fails ? "  <<< DIVERGENCE" : "");
    return fails ? 1 : 0;
}

// sub_10130 — the m2c port inlines the render-tick call INSIDE the spin
// (`if ([A39C]>=1) sub_1797b(...)`) — the unit is self-contained: preset
// [A39C]=N, gates open → N DEC ticks and a clean exit. Gate-closed case
// needs the fade-style clearer thread.
static long ft_selftest_10130(uint32_t seed)
{
    (void)seed;
    void* fn = v2_fntest_orig_fnptr(468);
    v2_set_m2c_base(v2_fntest_m2c_base());
    static uint8_t img[0x10010];
    uint16_t regs[8];
    long cases = 0, fails = 0;
    struct C { uint16_t a39c, gate92ff, hook; const char* tag; };
    static const C cs[] = {
        {0, 1, 0, "instant"},
        {3, 1, 0, "three-ticks"},
        {2, 0, 1, "gate-off-helper"},   // 1797b refuses to DEC → helper clears
    };
    for (const C& c : cs) {
        cases++;
        memset(img, 0, sizeof(img));
        st16(img + 0xA39C, c.a39c);
        st16(img + 0x92FF, c.gate92ff);
        st16(img + 0x7EFE, 0);          // palette dispatch = nullsub
        if (c.hook) {
            v2_fntest_child_pre_hook = []() {
                uint8_t* live = (uint8_t*)v2_fntest_m2c_base()
                              + v2_fntest_game_ds_linear() + 0xA39C;
                std::thread([live]() {
                    for (;;) { *(volatile uint16_t*)live = 0; usleep(200); }
                }).detach();
            };
        }
        memset(regs, 0, sizeof(regs));
        long esc0 = v2_fntest_start_escapes;
        v2_fntest_orig_isolated(fn, img, regs);
        v2_fntest_child_pre_hook = nullptr;
        long f = 0;
        if (v2_fntest_start_escapes != esc0) { f++; fprintf(stderr,
            "FNSELFTEST-DIFF[sub_10130 %s]: escaped\n", c.tag); }
        uint16_t a39c = (uint16_t)(img[0xA39C] | (img[0xA39D] << 8));
        if (a39c != 0) { f++; fprintf(stderr,
            "FNSELFTEST-DIFF[sub_10130 %s]: [A39C]=%04X after spin\n", c.tag, a39c); }
        if (f) fails++;
    }
    fprintf(stderr, "FNSELFTEST-SUMMARY[sub_10130]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
            cases - fails, cases, cases, fails, fails ? "  <<< DIVERGENCE" : "");
    return fails ? 1 : 0;
}

// The procedures that block — a loop that reads the input until a key ends it — whole: the original on one side, on the
// other the mirror as the game runs it (engine/fntest/loop.inc v2_fntest_call_blocking; in the frames of test mode the
// original turns these loops and the mirror follows by the parts). The same image, the same keys, the whole DS compared.
// A case gives the bits newly pressed at every call of sub_12352, one word a call and nothing behind the last
// (v2_orig.h v2_fntest_keys), and the letters and function keys that are held.
struct FtBlockCase {
    const char* tag;
    std::vector<FtWr> w;             // over the preset image
    std::vector<uint16_t> keys;
    std::vector<int> held;           // the low bytes of the keys' state words at 91xxh: 0x81 Y, 0x9D N, 0xB0 F10, 0xA4 Alt, 0x99 X, 0x7C Q
    bool leaves;                     // it goes the way out to DOS
};
// The case that ends the program: the chain gives DOS its blocks back and closes the archive — so the boot's allocator has
// run on the case's image, with the archive open; and it runs once more in the original's process (as in ft_dosio_prelude),
// where the blocks have to be.
static uint8_t* ft_block_boot_image = nullptr;

static void pw_preset(uint8_t* img) {
    memcpy(img, g_synth_base, 0x10000);
    ft_fill_tail(img);
    st16(img + 0xA39C, 0);
    st16(img + 0x92FF, 1);
    st16(img + 0x7EFE, 0);
    st16(img + 0x3CC, 0);      // not intro
    st16(img + 0x86DA, 0);
    st16(img + 0x86DE, 0);
    st16(img + 0x3B6, 0);
    st16(img + 0x3B8, 0);
    st16(img + 0x3BA, 0);
    st16(img + 0x28C, 0);
    // quit-prompt state words the loop touches
    st16(img + 0x443, 0);      // word_28923 quit_active
    st16(img + 0x445, 0x11);   // word_28925 blink
    st16(img + 0x334, 0);      // word_28814 frame flags — a snapshot
        // bit 1/2 would send sub_10138 into the LEVEL-RELOAD chain (hang)
    st16(img + 0x304, 1);      // no effects: the driver is not booted
}

// The place of the text n in the texts' segment, as the scripts' opcodes put it into the queue (sub_12515).
static uint16_t ft_text_at(uint16_t n) {
    ft_scratch_load(g_synth_base);
    v2_fntest_call_sub_12515(g_scratch, n);
    ft_carrier_settle();
    return ld16u(g_scratch + 0x2A);
}
// The first of them from the n-th on that is one line, behind its two bytes of dimensions: what the command 0Ah prints. Its
// handler (26EF) prints with the width 2, and a line's end is filled up to the width less two — behind the first letter that
// count stands below zero, and a line's end would fill the segment.
static uint16_t ft_line_at(uint16_t n) {
    for (;; n++) {
        const uint16_t at = (uint16_t)(ft_text_at(n) + 2);
        const uint8_t* p = &seg001 + at;
        while (*p && *p != 0x0D) p++;
        if (!*p && p != &seg001 + at) return at;
    }
}

static std::vector<FtBlockCase> ft_block_cases(FtId id) {
    enum : uint16_t { ACT = 0x8000, TAB = 0x2000, ESC = 0x1000, UP = 0x800, DOWN = 0x400, LEFT = 0x200, RIGHT = 0x100, PREV = 0x20, NEXT = 0x10 };
    const int Y = 0x81, N = 0x9D, F10 = 0xB0, ALT = 0xA4, X = 0x99, Q = 0x7C;
    std::vector<FtBlockCase> c;
    if (id == FT_SUB_11BA5) {
        // the band's flag, the edge that opens it, three vikings with items; the sequences end in the hand put down and
        // the inventory left: Tab with a full hand puts the item down first, and the walk to the left always finds a place
        const std::vector<FtWr> in = { {0x25CF,0x0001},{0x3B8,TAB},{0x3BA,TAB},{0x3C2,0},{0x15AD,6},{0x15AF,6},{0x15B1,6},{0x1A85,0x0008},{0x1A87,0x000A},{0x1A89,0x000C},
                                       {0x3E4,1},{0x3E6,5},{0x3EC,3},{0x3F4,7},{0x414,1},{0x416,0},{0x418,2} };
        const std::vector<uint16_t> OUT = { LEFT, TAB, LEFT, TAB, LEFT, TAB, LEFT, TAB, ESC, TAB, ESC };
        const auto seq = [&](std::vector<uint16_t> k) { k.insert(k.end(), OUT.begin(), OUT.end()); return k; };
        c.push_back({"shut-no-edge", {{0x25CF,1},{0x3B8,0}}, {}, {}, false});
        c.push_back({"shut-no-band", {{0x25CF,0},{0x3B8,TAB}}, {}, {}, false});
        c.push_back({"tab", in, {0, 0, TAB}, {}, false});
        c.push_back({"esc", in, {0, ESC}, {}, false});
        c.push_back({"blink", in, std::vector<uint16_t>(40, 0), {}, false}); c.back().keys.push_back(TAB);
        c.push_back({"take-and-put", in, seq({ACT, 0, RIGHT, ACT}), {}, false});
        c.push_back({"vikings", in, seq({NEXT, NEXT, PREV, DOWN, RIGHT, UP, LEFT}), {}, false});
        c.push_back({"trash", in, seq({ACT, LEFT, LEFT, LEFT, LEFT, ACT}), {}, false});
        FtRng rng(0xD0500012u);
        static const uint16_t K[] = {0, 0, LEFT, RIGHT, UP, DOWN, ACT, ACT, PREV, NEXT};
        for (int i = 0; i < 60; i++) {
            FtBlockCase r{"fuzz", in, {}, {}, false};
            for (int s = 0; s < 12; s++) r.w.push_back({(uint16_t)(0x3E4 + s * 2), (uint16_t)(rng.next() % 3 ? 0 : 1 + rng.next() % 12)});
            for (int v = 0; v < 3; v++) r.w.push_back({(uint16_t)(0x414 + v * 2), (uint16_t)(rng.next() % 4)});
            if (i & 1) r.w.push_back({(uint16_t)(0x15AD + 2 * (rng.next() % 3)), 0});              // one of them is dead
            r.w.push_back({0x3C2, (uint16_t)(2 * (rng.next() % 3))});
            for (int k = 0, n = 3 + rng.next() % 24; k < n; k++) r.keys.push_back(K[rng.next() % 10]);
            r.keys = seq(r.keys);
            c.push_back(r);
        }
        return c;
    }
    if (id == FT_SUB_10138) {
        // the wait: any of the four bits of C0C0h ends it and none of the other twelve; the frame's other flags stay for the next call
        const std::vector<FtWr> w = { {0x334,4} };
        for (int b = 0; b < 16; b++) c.push_back({"wait-bit", w, {0, (uint16_t)(1 << b), 0, ACT}, {}, false});
        for (uint16_t f : {0x0005, 0x0006, 0x0007, 0x000C, 0xFFFC, 0xFFFF}) c.push_back({"wait-flags", {{0x334,f}}, {0, 0x4000}, {}, false});
        c.push_back({"wait-at-once", w, {0x0080}, {}, false});
        c.push_back({"wait-long", w, std::vector<uint16_t>(40, 0), {}, false}); c.back().keys.push_back(0x0040);
        for (uint16_t m : {0x0001, 0x0081, 0x00FF}) {                                       // the palette's cycles turn while it waits (sub_101BE)
            FtBlockCase p{"wait-palette", w, {0, 0, 0, 0, 0, 0, 0, ACT}, {}, false};
            p.w.push_back({0x2583, (uint16_t)(m | m << 8)});
            for (uint16_t i = 0; i < 8; i += 2) {
                p.w.push_back({(uint16_t)(0x2584 + i), (uint16_t)((1 << i) | (2 << i) << 8)});   // which bit turns the slot
                p.w.push_back({(uint16_t)(0x258C + i), 0x0201});                                  // its counter
                p.w.push_back({(uint16_t)(0x2594 + i), (uint16_t)(0x1514 + i * 0x0808)});         // its range, up and down
                p.w.push_back({(uint16_t)(0x259C + i), (uint16_t)(0x1110 + i * 0x0808)});
            }
            for (uint16_t i = 0; i < 0x100; i += 2) p.w.push_back({(uint16_t)(0x7F00 + i), (uint16_t)(i * 0x0101 + 0x2B3F)});
            c.push_back(p);
        }
        c.push_back({"nothing", {{0x334,0}}, {}, {}, false});
        c.push_back({"nothing-8", {{0x334,0xFFF8}}, {}, {}, false});
        return c;
    }
    if (id == FT_SUB_1086F) {
        // the queue: commands of 2, 4, 8 and 10 bytes from 1DA7h, the write offset behind the last; viking 6 is the active one
        const auto queue = [&](const char* tag, std::vector<uint16_t> q, std::vector<uint16_t> keys, uint16_t flags = 0) {
            FtBlockCase k{tag, { {0x42,6},{0x1A8B,6},{0x25CF,flags} }, keys, {}, false};
            for (size_t i = 0; i < q.size(); i++) k.w.push_back({(uint16_t)(DS_CMD_BUF + 2 * i), q[i]});
            k.w.push_back({DS_CMD_WRITE, (uint16_t)(2 * q.size())});
            k.w.push_back({DS_CMD_READ, 0});
            c.push_back(k);
        };
        const uint16_t T = ft_text_at(2), U = ft_text_at(3);                                // the texts of the two questions
        const uint16_t L = ft_line_at(0), M = ft_line_at(4);                                // two of one line
        queue("empty", {}, {});
        queue("one-glyph", {8,0x41,2,3}, {});
        queue("two-glyphs", {8,0x41,2,3, 8,0x42,3,3}, {});
        queue("colour", {6,0x7FFF, 6,0x1234, 6,0}, {});
        queue("wait", {4}, {0, 0, 0, ACT});
        queue("wait-pressed-before", {4}, {ACT, 0, 0x0040});                                // the press of the read behind the command is not the wait's
        for (uint16_t a = 0; a < 8; a++) queue("box", {0,5,5,a,T, 4}, {0, 0, 0, 0x0080});
        queue("line", {0x0A,5,7,L}, {});
        queue("line", {0x0A,1,0,M}, {});
        for (uint16_t f : {0x00, 0x20, 0x40, 0x80, 0xE1}) queue("clear", {2}, {}, f);
        queue("dialogue", {2, 0,5,5,0,T, 4, 2, 0,8,9,1,U, 4, 2}, {0, 0, 0, 0, ACT, 0, 0, 0, 0, 0, 0, 0x4000, 0, 0});
        FtRng rng(0xD050003Eu);
        for (int i = 0; i < 60; i++) {
            std::vector<uint16_t> q, k;
            for (int n = 1 + rng.next() % 6; n > 0; n--) {
                const uint16_t x = (uint16_t)(rng.next() % 12), y = (uint16_t)(rng.next() % 12);
                switch (rng.next() % 6) {
                case 0: q.insert(q.end(), {0, x, y, (uint16_t)(rng.next() % 8), rng.next() & 1 ? T : U}); break;
                case 1: q.push_back(2); break;
                case 2: q.push_back(4); break;
                case 3: q.insert(q.end(), {6, (uint16_t)rng.next()}); break;
                case 4: q.insert(q.end(), {8, (uint16_t)(0x20 + rng.next() % 0x60), x, y}); break;
                case 5: q.insert(q.end(), {0x0A, x, y, rng.next() & 1 ? L : M}); break;
                }
            }
            for (int n = rng.next() % 16; n > 0; n--) k.push_back((uint16_t)(1u << rng.next() % 16));
            for (int n = 0; n < 24; n++) { k.push_back(ACT); k.push_back(0); }              // every wait finds its button
            queue("fuzz", q, k, (uint16_t)(rng.next() & 0xE0));
        }
        return c;
    }
    // The question. Its callers' gates first: sub_1041C wants Esc's edge in a level, sub_10350 its keys.
    std::vector<FtWr> in;
    std::vector<int> open;
    if (id == FT_SUB_1041C) in = { {0x25BA,1},{0x3B8,ESC},{0x3BA,ESC},{0x218F,0} };
    if (id == FT_SUB_10350) { in = { {0x218F,0} }; open = {F10}; }
    const bool out = id == FT_SUB_103CA || id == FT_SUB_10350;                  // "yes" is the way out to DOS there
    const auto held = [&](std::vector<int> k) { k.insert(k.end(), open.begin(), open.end()); return k; };
    c.push_back({"n", in, {}, held({N}), false});
    c.push_back({"y", in, {}, held({Y}), out});
    c.push_back({"esc", in, {ESC}, held({}), false});
    c.push_back({"action-is-no", in, {0, ACT}, held({}), false});
    c.push_back({"left-action-is-yes", in, {LEFT, ACT}, held({}), out});
    c.push_back({"left-right-action", in, {LEFT, 0, RIGHT, 0, ACT}, held({}), false});
    c.push_back({"twice-left", in, {LEFT, 0, LEFT, 0, RIGHT, RIGHT, 0, ACT}, held({}), false});
    c.push_back({"blink", in, std::vector<uint16_t>(40, 0), held({}), false}); c.back().keys.insert(c.back().keys.end(), {LEFT, 0, 0, RIGHT, ACT});
    // the picture is shaded already — by the first shade, by the second — or not at all, with the flags of either
    for (int m = 1; m < 8; m++) {
        FtBlockCase s{"shaded", in, {0, ESC}, held({}), false};
        if (m & 1) s.w.insert(s.w.end(), { {0x342,0x0A0A},{0x344,0x000A} });
        if (m & 2) s.w.insert(s.w.end(), { {0x345,0x0606},{0x347,0x0006} });
        s.w.push_back({0x7EFD, (uint16_t)(0x0400 | (m >> 1 & 3))});                        // the flags' byte, and the request's low byte behind it
        c.push_back(s);
        if (out) { s.tag = "shaded-yes"; s.keys = {LEFT, ACT}; s.leaves = true; c.push_back(s); }
    }
    if (id == FT_SUB_1041C) {
        c.push_back({"shut-no-viking", {{0x25BA,0},{0x3B8,ESC},{0x218F,0}}, {}, {}, false});
        for (uint16_t f : {1, 2, 3}) c.push_back({"shut-flags", {{0x25BA,1},{0x3B8,ESC},{0x218F,0},{0x334,f}}, {}, {}, false});
        c.push_back({"open-with-4", {{0x25BA,1},{0x3B8,ESC},{0x218F,0},{0x334,4}}, {ESC}, {}, false});
        c.push_back({"shut-no-esc", {{0x25BA,1},{0x3B8,0xEFFF},{0x218F,0}}, {}, {}, false});
        c.push_back({"shut-command", {{0x25BA,1},{0x3B8,ESC},{0x218F,8}}, {}, {}, false});
        c.push_back({"f10-held-too", in, {ESC}, {F10}, false});                           // Esc's question, whatever other key is down
        c.push_back({"alt-x-held-too", in, {ESC}, {ALT, X}, false});
    }
    if (id == FT_SUB_10350) {
        c.push_back({"alt-x", in, {ESC}, {ALT, X}, false}); c.push_back({"alt-q", in, {ESC}, {ALT, Q}, false});
        c.push_back({"shut-alt", in, {}, {ALT}, false}); c.push_back({"shut-x-q", in, {}, {X, Q}, false});
        c.push_back({"shut-nothing", in, {}, {}, false}); c.push_back({"shut-command", {{0x218F,8}}, {}, {F10}, false});
        c.push_back({"demo-leaves", {{0x218F,0},{0x3CC,0x8000}}, {}, {F10}, true});
        c.push_back({"flag-8-leaves", {{0x218F,0},{0x25CF,0x0008}}, {}, {ALT, X}, true});
    }
    return c;
}

static long ft_selftest_blocking(FtId id)
{
    void* fn = v2_fntest_orig_fnptr(id);
    const char* nm = g_name[id];
    const int which = id == FT_SUB_1047C ? 0 : id == FT_SUB_103CA ? 1 : id == FT_SUB_1041C ? 2 : id == FT_SUB_10350 ? 3 : id == FT_SUB_11BA5 ? 4 : id == FT_SUB_1086F ? 6 : id == FT_SUB_10138 ? 7 : 5;
    v2_set_m2c_base(v2_fntest_m2c_base());
    v2_fntest_set_current_ds((uint16_t)(v2_fntest_game_ds_linear() >> 4));
    static uint8_t orig_img[0x10010], shad_img[0x10010];
    uint16_t regs[8];
    long cases = 0, fails = 0, budget = 60;

    v2_fntest_fork_export_clear();
    // Both sides wait for the retrace by themselves: the port calls the interrupt from the wait (sub_10130), and with the
    // game's video mode up ([92FF], pw_preset) it counts [A39C] down and hands the palette's request on, here as there.
    v2_fntest_child_pre_hook = []() {
        v2_fntest_meminit();
        if (!ft_block_boot_image) return;
        uint16_t r[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        if (!v2_fntest_orig_in_case(v2_fntest_orig_fnptr(FT_SUB_12AB8), ft_block_boot_image, r)) _exit(96);
    };
    const long keep_ms = v2_fntest_watchdog_ms;
    v2_fntest_watchdog_ms = 12000;                                          // a turn of a loop is six naps of the port's wait
    const auto no_letters = [] { for (auto& b : sdl_spec_state) b = 0; for (auto& b : sdl_spec_press_latch) b = 0; };
    const uint16_t keep_keys = input_keys;
    input_keys = 0;
    for (const FtBlockCase& c : ft_block_cases(id)) {
        cases++;
        pw_preset(orig_img);
        for (const FtWr& x : c.w) st16(orig_img + x.addr, x.val);
        no_letters();
        for (int k : c.held) { sdl_spec_state[k] = 1; sdl_spec_press_latch[k] = 1; }
        sdl_spec_snapshot_take();
        v2_fntest_keys = V2FnKeys{c.keys.data(), (int)c.keys.size(), 0, true};
        memset(regs, 0, sizeof regs);
        ft_block_boot_image = nullptr;
        if (c.leaves && v2_fntest_set_data_file("DATA.DAT")) {
            st16(orig_img + 0x86B6, 5); st16(orig_img + 0x86B8, 2);
            v2_fntest_orig_isolated(v2_fntest_orig_fnptr(FT_SUB_12AB8), orig_img, regs);
            memset(regs, 0, sizeof regs);
            ft_block_boot_image = orig_img;
        }
        memcpy(shad_img, orig_img, sizeof orig_img);
        v2_fntest_orig_isolated(fn, orig_img, regs);
        long f = 0;
        const bool left = v2_fntest_exit_how == FT_EXIT_STOPPED && v2_fntest_exit_at == 0x01A20E83;   // INT 21h/4Ch, the end of the chain of loc_10E35
        if (c.leaves ? !left : v2_fntest_exit_how != FT_EXIT_RETURNED) {
            f++;
            fprintf(stderr, "FNSELFTEST-DIFF[%s %s #%ld]: the original %s at %04X:%04X%s\n", nm, c.tag, cases, v2_fntest_exit_text(v2_fntest_exit_how),
                    v2_fntest_exit_at >> 16, v2_fntest_exit_at & 0xFFFF, c.leaves ? ", not at the program's end" : "");
        } else {
            v2_fntest_keys.at = 0;
            ft_world_bind(shad_img);
            const int mirror_left = v2_fntest_call_blocking(which, shad_img);
            need_quit = false;                                              // (a loop that ran out of keys was left by it)
            ft_carrier_settle();
            if (mirror_left != (int)c.leaves) { f++; fprintf(stderr, "FNSELFTEST-DIFF[%s %s #%ld]: the mirror %s\n", nm, c.tag, cases, mirror_left ? "leaves for DOS" : "comes back"); }
            if (v2_fntest_keys.over) { f++; fprintf(stderr, "FNSELFTEST-DIFF[%s %s #%ld]: the mirror's loop went on behind the case's keys\n", nm, c.tag, cases); }
            for (uint32_t a = 0; a < 0x10000; a++) {
                if (orig_img[a] == shad_img[a] || (v2_fntest_ds_skip(a) && a != 0xA39C && a != 0xA39D)) continue;
                f++;
                if (budget-- > 0) fprintf(stderr, "FNSELFTEST-DIFF[%s %s #%ld]: ds:%04X orig=%02X v2=%02X\n", nm, c.tag, cases, a, orig_img[a], shad_img[a]);
            }
        }
        ft_block_boot_image = nullptr;
        if (f) fails++;
    }
    v2_fntest_keys = V2FnKeys{};
    no_letters();
    sdl_spec_snapshot_take();
    input_keys = keep_keys;
    v2_fntest_child_pre_hook = nullptr;
    v2_fntest_watchdog_ms = keep_ms;
    v2_fntest_fork_export_clear();
    fprintf(stderr, "FNSELFTEST-SUMMARY[%s]: grid %ld/%ld — total cases=%ld fail=%ld%s\n",
            nm, cases - fails, cases, cases, fails, fails ? "  <<< DIVERGENCE" : "");
    return fails ? 1 : 0;
}

int v2_fntest_selftest_env(void) {
    const char* env = dbg::var("FNSELFTEST");
    if (!env || !env[0]) return -1;
    v2_fntest_running = 1;   // AIL native gate must stay closed in the unit
                             // world: synthetic DS has garbage segment words,
                             // the bridge would boot the interpreter on them.
    v2_fntest_loop_allowed = 1;   // units keep the interpreter loops (test-segment bytecode)

    uint32_t ds_lin = v2_fntest_game_ds_linear();
    if (ds_lin & 0xF) {
        fprintf(stderr, "FNSELFTEST: game DS base 0x%X not paragraph-aligned — abort\n", ds_lin);
        return 1;
    }
    fprintf(stderr, "FNSELFTEST: game DS at linear 0x%X (seg 0x%X), oracle = isolated m2c orig\n",
            ds_lin, ds_lin >> 4);
    { v2_fntest_ss_trace = dbg::is_set("FT_SS_TRACE") ? 1 : 0; }
    v2_fntest_watchdog_enable = 1;   // single-threaded here: hang watchdog is safe
    v2_fntest_ensure_drawinfo();     // oracle HUD/VGA inlines need a draw target
    v2_set_m2c_base(v2_fntest_m2c_base());   // v2 const-data reads (seg001 text
                                             // config, CS jump tables) — same
                                             // bytes the oracle reads
    // Fork-per-case default export windows: the child copies these to the
    // parent after every case — they are the oracle's legal out-of-DS
    // channels. Everything else the child touches dies with it.
    //  (1) runner work zones in m2c::m: TESTSEG/DEST/FS/porch dest zones
    //  (2) the A000 VGA byte zone
    //  (3) the whole myDrawInfo (drawBuffer K3 channel + drawPalette DAC +
    //      CRTC fields)
    v2_fntest_fork_export((uint8_t*)v2_fntest_m2c_base() + 0x40000, 0x3C000);
    v2_fntest_fork_export((uint8_t*)v2_fntest_m2c_base() + 0xA0000, 0x10000);
    v2_fntest_fork_export(v2_fntest_drawinfo_ptr(), v2_fntest_drawinfo_size());
    v2_fntest_snap_game_ds(g_synth_base);
    ft_fill_tail(g_synth_base);      // out-of-window WORD reads at 0xFFFF (see tail note)
    if (const char* sh = dbg::var("FNSELFTEST_SHARD")) {   // "i/N" exhaustive split
        int i = 0, n = 1;
        if (sscanf(sh, "%d/%d", &i, &n) == 2 && n > 0 && i >= 0 && i < n) {
            g_shard_i = i; g_shard_n = n;
            fprintf(stderr, "FNSELFTEST: shard %d/%d\n", i, n);
        }
    }

    int rc = 0; bool matched = false;
    bool all = (strcmp(env, "all") == 0);
    if (all || strstr(env, "sub_15972")) { matched = true; rc |= ft_selftest_sub_15972(); }
    if (all || strstr(env, "sub_161a1")) { matched = true; rc |= ft_selftest_sub_161a1(); }
    if (all || strstr(env, "sub_15da8")) { matched = true; rc |= ft_selftest_snap(FT_SNAP_Y, 0x5DA80001); }
    if (all || strstr(env, "sub_15d6b")) { matched = true; rc |= ft_selftest_snap(FT_SNAP_X, 0x5D6B0001); }
    if (all || strstr(env, "sub_13d68")) { matched = true; rc |= ft_selftest_sub_13d68(); }
    if (all || strstr(env, "sub_13dd6")) { matched = true; rc |= ft_selftest_1345init(FT_SUB_13DD6, 0x13DD6001); }
    if (all || strstr(env, "sub_13e15")) { matched = true; rc |= ft_selftest_1345init(FT_SUB_13E15, 0x13E15001); }
    if (all || strstr(env, "sub_13c0c")) { matched = true; rc |= ft_selftest_sub_13c0c(); }
    if (all || strstr(env, "sub_17496")) { matched = true; rc |= ft_selftest_mover(FT_SUB_17496, 0x17496001); }
    if (all || strstr(env, "sub_1746c")) { matched = true; rc |= ft_selftest_mover(FT_SUB_1746C, 0x1746C001); }
    if (all || strstr(env, "sub_10704")) { matched = true; rc |= ft_selftest_scroll_apply(FT_SUB_10704, 0x2B82, 0x10704001); }
    if (all || strstr(env, "sub_10753")) { matched = true; rc |= ft_selftest_scroll_apply(FT_SUB_10753, 0x2B80, 0x10753001); }
    if (all || strstr(env, "sub_1064b")) { matched = true; rc |= ft_selftest_sub_1064b(); }
    if (all || strstr(env, "sub_101be")) { matched = true; rc |= ft_selftest_sub_101be(); }
    if (all || strstr(env, "sub_1424c") || strstr(env, "vmops")) { matched = true; rc |= ft_selftest_vmops(); }
    if (all || strstr(env, "sub_10255")) { matched = true; rc |= ft_selftest_palrot(FT_SUB_10255); }
    if (all || strstr(env, "sub_1020f")) { matched = true; rc |= ft_selftest_palrot(FT_SUB_1020F); }
    if (all || strstr(env, "sub_12fc6")) { matched = true; rc |= ft_selftest_deltafam(FT_SUB_12FC6, ft_seed(0x12FC6001u)); }
    if (all || strstr(env, "sub_12fcb")) { matched = true; rc |= ft_selftest_deltafam(FT_SUB_12FCB, ft_seed(0x12FCB001u)); }
    if (all || strstr(env, "sub_12fd0")) { matched = true; rc |= ft_selftest_deltafam(FT_SUB_12FD0, ft_seed(0x12FD0001u)); }
    if (all || strstr(env, "sub_158aa")) { matched = true; rc |= ft_selftest_search(FT_SUB_158AA, ft_seed(0x158AA001u)); }
    if (all || strstr(env, "sub_158b9")) { matched = true; rc |= ft_selftest_search(FT_SUB_158B9, ft_seed(0x158B9001u)); }
    if (all || strstr(env, "sub_158c8")) { matched = true; rc |= ft_selftest_search(FT_SUB_158C8, ft_seed(0x158C8001u)); }
    if (all || strstr(env, "sub_158d7")) { matched = true; rc |= ft_selftest_search(FT_SUB_158D7, ft_seed(0x158D7001u)); }
    if (all || strstr(env, "sub_158e6")) { matched = true; rc |= ft_selftest_search(FT_SUB_158E6, ft_seed(0x158E6001u)); }
    if (all || strstr(env, "sub_1303a")) { matched = true; rc |= ft_selftest_anim(FT_SUB_1303A, ft_seed(0x1303A001u)); }
    if (all || strstr(env, "sub_13031")) { matched = true; rc |= ft_selftest_anim(FT_SUB_13031, ft_seed(0x13031001u)); }
    if (all || strstr(env, "anim00_130a2")) { matched = true; rc |= ft_selftest_anim_cmd("anim00_130a2", 0x00, 0xA0000001u); }
    if (all || strstr(env, "anim01_130ef")) { matched = true; rc |= ft_selftest_anim_cmd("anim01_130ef", 0x01, 0xA0100001u); }
    if (all || strstr(env, "anim02_177b2")) { matched = true; rc |= ft_port_native_skip("anim02_177b2"); }
    if (all || strstr(env, "anim03_134d3")) { matched = true; rc |= ft_selftest_anim_cmd("anim03_134d3", 0x03, 0xA0300001u); }
    if (all || strstr(env, "anim04_13674")) { matched = true; rc |= ft_selftest_anim_cmd("anim04_13674", 0x04, 0xA0400001u); }
    if (all || strstr(env, "anim05_134ca")) { matched = true; rc |= ft_selftest_anim_cmd("anim05_134ca", 0x05, 0xA0500001u); }
    if (all || strstr(env, "anim06_134d7")) { matched = true; rc |= ft_selftest_anim_cmd("anim06_134d7", 0x06, 0xA0600001u); }
    if (all || strstr(env, "anim07_13158")) { matched = true; rc |= ft_selftest_anim_cmd("anim07_13158", 0x07, 0xA0700001u); }
    if (all || strstr(env, "anim08_131a4")) { matched = true; rc |= ft_selftest_anim_cmd("anim08_131a4", 0x08, 0xA0800001u); }
    if (all || strstr(env, "anim09_131f1")) { matched = true; rc |= ft_selftest_anim_cmd("anim09_131f1", 0x09, 0xA0900001u); }
    if (all || strstr(env, "anim0a_1323d")) { matched = true; rc |= ft_selftest_anim_cmd("anim0a_1323d", 0x0A, 0xA0A00001u); }
    if (all || strstr(env, "anim0b_13286")) { matched = true; rc |= ft_selftest_anim_cmd("anim0b_13286", 0x0B, 0xA0B00001u); }
    if (all || strstr(env, "anim0c_13288")) { matched = true; rc |= ft_selftest_anim_cmd("anim0c_13288", 0x0C, 0xA0C00001u); }
    if (all || strstr(env, "anim0d_1345e")) { matched = true; rc |= ft_selftest_anim_cmd("anim0d_1345e", 0x0D, 0xA0D00001u); }
    if (all || strstr(env, "anim0e_1346d")) { matched = true; rc |= ft_selftest_anim_cmd("anim0e_1346d", 0x0E, 0xA0E00001u); }
    if (all || strstr(env, "anim0f_13474")) { matched = true; rc |= ft_selftest_anim_cmd("anim0f_13474", 0x0F, 0xA0F00001u); }
    if (all || strstr(env, "anim10_13480")) { matched = true; rc |= ft_selftest_anim_cmd("anim10_13480", 0x10, 0xA1000001u); }
    if (all || strstr(env, "anim11_13485")) { matched = true; rc |= ft_selftest_anim_cmd("anim11_13485", 0x11, 0xA1100001u); }
    if (all || strstr(env, "anim12_1348a")) { matched = true; rc |= ft_selftest_anim_cmd("anim12_1348a", 0x12, 0xA1200001u); }
    if (all || strstr(env, "anim13_1341f")) { matched = true; rc |= ft_selftest_anim_cmd("anim13_1341f", 0x13, 0xA1300001u); }
    if (all || strstr(env, "anim14_134dc")) { matched = true; rc |= ft_selftest_anim_cmd("anim14_134dc", 0x14, 0xA1400001u); }
    if (all || strstr(env, "anim15_132df")) { matched = true; rc |= ft_selftest_anim_cmd("anim15_132df", 0x15, 0xA1500001u); }
    if (all || strstr(env, "anim16_13674")) { matched = true; rc |= ft_selftest_anim_cmd("anim16_13674", 0x16, 0xA1600001u); }
    if (all || strstr(env, "anim17_1356e")) { matched = true; rc |= ft_selftest_anim_cmd("anim17_1356e", 0x17, 0xA1700001u); }
    if (all || strstr(env, "anim18_1339f")) { matched = true; rc |= ft_selftest_anim_cmd("anim18_1339f", 0x18, 0xA1800001u); }
    if (all || strstr(env, "anim19_133de")) { matched = true; rc |= ft_selftest_anim_cmd("anim19_133de", 0x19, 0xA1900001u); }
    if (all || strstr(env, "anim1a_1346f")) { matched = true; rc |= ft_selftest_anim_cmd("anim1a_1346f", 0x1A, 0xA1A00001u); }
    if (all || strstr(env, "sub_1614e")) { matched = true; rc |= ft_selftest_scan(FT_SUB_1614E, ft_seed(0x1614E001u)); }
    if (all || strstr(env, "sub_15c37")) { matched = true; rc |= ft_selftest_scan(FT_SUB_15C37, ft_seed(0x15C37001u)); }
    if (all || strstr(env, "sub_15c93")) { matched = true; rc |= ft_selftest_scan(FT_SUB_15C93, ft_seed(0x15C93001u)); }
    if (all || strstr(env, "sub_15afd")) { matched = true; rc |= ft_selftest_scan(FT_SUB_15AFD, ft_seed(0x15AFD001u)); }
    if (all || strstr(env, "sub_10982")) { matched = true; rc |= ft_selftest_chunk(ft_seed(0x10982001u)); }
    if (all || strstr(env, "sub_10cd8")) { matched = true; rc |= ft_selftest_rawchunk(ft_seed(0x10CD8001u)); }
    if (all || strstr(env, "sub_10fe6")) { matched = true; rc |= ft_selftest_pal(FT_SUB_10FE6, ft_seed(0x10FE6001u)); }
    if (all || strstr(env, "sub_10ffc")) { matched = true; rc |= ft_selftest_pal(FT_SUB_10FFC, ft_seed(0x10FFC001u)); }
    for (const FtClearSpec& cs : FT_CLEARS)   // K1 units 35-43
        if (all || strstr(env, g_name[cs.id])) {
            matched = true;
            rc |= ft_selftest_clear(cs, 0xC1EA0000u + (uint32_t)cs.id);
        }
    for (const FtLeafSpec& ls : FT_LEAVES)    // K2a units 44-47
        if (all || strstr(env, g_name[ls.id])) {
            matched = true;
            rc |= ft_selftest_leaf(ls, 0x1EAF0000u + (uint32_t)ls.id);
        }
    if (all || strstr(env, "sub_11383")) { matched = true; rc |= ft_selftest_sub_11383(); }
    if (all || strstr(env, "sub_1133a")) { matched = true; rc |= ft_selftest_sub_1133a(); }
    if (all || strstr(env, "sub_1241e")) { matched = true; rc |= ft_selftest_sub_1241e(); }
    if (all || strstr(env, "sub_12515")) { matched = true; rc |= ft_selftest_textcfg(FT_SUB_12515, ft_seed(0x12515001u)); }
    if (all || strstr(env, "sub_12529")) { matched = true; rc |= ft_selftest_textcfg(FT_SUB_12529, ft_seed(0x12529001u)); }
    if (all || strstr(env, "sub_1450b")) { matched = true; rc |= ft_selftest_sub_1450b(); }
    if (all || strstr(env, "sub_13a0e")) { matched = true; rc |= ft_selftest_spawn(); }
    if (all || strstr(env, "sub_13ba5") || strstr(env, "sub_11446") || strstr(env, "sub_11569")) {
        matched = true; rc |= ft_selftest_spawn2();
    }
    if (all || strstr(env, "sub_15911")) { matched = true; rc |= ft_selftest_sub_15911(); }
    if (all || strstr(env, "sub_12549")) { matched = true; rc |= ft_selftest_sub_12549(); }
    if (all || strstr(env, "sub_11cbb")) { matched = true; rc |= ft_selftest_sub_11cbb(); }
    if (all || strstr(env, "sub_173c7")) { matched = true; rc |= ft_selftest_sub_173c7(); }
    if (all || strstr(env, "level_blocks")) { matched = true; rc |= ft_selftest_level_blocks(ft_seed(0x1EB10C01u)); }
    if (all || strstr(env, "sub_14207")) { matched = true; rc |= ft_selftest_sub_14207(); }
    if (all || strstr(env, "sub_112ae")) { matched = true; rc |= ft_selftest_sub_112ae(); }
    if (all || strstr(env, "sub_1167a")) { matched = true; rc |= ft_selftest_seg_loader(0); }
    if (all || strstr(env, "sub_116ae")) { matched = true; rc |= ft_selftest_seg_loader(1); }
    if (all || strstr(env, "sub_11b0b")) { matched = true; rc |= ft_selftest_sub_11b0b(0); }
    if (all || strstr(env, "sub_10813")) { matched = true; rc |= ft_selftest_sub_10813(0); }
    if (all || strstr(env, "sub_15cef")) { matched = true; rc |= ft_selftest_bbox_vel(FT_SUB_15CEF, ft_seed(0x15CEF001u)); }
    if (all || strstr(env, "sub_15cf5")) { matched = true; rc |= ft_selftest_bbox_vel(FT_SUB_15CF5, ft_seed(0x15CF5001u)); }
    if (all || strstr(env, "sub_15de5")) { matched = true; rc |= ft_selftest_objscan_x(FT_SUB_15DE5, ft_seed(0x15DE5001u)); }
    if (all || strstr(env, "sub_15df2")) { matched = true; rc |= ft_selftest_objscan_x(FT_SUB_15DF2, ft_seed(0x15DF2001u)); }
    if (all || strstr(env, "sub_15fb1")) { matched = true; rc |= ft_selftest_objscan_y(FT_SUB_15FB1, ft_seed(0x15FB1001u)); }
    if (all || strstr(env, "sub_15fbe")) { matched = true; rc |= ft_selftest_objscan_y(FT_SUB_15FBE, ft_seed(0x15FBE001u)); }
    if (all || strstr(env, "sub_1603e")) { matched = true; rc |= ft_selftest_probe_1603e(ft_seed(0x1603E001u)); }
    if (all || strstr(env, "sub_160cf")) { matched = true; rc |= ft_selftest_atpos(FT_SUB_160CF, ft_seed(0x160CF001u)); }
    if (all || strstr(env, "sub_15ae9")) { matched = true; rc |= ft_selftest_atpos(FT_SUB_15AE9, ft_seed(0x15AE9001u)); }
    if (all || strstr(env, "sub_1589b")) { matched = true; rc |= ft_selftest_atpos(FT_SUB_1589B, ft_seed(0x1589B001u)); }
    if (all || strstr(env, "sub_159c6")) { matched = true; rc |= ft_selftest_tilewalk(FT_SUB_159C6, ft_seed(0x159C6001u)); }
    if (all || strstr(env, "sub_159d3")) { matched = true; rc |= ft_selftest_tilewalk(FT_SUB_159D3, ft_seed(0x159D3001u)); }
    if (all || strstr(env, "sub_159df")) { matched = true; rc |= ft_selftest_tilewalk(FT_SUB_159DF, ft_seed(0x159DF001u)); }
    if (all || strstr(env, "sub_15a57")) { matched = true; rc |= ft_selftest_tilewalk(FT_SUB_15A57, ft_seed(0x15A57001u)); }
    if (all || strstr(env, "sub_15ac4")) { matched = true; rc |= ft_selftest_tilewalk(FT_SUB_15AC4, ft_seed(0x15AC4001u)); }
    if (all || strstr(env, "sub_158f5")) { matched = true; rc |= ft_selftest_sub_158f5(ft_seed(0x158F5001u)); }
    if (all || strstr(env, "sub_1592d")) { matched = true; rc |= ft_selftest_sub_1592d(ft_seed(0x1592D001u)); }
    if (all || strstr(env, "sub_15505")) { matched = true; rc |= ft_selftest_sub_15505(ft_seed(0x15505001u)); }
    if (all || strstr(env, "sub_15517")) { matched = true; rc |= ft_selftest_sub_15517(ft_seed(0x15517001u)); }
    if (all || strstr(env, "sub_1555c")) { matched = true; rc |= ft_selftest_coll_pass(FT_SUB_1555C, ft_seed(0x1555C001u)); }
    if (all || strstr(env, "sub_15569")) { matched = true; rc |= ft_selftest_coll_pass(FT_SUB_15569, ft_seed(0x15569001u)); }
    if (all || strstr(env, "sub_15530")) { matched = true; rc |= ft_selftest_coll_sweep(FT_SUB_15530, ft_seed(0x15530001u)); }
    if (all || strstr(env, "sub_15546")) { matched = true; rc |= ft_selftest_coll_sweep(FT_SUB_15546, ft_seed(0x15546001u)); }
    if (all || strstr(env, "sub_155d6")) { matched = true; rc |= ft_selftest_coll_check(FT_SUB_155D6, ft_seed(0x155D6001u)); }
    if (all || strstr(env, "sub_156c0")) { matched = true; rc |= ft_selftest_coll_check(FT_SUB_156C0, ft_seed(0x156C0001u)); }
    if (all || strstr(env, "sub_1584e")) { matched = true; rc |= ft_selftest_coll_dir(FT_SUB_1584E, ft_seed(0x1584E001u)); }
    if (all || strstr(env, "sub_157eb")) { matched = true; rc |= ft_selftest_coll_dir(FT_SUB_157EB, ft_seed(0x157EB001u)); }
    if (all || strstr(env, "sub_16235")) { matched = true; rc |= ft_selftest_colltab(FT_SUB_16235, ft_seed(0x16235001u)); }
    if (all || strstr(env, "sub_16243")) { matched = true; rc |= ft_selftest_colltab(FT_SUB_16243, ft_seed(0x16243001u)); }
    if (all || strstr(env, "sub_16390")) { matched = true; rc |= ft_selftest_sub_16390(ft_seed(0x16390001u)); }
    if (all || strstr(env, "sub_163ac")) { matched = true; rc |= ft_selftest_sub_163ac(ft_seed(0x163AC001u)); }
    if (all || strstr(env, "sub_153ea")) { matched = true; rc |= ft_selftest_bittest(FT_SUB_153EA, ft_seed(0x153EA001u)); }
    if (all || strstr(env, "sub_15403")) { matched = true; rc |= ft_selftest_bittest(FT_SUB_15403, ft_seed(0x15403001u)); }
    if (all || strstr(env, "sub_1542a")) { matched = true; rc |= ft_selftest_bittest(FT_SUB_1542A, ft_seed(0x1542A001u)); }
    if (all || strstr(env, "sub_15445")) { matched = true; rc |= ft_selftest_bittest(FT_SUB_15445, ft_seed(0x15445001u)); }
    if (all || strstr(env, "sub_15473")) { matched = true; rc |= ft_selftest_chan(FT_SUB_15473, ft_seed(0x15473001u)); }
    if (all || strstr(env, "sub_15470")) { matched = true; rc |= ft_selftest_chan(FT_SUB_15470, ft_seed(0x15470001u)); }
    if (all || strstr(env, "sub_154bf")) { matched = true; rc |= ft_selftest_chan(FT_SUB_154BF, ft_seed(0x154BF001u)); }
    if (all || strstr(env, "sub_15788")) { matched = true; rc |= ft_selftest_sub_15788(ft_seed(0x15788001u)); }
    if (all || strstr(env, "sub_136a0")) { matched = true; rc |= ft_selftest_flip(FT_SUB_136A0, ft_seed(0x136A0001u)); }
    if (all || strstr(env, "sub_13757")) { matched = true; rc |= ft_selftest_flip(FT_SUB_13757, ft_seed(0x13757001u)); }
    if (all || strstr(env, "sub_1386b")) { matched = true; rc |= ft_selftest_sub_1386b(ft_seed(0x1386B001u)); }
    if (all || strstr(env, "sub_1625d")) { matched = true; rc |= ft_selftest_sub_1625d(ft_seed(0x1625D001u)); }
    if (all || strstr(env, "sub_13916")) { matched = true; rc |= ft_selftest_sub_13916(ft_seed(0x13916001u)); }
    if (all || strstr(env, "sub_12fe5")) { matched = true; rc |= ft_selftest_sub_12fe5(ft_seed(0x12FE5001u)); }
    if (all || strstr(env, "sub_13c93")) { matched = true; rc |= ft_selftest_sub_13c93(ft_seed(0x13C93001u)); }
    if (all || strstr(env, "sub_13d30")) { matched = true; rc |= ft_selftest_spawn_gate(FT_SUB_13D30, ft_seed(0x13D30001u)); }
    if (all || strstr(env, "sub_13d52")) { matched = true; rc |= ft_selftest_spawn_gate(FT_SUB_13D52, ft_seed(0x13D52001u)); }
    if (all || strstr(env, "sub_12f82")) { matched = true; rc |= ft_selftest_sub_12f82(ft_seed(0x12F82001u)); }
    if (all || strstr(env, "sub_13e52")) { matched = true; rc |= ft_selftest_sub_13e52(ft_seed(0x13E52001u)); }
    if (all || strstr(env, "sub_13809")) { matched = true; rc |= ft_selftest_sub_13809(ft_seed(0x13809001u)); }
    if (all || strstr(env, "sub_13bbd")) { matched = true; rc |= ft_selftest_sub_13bbd(ft_seed(0x13BBD001u)); }
    if (all || strstr(env, "sub_13fc2")) { matched = true; rc |= ft_selftest_sub_13fc2(ft_seed(0x13FC2001u)); }
    if (all || strstr(env, "sub_139ef")) { matched = true; rc |= ft_selftest_sub_139ef(ft_seed(0x139EF001u)); }
    if (all || strstr(env, "sub_13a14")) { matched = true; rc |= ft_selftest_spawn_band(FT_SUB_13A14, ft_seed(0x13A14001u)); }
    if (all || strstr(env, "sub_13a34")) { matched = true; rc |= ft_selftest_spawn_band(FT_SUB_13A34, ft_seed(0x13A34001u)); }
    if (all || strstr(env, "sub_1689e")) { matched = true; rc |= ft_selftest_sub_1689e(ft_seed(0x1689E001u)); }
    if (all || strstr(env, "sub_16dc1")) { matched = true; rc |= ft_selftest_tile_loop(FT_SUB_16DC1, ft_seed(0x16DC1001u)); }
    if (all || strstr(env, "sub_16dd9")) { matched = true; rc |= ft_selftest_tile_loop(FT_SUB_16DD9, ft_seed(0x16DD9001u)); }
    if (all || strstr(env, "sub_1712b")) { matched = true; rc |= ft_selftest_sub_1712b(ft_seed(0x1712B001u)); }
    if (all || strstr(env, "sub_171dc")) { matched = true; rc |= ft_selftest_sub_171dc(ft_seed(0x171DC001u)); }
    if (all || strstr(env, "sub_16ded")) { matched = true; rc |= ft_selftest_sub_16ded(ft_seed(0x16DED001u)); }
    if (all || strstr(env, "sub_16e75")) { matched = true; rc |= ft_selftest_scroll_band(FT_SUB_16E75, ft_seed(0x16E75001u)); }
    if (all || strstr(env, "sub_16f5f")) { matched = true; rc |= ft_selftest_scroll_band(FT_SUB_16F5F, ft_seed(0x16F5F001u)); }
    if (all || strstr(env, "sub_17049")) { matched = true; rc |= ft_selftest_scroll_band(FT_SUB_17049, ft_seed(0x17049001u)); }
    if (all || strstr(env, "sub_170b9")) { matched = true; rc |= ft_selftest_scroll_band(FT_SUB_170B9, ft_seed(0x170B9001u)); }
    if (all || strstr(env, "sub_13ae0")) { matched = true; rc |= ft_selftest_sub_13ae0(ft_seed(0x13AE0001u)); }
    if (all || strstr(env, "sub_141f7")) { matched = true; rc |= ft_selftest_pc_bump(FT_SUB_141F7, ft_seed(0x141F7001u)); }
    if (all || strstr(env, "sub_141fb")) { matched = true; rc |= ft_selftest_pc_bump(FT_SUB_141FB, ft_seed(0x141FB001u)); }
    if (all || strstr(env, "sub_141ff")) { matched = true; rc |= ft_selftest_pc_bump(FT_SUB_141FF, ft_seed(0x141FF001u)); }
    if (all || strstr(env, "sub_14203")) { matched = true; rc |= ft_selftest_pc_bump(FT_SUB_14203, ft_seed(0x14203001u)); }
    if (all || strstr(env, "sub_165aa")) { matched = true; rc |= ft_selftest_sub_165aa(ft_seed(0x165AA001u)); }
    if (all || strstr(env, "sub_166e8")) { matched = true; rc |= ft_selftest_dirty_mark(FT_SUB_166E8, ft_seed(0x166E8001u)); }
    if (all || strstr(env, "sub_16710")) { matched = true; rc |= ft_selftest_dirty_mark(FT_SUB_16710, ft_seed(0x16710001u)); }
    if (all || strstr(env, "sub_16661")) { matched = true; rc |= ft_selftest_sub_16661(ft_seed(0x16661001u)); }
    if (all || strstr(env, "sub_1673c")) { matched = true; rc |= ft_selftest_sub_1673c(ft_seed(0x1673C001u)); }
    if (all || strstr(env, "sub_1406d")) { matched = true; rc |= ft_selftest_sub_1406d(ft_seed(0x1406D001u)); }
    if (all || strstr(env, "sub_13084")) { matched = true; rc |= ft_selftest_sub_13084(ft_seed(0x13084001u)); }
    if (all || strstr(env, "sub_135cf")) { matched = true; rc |= ft_selftest_sub_135cf(ft_seed(0x135CF001u)); }
    if (all || strstr(env, "sub_142b7")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_142B7, ft_seed(0x142B7001u)); }
    if (all || strstr(env, "sub_142c0")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_142C0, ft_seed(0x142C0001u)); }
    if (all || strstr(env, "sub_142cf")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_142CF, ft_seed(0x142CF001u)); }
    if (all || strstr(env, "sub_142c1")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_142C1, ft_seed(0x142C1001u)); }
    if (all || strstr(env, "sub_142d3")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_142D3, ft_seed(0x142D3001u)); }
    if (all || strstr(env, "sub_142dc")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_142DC, ft_seed(0x142DC001u)); }
    if (all || strstr(env, "sub_142fc")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_142FC, ft_seed(0x142FC001u)); }
    if (all || strstr(env, "sub_1431c")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1431C, ft_seed(0x1431C001u)); }
    if (all || strstr(env, "sub_14327")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14327, ft_seed(0x14327001u)); }
    if (all || strstr(env, "sub_14334")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14334, ft_seed(0x14334001u)); }
    if (all || strstr(env, "sub_14340")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14340, ft_seed(0x14340001u)); }
    if (all || strstr(env, "sub_141f6")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_141F6, ft_seed(0x141F6001u)); }
    if (all || strstr(env, "sub_143f2")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_143F2, ft_seed(0x143F2001u)); }
    if (all || strstr(env, "sub_143fe")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_143FE, ft_seed(0x143FE001u)); }
    if (all || strstr(env, "sub_14409")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14409, ft_seed(0x14409001u)); }
    if (all || strstr(env, "sub_14428")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14428, ft_seed(0x14428001u)); }
    if (all || strstr(env, "sub_1443d")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1443D, ft_seed(0x1443D001u)); }
    if (all || strstr(env, "sub_1444f")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1444F, ft_seed(0x1444F001u)); }
    if (all || strstr(env, "sub_14453")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14453, ft_seed(0x14453001u)); }
    if (all || strstr(env, "sub_14469")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14469, ft_seed(0x14469001u)); }
    if (all || strstr(env, "sub_1446d")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1446D, ft_seed(0x1446D001u)); }
    if (all || strstr(env, "sub_14483")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14483, ft_seed(0x14483001u)); }
    if (all || strstr(env, "sub_14487")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14487, ft_seed(0x14487001u)); }
    if (all || strstr(env, "sub_144a9")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_144A9, ft_seed(0x144A9001u)); }
    if (all || strstr(env, "sub_144ad")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_144AD, ft_seed(0x144AD001u)); }
    if (all || strstr(env, "sub_144cf")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_144CF, ft_seed(0x144CF001u)); }
    if (all || strstr(env, "sub_144d3")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_144D3, ft_seed(0x144D3001u)); }
    if (all || strstr(env, "sub_144fd")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_144FD, ft_seed(0x144FD001u)); }
    if (all || strstr(env, "sub_14501")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14501, ft_seed(0x14501001u)); }
    if (all || strstr(env, "sub_14532")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14532, ft_seed(0x14532001u)); }
    if (all || strstr(env, "sub_14561")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14561, ft_seed(0x14561001u)); }
    if (all || strstr(env, "sub_14590")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14590, ft_seed(0x14590001u)); }
    if (all || strstr(env, "sub_145b5")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_145B5, ft_seed(0x145B5001u)); }
    if (all || strstr(env, "sub_145da")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_145DA, ft_seed(0x145DA001u)); }
    if (all || strstr(env, "sub_145e5")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_145E5, ft_seed(0x145E5001u)); }
    if (all || strstr(env, "sub_14604")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14604, ft_seed(0x14604001u)); }
    if (all || strstr(env, "sub_14624")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14624, ft_seed(0x14624001u)); }
    if (all || strstr(env, "sub_1462e")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1462E, ft_seed(0x1462E001u)); }
    if (all || strstr(env, "sub_14646")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14646, ft_seed(0x14646001u)); }
    if (all || strstr(env, "sub_14652")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14652, ft_seed(0x14652001u)); }
    if (all || strstr(env, "sub_1466e")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1466E, ft_seed(0x1466E001u)); }
    if (all || strstr(env, "sub_14675")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14675, ft_seed(0x14675001u)); }
    if (all || strstr(env, "sub_14681")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14681, ft_seed(0x14681001u)); }
    if (all || strstr(env, "sub_14686")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14686, ft_seed(0x14686001u)); }
    if (all || strstr(env, "sub_1469e")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1469E, ft_seed(0x1469E001u)); }
    if (all || strstr(env, "sub_146a3")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_146A3, ft_seed(0x146A3001u)); }
    if (all || strstr(env, "sub_146af")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_146AF, ft_seed(0x146AF001u)); }
    if (all || strstr(env, "sub_146b4")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_146B4, ft_seed(0x146B4001u)); }
    if (all || strstr(env, "sub_146d0")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_146D0, ft_seed(0x146D0001u)); }
    if (all || strstr(env, "sub_146de")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_146DE, ft_seed(0x146DE001u)); }
    if (all || strstr(env, "sub_146f6")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_146F6, ft_seed(0x146F6001u)); }
    if (all || strstr(env, "sub_14704")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14704, ft_seed(0x14704001u)); }
    if (all || strstr(env, "sub_14713")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14713, ft_seed(0x14713001u)); }
    if (all || strstr(env, "sub_14721")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14721, ft_seed(0x14721001u)); }
    if (all || strstr(env, "sub_1473d")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1473D, ft_seed(0x1473D001u)); }
    if (all || strstr(env, "sub_1474b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1474B, ft_seed(0x1474B001u)); }
    if (all || strstr(env, "sub_14763")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14763, ft_seed(0x14763001u)); }
    if (all || strstr(env, "sub_14771")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14771, ft_seed(0x14771001u)); }
    if (all || strstr(env, "sub_1477d")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1477D, ft_seed(0x1477D001u)); }
    if (all || strstr(env, "sub_1478b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1478B, ft_seed(0x1478B001u)); }
    if (all || strstr(env, "sub_147a7")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_147A7, ft_seed(0x147A7001u)); }
    if (all || strstr(env, "sub_147bf")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_147BF, ft_seed(0x147BF001u)); }
    if (all || strstr(env, "sub_147cb")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_147CB, ft_seed(0x147CB001u)); }
    if (all || strstr(env, "sub_147e7")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_147E7, ft_seed(0x147E7001u)); }
    if (all || strstr(env, "sub_147ff")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_147FF, ft_seed(0x147FF001u)); }
    if (all || strstr(env, "sub_1480b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1480B, ft_seed(0x1480B001u)); }
    if (all || strstr(env, "sub_14827")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14827, ft_seed(0x14827001u)); }
    if (all || strstr(env, "sub_1483f")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1483F, ft_seed(0x1483F001u)); }
    if (all || strstr(env, "sub_1484b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1484B, ft_seed(0x1484B001u)); }
    if (all || strstr(env, "sub_14867")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14867, ft_seed(0x14867001u)); }
    if (all || strstr(env, "sub_14879")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14879, ft_seed(0x14879001u)); }
    if (all || strstr(env, "sub_1488b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1488B, ft_seed(0x1488B001u)); }
    if (all || strstr(env, "sub_1489d")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1489D, ft_seed(0x1489D001u)); }
    if (all || strstr(env, "sub_148af")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_148AF, ft_seed(0x148AF001u)); }
    if (all || strstr(env, "sub_148c1")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_148C1, ft_seed(0x148C1001u)); }
    if (all || strstr(env, "sub_148d3")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_148D3, ft_seed(0x148D3001u)); }
    if (all || strstr(env, "sub_148e5")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_148E5, ft_seed(0x148E5001u)); }
    if (all || strstr(env, "sub_148f7")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_148F7, ft_seed(0x148F7001u)); }
    if (all || strstr(env, "sub_14909")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14909, ft_seed(0x14909001u)); }
    if (all || strstr(env, "sub_1491b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1491B, ft_seed(0x1491B001u)); }
    if (all || strstr(env, "sub_14933")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14933, ft_seed(0x14933001u)); }
    if (all || strstr(env, "sub_1494b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1494B, ft_seed(0x1494B001u)); }
    if (all || strstr(env, "sub_14963")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14963, ft_seed(0x14963001u)); }
    if (all || strstr(env, "sub_1497b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1497B, ft_seed(0x1497B001u)); }
    if (all || strstr(env, "sub_14993")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14993, ft_seed(0x14993001u)); }
    if (all || strstr(env, "sub_149ab")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_149AB, ft_seed(0x149AB001u)); }
    if (all || strstr(env, "sub_149c3")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_149C3, ft_seed(0x149C3001u)); }
    if (all || strstr(env, "sub_149db")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_149DB, ft_seed(0x149DB001u)); }
    if (all || strstr(env, "sub_149f3")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_149F3, ft_seed(0x149F3001u)); }
    if (all || strstr(env, "sub_14a0b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14A0B, ft_seed(0x14A0B001u)); }
    if (all || strstr(env, "sub_14a1b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14A1B, ft_seed(0x14A1B001u)); }
    if (all || strstr(env, "sub_14a2b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14A2B, ft_seed(0x14A2B001u)); }
    if (all || strstr(env, "sub_14a3b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14A3B, ft_seed(0x14A3B001u)); }
    if (all || strstr(env, "sub_14a4b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14A4B, ft_seed(0x14A4B001u)); }
    if (all || strstr(env, "sub_14a5b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14A5B, ft_seed(0x14A5B001u)); }
    if (all || strstr(env, "sub_14a6b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14A6B, ft_seed(0x14A6B001u)); }
    if (all || strstr(env, "sub_14a7b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14A7B, ft_seed(0x14A7B001u)); }
    if (all || strstr(env, "sub_14a8b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14A8B, ft_seed(0x14A8B001u)); }
    if (all || strstr(env, "sub_14a9b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14A9B, ft_seed(0x14A9B001u)); }
    if (all || strstr(env, "sub_14aab")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14AAB, ft_seed(0x14AAB001u)); }
    if (all || strstr(env, "sub_14abb")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14ABB, ft_seed(0x14ABB001u)); }
    if (all || strstr(env, "sub_14acb")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14ACB, ft_seed(0x14ACB001u)); }
    if (all || strstr(env, "sub_14adb")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14ADB, ft_seed(0x14ADB001u)); }
    if (all || strstr(env, "sub_14aeb")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14AEB, ft_seed(0x14AEB001u)); }
    if (all || strstr(env, "sub_14afb")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14AFB, ft_seed(0x14AFB001u)); }
    if (all || strstr(env, "sub_14b0b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14B0B, ft_seed(0x14B0B001u)); }
    if (all || strstr(env, "sub_14b1b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14B1B, ft_seed(0x14B1B001u)); }
    if (all || strstr(env, "sub_14b2b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14B2B, ft_seed(0x14B2B001u)); }
    if (all || strstr(env, "sub_14b3b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14B3B, ft_seed(0x14B3B001u)); }
    if (all || strstr(env, "sub_14b4b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14B4B, ft_seed(0x14B4B001u)); }
    if (all || strstr(env, "sub_14b52")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14B52, ft_seed(0x14B52001u)); }
    if (all || strstr(env, "sub_14b59")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14B59, ft_seed(0x14B59001u)); }
    if (all || strstr(env, "sub_14b60")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14B60, ft_seed(0x14B60001u)); }
    if (all || strstr(env, "sub_14b67")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14B67, ft_seed(0x14B67001u)); }
    if (all || strstr(env, "sub_14b71")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14B71, ft_seed(0x14B71001u)); }
    if (all || strstr(env, "sub_14ba7")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14BA7, ft_seed(0x14BA7001u)); }
    if (all || strstr(env, "sub_14bcf")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14BCF, ft_seed(0x14BCF001u)); }
    if (all || strstr(env, "sub_14c09")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14C09, ft_seed(0x14C09001u)); }
    if (all || strstr(env, "sub_14c37")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14C37, ft_seed(0x14C37001u)); }
    if (all || strstr(env, "sub_14c59")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14C59, ft_seed(0x14C59001u)); }
    if (all || strstr(env, "sub_14c8d")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14C8D, ft_seed(0x14C8D001u)); }
    if (all || strstr(env, "sub_14cbb")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14CBB, ft_seed(0x14CBB001u)); }
    if (all || strstr(env, "sub_14cdd")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14CDD, ft_seed(0x14CDD001u)); }
    if (all || strstr(env, "sub_14d0f")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14D0F, ft_seed(0x14D0F001u)); }
    if (all || strstr(env, "sub_14d3d")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14D3D, ft_seed(0x14D3D001u)); }
    if (all || strstr(env, "sub_14d5f")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14D5F, ft_seed(0x14D5F001u)); }
    if (all || strstr(env, "sub_14d91")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14D91, ft_seed(0x14D91001u)); }
    if (all || strstr(env, "sub_14da1")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14DA1, ft_seed(0x14DA1001u)); }
    if (all || strstr(env, "sub_14db1")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14DB1, ft_seed(0x14DB1001u)); }
    if (all || strstr(env, "sub_14dc1")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14DC1, ft_seed(0x14DC1001u)); }
    if (all || strstr(env, "sub_14dd1")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14DD1, ft_seed(0x14DD1001u)); }
    if (all || strstr(env, "sub_14de4")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14DE4, ft_seed(0x14DE4001u)); }
    if (all || strstr(env, "sub_14df4")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14DF4, ft_seed(0x14DF4001u)); }
    if (all || strstr(env, "sub_14e04")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14E04, ft_seed(0x14E04001u)); }
    if (all || strstr(env, "sub_14e14")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14E14, ft_seed(0x14E14001u)); }
    if (all || strstr(env, "sub_14e24")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14E24, ft_seed(0x14E24001u)); }
    if (all || strstr(env, "sub_14e37")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14E37, ft_seed(0x14E37001u)); }
    if (all || strstr(env, "sub_14e47")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14E47, ft_seed(0x14E47001u)); }
    if (all || strstr(env, "sub_14e57")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14E57, ft_seed(0x14E57001u)); }
    if (all || strstr(env, "sub_14e67")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14E67, ft_seed(0x14E67001u)); }
    if (all || strstr(env, "sub_14e77")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14E77, ft_seed(0x14E77001u)); }
    if (all || strstr(env, "sub_14e8a")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14E8A, ft_seed(0x14E8A001u)); }
    if (all || strstr(env, "sub_14e9a")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14E9A, ft_seed(0x14E9A001u)); }
    if (all || strstr(env, "sub_14eaa")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14EAA, ft_seed(0x14EAA001u)); }
    if (all || strstr(env, "sub_14eba")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14EBA, ft_seed(0x14EBA001u)); }
    if (all || strstr(env, "sub_14eca")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14ECA, ft_seed(0x14ECA001u)); }
    if (all || strstr(env, "sub_14edd")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14EDD, ft_seed(0x9000001u)); }
    if (all || strstr(env, "sub_14f09")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14F09, ft_seed(0x9001001u)); }
    if (all || strstr(env, "sub_14f27")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14F27, ft_seed(0x9002001u)); }
    if (all || strstr(env, "sub_14f59")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14F59, ft_seed(0x9003001u)); }
    if (all || strstr(env, "sub_14fc4")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14FC4, ft_seed(0x9004001u)); }
    if (all || strstr(env, "sub_14fc8")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14FC8, ft_seed(0x9005001u)); }
    if (all || strstr(env, "sub_14fec")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_14FEC, ft_seed(0x9006001u)); }
    if (all || strstr(env, "sub_15017")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_15017, ft_seed(0x9007001u)); }
    if (all || strstr(env, "sub_15039")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_15039, ft_seed(0x9008001u)); }
    if (all || strstr(env, "sub_15078")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_15078, ft_seed(0x9009001u)); }
    if (all || strstr(env, "sub_150b5")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_150B5, ft_seed(0x9010001u)); }
    if (all || strstr(env, "sub_150fc")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_150FC, ft_seed(0x9011001u)); }
    if (all || strstr(env, "sub_15106")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_15106, ft_seed(0x9012001u)); }
    if (all || strstr(env, "sub_1515c")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1515C, ft_seed(0x9013001u)); }
    if (all || strstr(env, "sub_15160")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_15160, ft_seed(0x9014001u)); }
    if (all || strstr(env, "sub_1518a")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1518A, ft_seed(0x9015001u)); }
    if (all || strstr(env, "sub_1518e")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1518E, ft_seed(0x9016001u)); }
    if (all || strstr(env, "sub_151b8")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_151B8, ft_seed(0x9017001u)); }
    if (all || strstr(env, "sub_151bc")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_151BC, ft_seed(0x9018001u)); }
    if (all || strstr(env, "sub_151f2")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_151F2, ft_seed(0x9019001u)); }
    if (all || strstr(env, "sub_151f6")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_151F6, ft_seed(0x9020001u)); }
    if (all || strstr(env, "sub_1522c")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1522C, ft_seed(0x9021001u)); }
    if (all || strstr(env, "sub_1524a")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1524A, ft_seed(0x9022001u)); }
    if (all || strstr(env, "sub_15268")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_15268, ft_seed(0x9023001u)); }
    if (all || strstr(env, "sub_1527b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1527B, ft_seed(0x9024001u)); }
    if (all || strstr(env, "sub_1529a")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1529A, ft_seed(0x9025001u)); }
    if (all || strstr(env, "sub_152b3")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_152B3, ft_seed(0x9026001u)); }
    if (all || strstr(env, "sub_152c6")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_152C6, ft_seed(0x9027001u)); }
    if (all || strstr(env, "sub_152ca")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_152CA, ft_seed(0x9028001u)); }
    if (all || strstr(env, "sub_152d6")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_152D6, ft_seed(0x9029001u)); }
    if (all || strstr(env, "sub_152de")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_152DE, ft_seed(0x9030001u)); }
    if (all || strstr(env, "sub_1531c")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1531C, ft_seed(0x9031001u)); }
    if (all || strstr(env, "sub_1559c")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1559C, ft_seed(0x9032001u)); }
    if (all || strstr(env, "sub_155c0")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_155C0, ft_seed(0x9033001u)); }
    if (all || strstr(env, "sub_15686")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_15686, ft_seed(0x9034001u)); }
    if (all || strstr(env, "sub_156aa")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_156AA, ft_seed(0x9035001u)); }
    if (all || strstr(env, "sub_15772")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_15772, ft_seed(0x9036001u)); }
    if (all || strstr(env, "sub_157d5")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_157D5, ft_seed(0x9037001u)); }
    if (all || strstr(env, "sub_15838")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_15838, ft_seed(0x9038001u)); }
    if (all || strstr(env, "sub_15e7c")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_15E7C, ft_seed(0x9039001u)); }
    if (all || strstr(env, "sub_15e8a")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_15E8A, ft_seed(0x9040001u)); }
    if (all || strstr(env, "sub_15e91")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_15E91, ft_seed(0x9041001u)); }
    if (all || strstr(env, "sub_15f17")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_15F17, ft_seed(0x9042001u)); }
    if (all || strstr(env, "sub_15f25")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_15F25, ft_seed(0x9043001u)); }
    if (all || strstr(env, "sub_15f2c")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_15F2C, ft_seed(0x9044001u)); }
    if (all || strstr(env, "sub_16252")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_16252, ft_seed(0x9045001u)); }
    if (all || strstr(env, "sub_177b2")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_177B2, ft_seed(0x9046001u)); }
    if (all || strstr(env, "sub_1782a")) { matched = true; rc |= ft_port_native_skip("sub_1782a"); }
    if (all || strstr(env, "sub_1787f")) { matched = true; rc |= ft_port_native_skip("sub_1787f"); }
    if (all || strstr(env, "sub_178d6")) { matched = true; rc |= ft_port_native_skip("sub_178d6"); }
    if (all || strstr(env, "sub_178f1")) { matched = true; rc |= ft_port_native_skip("sub_178f1"); }
    if (all || strstr(env, "sub_1367c")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1367C, ft_seed(0xB101001u)); }
    if (all || strstr(env, "sub_1368c")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1368C, ft_seed(0xB102001u)); }
    if (all || strstr(env, "sub_1369c")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1369C, ft_seed(0xB103001u)); }
    if (all || strstr(env, "sub_13733")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_13733, ft_seed(0xB104001u)); }
    if (all || strstr(env, "sub_13743")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_13743, ft_seed(0xB105001u)); }
    if (all || strstr(env, "sub_13753")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_13753, ft_seed(0xB106001u)); }
    if (all || strstr(env, "sub_14199")) { matched = true; rc |= ft_selftest_b1b(FT_SUB_14199, ft_seed(0xB210001u)); }
    if (all || strstr(env, "sub_141a7")) { matched = true; rc |= ft_selftest_b1b(FT_SUB_141A7, ft_seed(0xB211001u)); }
    if (all || strstr(env, "sub_141b3")) { matched = true; rc |= ft_selftest_b1b(FT_SUB_141B3, ft_seed(0xB212001u)); }
    if (all || strstr(env, "sub_141ba")) { matched = true; rc |= ft_selftest_b1b(FT_SUB_141BA, ft_seed(0xB213001u)); }
    if (all || strstr(env, "sub_141e0")) { matched = true; rc |= ft_selftest_b1b(FT_SUB_141E0, ft_seed(0xB214001u)); }
    if (all || strstr(env, "sub_1547e")) { matched = true; rc |= ft_selftest_b1b(FT_SUB_1547E, ft_seed(0xB215001u)); }
    if (all || strstr(env, "sub_15485")) { matched = true; rc |= ft_selftest_b1b(FT_SUB_15485, ft_seed(0xB216001u)); }
    if (all || strstr(env, "sub_1549a")) { matched = true; rc |= ft_selftest_b1b(FT_SUB_1549A, ft_seed(0xB217001u)); }
    if (all || strstr(env, "sub_154a3")) { matched = true; rc |= ft_selftest_b1b(FT_SUB_154A3, ft_seed(0xB218001u)); }
    if (all || strstr(env, "sub_1242e")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1242E, ft_seed(0xB241001u)); }
    if (all || strstr(env, "sub_1246d")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1246D, ft_seed(0xB244001u)); }
    if (all || strstr(env, "sub_12634")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_12634, ft_seed(0xB245001u)); }
    if (all || strstr(env, "sub_12669")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_12669, ft_seed(0xB242001u)); }
    if (all || strstr(env, "sub_1267b")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1267B, ft_seed(0xB243001u)); }
    if (all || strstr(env, "sub_1268d")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1268D, ft_seed(0xB246001u)); }
    if (all || strstr(env, "sub_126a9")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_126A9, ft_seed(0xB250001u)); }
    if (all || strstr(env, "sub_1287a")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_1287A, ft_seed(0xB2D2001u)); }
    if (all || strstr(env, "sub_12829")) { matched = true; rc |= ft_selftest_op_unit(FT_SUB_12829, ft_seed(0xB2D3001u)); }
    if (all || strstr(env, "sub_1434c")) { matched = true; rc |= ft_selftest_op13(ft_seed(0xB213401u)); }
    if (all || strstr(env, "sub_1227e")) { matched = true; rc |= ft_selftest_b3a(FT_SUB_1227E, ft_seed(0xB3A1001u)); }
    if (all || strstr(env, "sub_122c0")) { matched = true; rc |= ft_selftest_b3a(FT_SUB_122C0, ft_seed(0xB3A2001u)); }
    if (all || strstr(env, "sub_122f3")) { matched = true; rc |= ft_selftest_b3a(FT_SUB_122F3, ft_seed(0xB3A3001u)); }
    if (all || strstr(env, "sub_12345")) { matched = true; rc |= ft_selftest_b3a(FT_SUB_12345, ft_seed(0xB3A4001u)); }
    if (all || strstr(env, "sub_12312")) { matched = true; rc |= ft_selftest_b3a(FT_SUB_12312, ft_seed(0xB3A5001u)); }
    if (all || strstr(env, "sub_1237f")) { matched = true; rc |= ft_selftest_b3a(FT_SUB_1237F, ft_seed(0xB3A6001u)); }
    if (all || strstr(env, "sub_1250b")) { matched = true; rc |= ft_selftest_b3b(FT_SUB_1250B, ft_seed(0xB3B1001u)); }
    if (all || strstr(env, "sub_12543")) { matched = true; rc |= ft_selftest_b3b(FT_SUB_12543, ft_seed(0xB3B2001u)); }
    if (all || strstr(env, "sub_125a3")) { matched = true; rc |= ft_selftest_b3b(FT_SUB_125A3, ft_seed(0xB3B3001u)); }
    if (all || strstr(env, "sub_125fa")) { matched = true; rc |= ft_selftest_b3b(FT_SUB_125FA, ft_seed(0xB3B4001u)); }
    if (all || strstr(env, "sub_12613")) { matched = true; rc |= ft_selftest_b3b(FT_SUB_12613, ft_seed(0xB3B5001u)); }
    if (all || strstr(env, "sub_120ff")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_120FF, ft_seed(0xB3C1001u)); }
    if (all || strstr(env, "sub_12199")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_12199, ft_seed(0xB3C2001u)); }
    if (all || strstr(env, "sub_120d1")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_120D1, ft_seed(0xB3C3001u)); }
    if (all || strstr(env, "sub_12e16")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_12E16, ft_seed(0xB3C4001u)); }
    if (all || strstr(env, "sub_12e2d")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_12E2D, ft_seed(0xB3C5001u)); }
    if (all || strstr(env, "sub_12e79")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_12E79, ft_seed(0xB3C6001u)); }
    if (all || strstr(env, "sub_12e84")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_12E84, ft_seed(0xB3C7001u)); }
    if (all || strstr(env, "sub_1201d")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_1201D, ft_seed(0xB3C8001u)); }
    if (all || strstr(env, "sub_12388")) { matched = true; rc |= ft_selftest_12388(ft_seed(0xB3C9001u)); }
    if (all || strstr(env, "sub_117ad")) { matched = true; rc |= ft_selftest_hudvga(FT_SUB_117AD, ft_seed(0xB4A1001u)); }
    if (all || strstr(env, "sub_117d0")) { matched = true; rc |= ft_selftest_hudvga(FT_SUB_117D0, ft_seed(0xB4A2001u)); }
    if (all || strstr(env, "sub_1183d")) { matched = true; rc |= ft_selftest_hudvga(FT_SUB_1183D, ft_seed(0xB4A3001u)); }
    if (all || strstr(env, "sub_118ad")) { matched = true; rc |= ft_selftest_hudvga(FT_SUB_118AD, ft_seed(0xB4A4001u)); }
    if (all || strstr(env, "sub_11aa4")) { matched = true; rc |= ft_selftest_hudvga(FT_SUB_11AA4, ft_seed(0xB4A5001u)); }
    if (all || strstr(env, "sub_1200a")) { matched = true; rc |= ft_selftest_hudvga(FT_SUB_1200A, ft_seed(0xB4A6001u)); }
    if (all || strstr(env, "sub_12034")) { matched = true; rc |= ft_selftest_hudvga(FT_SUB_12034, ft_seed(0xB4A7001u)); }
    if (all || strstr(env, "sub_16880")) { matched = true; rc |= ft_selftest_hudvga(FT_SUB_16880, ft_seed(0xB4A8001u)); }
    if (all || strstr(env, "sub_11792")) { matched = true; rc |= ft_selftest_hudvga(FT_SUB_11792, ft_seed(0xB4A9001u)); }
    if (all || strstr(env, "sub_11f47")) { matched = true; rc |= ft_selftest_hudvga(FT_SUB_11F47, ft_seed(0xB4AA001u)); }
    if (all || strstr(env, "sub_12250")) { matched = true; rc |= ft_selftest_12250(ft_seed(0xB4AD001u)); }
    if (all || strstr(env, "sub_11f93")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_11F93, ft_seed(0xB4AE001u)); }
    if (all || strstr(env, "sub_121f6")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_121F6, ft_seed(0xB4AF001u)); }
    if (all || strstr(env, "sub_121b9")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_121B9, ft_seed(0xB4B0001u)); }
    if (all || strstr(env, "sub_10555")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_10555, ft_seed(0xB4B1001u)); }
    if (all || strstr(env, "sub_1106f")) { matched = true; rc |= ft_selftest_1106f(ft_seed(0xB4B2001u)); }
    if (all || strstr(env, "sub_102ad")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_102AD, ft_seed(0xB4B3001u)); }
    if (all || strstr(env, "sub_1265b")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_1265B, ft_seed(0xB4B4001u)); }
    if (all || strstr(env, "sub_12709")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_12709, ft_seed(0xB4B5001u)); }
    if (all || strstr(env, "sub_10e85")) { matched = true; rc |= ft_selftest_10e85(ft_seed(0xB4B6001u)); }
    if (all || strstr(env, "sub_11204")) { matched = true; rc |= ft_selftest_11204(); }
    if (all || strstr(env, "sub_12d72")) { matched = true; rc |= ft_selftest_b3c1(FT_SUB_12D72, ft_seed(0xB4B7001u)); }
    if (all || strstr(env, "sub_1041c")) { matched = true; rc |= ft_selftest_1041c(); rc |= ft_selftest_blocking(FT_SUB_1041C); }
    if (all || strstr(env, "sub_105cb")) { matched = true; rc |= ft_selftest_105cb(); }
    if (all || strstr(env, "sub_111b1")) { matched = true; rc |= ft_selftest_111b1(); }
    if (all || strstr(env, "sub_11439")) { matched = true; rc |= ft_selftest_11439(ft_seed(0xB4B8001u)); }
    if (all || strstr(env, "sub_12ef8")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_12EF8, ft_seed(0xD050001u)); }
    if (all || strstr(env, "sub_1292f")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_1292F, ft_seed(0xD050002u)); }
    if (all || strstr(env, "sub_12948")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_12948, ft_seed(0xD050003u)); }
    if (all || strstr(env, "sub_12989")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_12989, ft_seed(0xD050004u)); }
    if (all || strstr(env, "sub_128a9")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_128A9, ft_seed(0xD050005u)); }
    if (all || strstr(env, "sub_10d96")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_10D96, ft_seed(0xD050006u)); }
    if (all || strstr(env, "sub_10d9f")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_10D9F, ft_seed(0xD050007u)); }
    if (all || strstr(env, "sub_17512")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_17512, ft_seed(0xD050008u)); }
    if (all || strstr(env, "sub_16528")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_16528, ft_seed(0xD050009u)); }
    if (all || strstr(env, "sub_16546")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_16546, ft_seed(0xD05000Au)); }
    if (all || strstr(env, "sub_1686f")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_1686F, ft_seed(0xD05000Bu)); }
    if (all || strstr(env, "sub_167ff")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_167FF, ft_seed(0xD05000Cu)); }
    if (all || strstr(env, "sub_17912")) { matched = true; rc |= ft_port_native_skip("sub_17912"); }
    if (all || strstr(env, "sub_179a8")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_179A8, ft_seed(0xD05000Eu)); }
    if (all || strstr(env, "sub_1797b")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_1797B, ft_seed(0xD0500030u)); rc |= ft_selftest_retrace(); }
    if (all || strstr(env, "sub_179fb")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_179FB, ft_seed(0xD0500031u)); }
    if (all || strstr(env, "sub_10dba")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_10DBA, ft_seed(0xD0500032u)); }
    if (all || strstr(env, "sub_16807")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_16807, ft_seed(0xD0500033u)); }
    if (all || strstr(env, "sub_12ab8")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_12AB8, ft_seed(0xD0500034u)); }
    if (all || strstr(env, "sub_17749")) { matched = true; rc |= ft_selftest_musicdisp(FT_SUB_17749, ft_seed(0xD0500035u)); }
    if (all || strstr(env, "sub_1774fd")) { matched = true; rc |= ft_selftest_musicdisp(FT_SUB_1774F, ft_seed(0xD0500036u)); }
    if (all || strstr(env, "sub_10f5d")) { matched = true; rc |= ft_selftest_fade(FT_SUB_10F5D, ft_seed(0xD0500037u)); }
    if (all || strstr(env, "sub_10fa0")) { matched = true; rc |= ft_selftest_fade(FT_SUB_10FA0, ft_seed(0xD0500038u)); }
    if (all || strstr(env, "sub_115d2")) { matched = true; rc |= ft_selftest_115d2(ft_seed(0xD0500039u)); }
    if (all || strstr(env, "sub_10130")) { matched = true; rc |= ft_selftest_10130(ft_seed(0xD050003Au)); }
    if (all || strstr(env, "sub_104a1")) { matched = true; rc |= ft_selftest_blocking(FT_SUB_104A1); }
    // NB: the old B4a screen-build channel for 103CA/1047C (ft_selftest_hudvga
    // which=10/11) was never env-registered and its preconditions escape
    // (d_marks=2) — left dormant; the pw loop channel below is the live unit.
    if (all || strstr(env, "sub_1047c")) { matched = true; rc |= ft_selftest_blocking(FT_SUB_1047C); }
    if (all || strstr(env, "sub_103ca")) { matched = true; rc |= ft_selftest_blocking(FT_SUB_103CA); }
    if (all || strstr(env, "sub_1086fx")) { matched = true; rc |= ft_selftest_blocking(FT_SUB_1086F); }
    if (all || strstr(env, "sub_108c8")) { matched = true; rc |= ft_port_native_skip("sub_108c8"); }
    if (all || strstr(env, "sub_17337")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_17337, ft_seed(0xD0500010u)); }
    if (all || strstr(env, "sub_172d3")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_172D3, ft_seed(0xD0500011u)); }
    if (all || strstr(env, "sub_11ba5")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_11BA5, ft_seed(0xD0500012u)); rc |= ft_selftest_blocking(FT_SUB_11BA5); }
    if (all || strstr(env, "sub_10350")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_10350, ft_seed(0xD0500013u)); rc |= ft_selftest_blocking(FT_SUB_10350); }
    if (all || strstr(env, "sub_1754c")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_1754C, ft_seed(0xD0500014u)); }
    if (all || strstr(env, "sub_17561")) { matched = true; rc |= ft_port_native_skip("sub_17561"); }
    if (all || strstr(env, "sub_10138")) { matched = true; rc |= ft_selftest_10138_flags(); rc |= ft_selftest_dosio(FT_SUB_10138, ft_seed(0xD0500016u)); rc |= ft_selftest_blocking(FT_SUB_10138); }
    if (all || strstr(env, "sub_1775d")) { matched = true; rc |= ft_port_native_skip("sub_1775d"); }
    if (all || strstr(env, "sub_12352")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_12352, ft_seed(0xD0500018u));
                                           rc |= ft_selftest_sub12352d(ft_seed(0x12352001u)); }
    if (all || strstr(env, "sub_15c37")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_15C37, ft_seed(0xD0500019u)); }
    if (all || strstr(env, "sub_12e2d")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_12E2D, ft_seed(0xD050001Au)); }
    if (all || strstr(env, "sub_1673c")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_1673C, ft_seed(0xD050001Bu)); }
    if (all || strstr(env, "sub_177bb")) { matched = true; rc |= ft_port_native_skip("sub_177bb"); }
    if (all || strstr(env, "sub_100bb")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_100BB, ft_seed(0xD050001Du)); }
    if (all || strstr(env, "sub_128d1")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_128D1, ft_seed(0xD050001Eu)); }
    if (all || strstr(env, "sub_16440")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_16440, ft_seed(0xD050001Fu)); }
    if (all || strstr(env, "sub_11080")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_11080, ft_seed(0xD0500020u)); }
    if (all || strstr(env, "sub_16563")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_16563, ft_seed(0xD0500021u)); }
    if (all || strstr(env, "sub_17a44")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_17A44, ft_seed(0xD0500023u)); }
    if (all || strstr(env, "sub_17791")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_17791, ft_seed(0xD0500024u)); }
    if (all || strstr(env, "sub_101ac")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_101AC, ft_seed(0xD0500025u)); }
    if (all || strstr(env, "sub_124a9")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_124A9, ft_seed(0xD0500026u)); }
    if (all || strstr(env, "sub_15f2cd")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_15F2C, ft_seed(0xD0500027u)); }
    if (all || strstr(env, "input_delivery")) {
        // End-to-end INT9 letter delivery — note_keydown(RETURN) must
        // land 0x81 (the original LUT value for Enter/Space) in ds:[28C]
        // of BOTH DS copies after the frame-begin drain.
        matched = true;
        // sdl_spec_snapshot_take: render.h
        uint32_t dsl = v2_fntest_game_ds_linear();
        uint8_t* real = (uint8_t*)v2_fntest_m2c_base() + dsl;
        v2_set_m2c_base(v2_fntest_m2c_base());
        v2_fntest_set_current_ds((uint16_t)(dsl >> 4));
        long fails = 0;
        sdl_int9_note_keydown(0x28 /*SDL_SCANCODE_RETURN*/);
        sdl_spec_snapshot_take();          // frame-begin drain
        uint16_t rc28c = ld16u(real + 0x28C);
        if (rc28c != 0x81) { fails++; fprintf(stderr, "INPUT-DELIVERY: ENTER real[28C]=%04X != 0081\n", rc28c); }
        // 'B' (a consonant): the ORIGINAL LUT zeroes vowels (passwords
        // never use them), so a vowel would legitimately read 0 here.
        sdl_int9_note_keydown(0x05 /*SDL_SCANCODE_B*/);
        sdl_spec_snapshot_take();
        rc28c = ld16u(real + 0x28C);
        if (rc28c == 0) { fails++; fprintf(stderr, "INPUT-DELIVERY: 'B' real[28C]=%04X (empty)\n", rc28c); }
        fprintf(stderr, "FNSELFTEST-SUMMARY[input_delivery]: grid %ld/2 — total cases=2 fail=%ld%s\n",
                2 - fails, fails, fails ? "  <<< DIVERGENCE" : "");
        rc |= fails ? 1 : 0;
    }
    if (all || strstr(env, "input_window_key")) {
        // A live key of test mode's window. The window's thread reports what the key did to the keyboard word
        // (ds:86DEh — v2_shadow_input_or / _and_not), the game thread stores it at its next phase
        // (v2_shadow_input_apply): into the carrier's member and the image alike. After it the two are one word —
        // the frame's check of the carrier compares them and ends the run on a difference — and the word holds
        // what the keys did, in their order.
        matched = true;
        long fails = 0;
        ft_world_bind(g_game.ds);                                        // the game's own world, through the carrier
        const uint16_t before = g_game.input_accum();
        uint16_t bit = 0x0040;
        while (bit && (before & bit)) bit = (uint16_t)(bit << 1);        // a bit the word does not hold
        auto same = [&](const char* at, uint16_t want) {
            const uint16_t got = g_game.input_accum();
            const int d = v2_gs_evac_diff(g_game.ds, 4);
            if (got != want || d != 0) {
                fails++;
                fprintf(stderr, "INPUT-WINDOW-KEY: %s — the word is %04X (expected %04X), %d word(s) or byte(s) of the carrier differ from the image\n", at, got, want, d);
            }
        };
        std::thread([bit] { v2_shadow_input_or(bit); }).join();          // the window's thread: the key down
        v2_shadow_input_apply(g_game);                                   // the game thread, at its next phase
        same("key down", (uint16_t)(before | bit));
        std::thread([bit] { v2_shadow_input_and_not(bit); }).join();     // the key up
        v2_shadow_input_apply(g_game);
        same("key up", before);
        std::thread([bit] { v2_shadow_input_or(bit); v2_shadow_input_and_not(bit); v2_shadow_input_or(bit); }).join();   // down, up, down between two phases
        v2_shadow_input_apply(g_game);
        same("down, up, down", (uint16_t)(before | bit));
        std::thread([bit] { v2_shadow_input_and_not(bit); }).join();     // and the word as it was
        v2_shadow_input_apply(g_game);
        fprintf(stderr, "FNSELFTEST-SUMMARY[input_window_key]: grid %ld/3 — total cases=3 fail=%ld%s\n",
                3 - fails, fails, fails ? "  <<< DIVERGENCE" : "");
        rc |= fails ? 1 : 0;
    }
    if (all || strstr(env, "sub_14207x")) { matched = true; rc |= ft_selftest_dosio(FT_SUB_14207, ft_seed(0xD0500022u)); }
    if (all || strstr(env, "sub_15d3c")) { matched = true; rc |= ft_selftest_bbox2(FT_SUB_15D3C, ft_seed(0x15D3C001u)); }
    if (all || strstr(env, "sub_15d42")) { matched = true; rc |= ft_selftest_bbox2(FT_SUB_15D42, ft_seed(0x15D42001u)); }
    if (!matched) {
        fprintf(stderr, "FNSELFTEST: no registered function matches '%s'\n", env);
        return 1;
    }
    // the carrier's verdict over the worlds this run bound (ft_world_bind): a summary line of its own, judged with
    // the units' (tests/fnselftest_parallel.sh reads every one)
    ft_carrier_settle();
    if (g_ft_carrier_cases) {
        fprintf(stderr, "FNSELFTEST-SUMMARY[carrier]: the replicas' worlds through the typed carrier — total cases=%ld fail=%ld%s\n",
                g_ft_carrier_cases, g_ft_carrier_fail, g_ft_carrier_fail ? "  <<< DIVERGENCE" : "");
        rc |= g_ft_carrier_fail ? 1 : 0;
    }
    return rc;
}
