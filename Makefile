# Build optimization level.
# Default: -O0 for debug stepping (variables visible, exact call stacks).
# RELEASE=1: -O2 for performance (inlining, vectorization, loop unrolling).
# Keep -ggdb3 in both — debug symbols stay for crash backtraces / gdb / perf.
# -fno-omit-frame-pointer in RELEASE: keep frame pointer for accurate
#   stack traces (perf record --call-graph dwarf still works without, but
#   fp-based unwinding is faster + works without DWARF in tight inner loops).
RELEASE ?= 0
ifeq ($(RELEASE),1)
DBG    := -ggdb3 -O2 -fno-omit-frame-pointer
else
DBG    := -ggdb3 -O0
endif

# The language standards, pinned: what the compilers in use default to today
# (C++: gnu++17 from gcc 11 and clang 16 on; C: gnu17 up to gcc 14 and with
# every clang) — gcc 15 moved its C default to gnu23, and the next default of
# C++ is a matter of time. The same dialect on every machine, whatever the
# compiler's age.
STD_CXX := -std=gnu++17
STD_C   := -std=gnu17

# WIN=1: cross-compile to Windows x86_64 via mingw-w64.
# Prereqs (Arch / Arch ARM via AUR — yay/paru):
#   mingw-w64-gcc, mingw-w64-sdl2, mingw-w64-pkg-config
# Build:  make clean && make WIN=1 -j$(nproc)  → vikings.exe (statically linked).
# Linux-only debug code (execinfo backtrace, perf_event_open HW watchpoints,
# dlfcn/dladdr, sys/mman ring buffer) is compiled out via #ifdef __linux__
# and replaced with no-op stubs — gameplay unaffected, only platform-native
# instrumentation is lost.
WIN ?= 0
ifeq ($(WIN),1)
MINGW_TRIPLET ?= x86_64-w64-mingw32
CC         := $(MINGW_TRIPLET)-gcc
CXX        := $(MINGW_TRIPLET)-g++
PKG_CONFIG ?= $(MINGW_TRIPLET)-pkg-config
SDL        := $(shell $(PKG_CONFIG) --cflags --libs sdl2)
# -D_WIN32_WINNT=0x0601: required by mingw 13+ thread library (mcfgthread) for
# std::thread / std::mutex — Win7 ABI is the minimum.
# -static-libgcc/-libstdc++: bundle C++ runtime so the .exe needs only SDL2.dll
# at runtime, not a full mingw redist. (Full -static would need libSDL2.a which
# Nix's pkgsCross.mingwW64.SDL2 does not provide — only the import lib.)
# Drop Linux-only -rdynamic / -no-pie.
PLATFORM_DEFINES := -D_WIN32_WINNT=0x0601
PLATFORM_LDFLAGS := -static-libgcc -static-libstdc++
PLATFORM_LIBS    := -lws2_32       # UX stage 8 step 3: winsock for the lockstep transport (v2_net.cpp)
EXE_NAME   := vikings.exe
OBJDIR     := .obj-win
else
CC         := gcc
CXX        := g++
SDL        := $(shell pkg-config --cflags --libs sdl2)
PLATFORM_DEFINES :=
PLATFORM_LDFLAGS := -rdynamic -no-pie
PLATFORM_LIBS    :=
EXE_NAME   := vikings
OBJDIR     := .obj
endif

# STATIC=1: link libgcc + libstdc++ statically — binary runs on any glibc-compat
# Linux without matching toolchain versions. Idempotent on WIN=1 (already
# includes the same flags).
STATIC ?= 0
ifeq ($(STATIC),1)
  PLATFORM_LDFLAGS += -static-libgcc -static-libstdc++
endif

# SDL_STATIC=1: link SDL2 statically via `pkg-config --static` — binary no
# longer needs libSDL2 at runtime. Requires libSDL2.a (Ubuntu's libsdl2-dev
# and SDL2 mingw-devel ship it; some distros split it into a separate -static
# package). On Linux, system audio/video runtime libs (X11, ALSA, dbus, ...)
# are still loaded dynamically by SDL2 itself.
SDL_STATIC ?= 0
ifeq ($(SDL_STATIC),1)
  # PKG_CONFIG is set in the WIN=1 block; default for native Linux build.
  PKG_CONFIG ?= pkg-config
  SDL := $(shell $(PKG_CONFIG) --cflags --libs --static sdl2)
  # `pkg-config --static` lists transitive deps as -l, but gcc still picks
  # libSDL2.so over libSDL2.a (and on mingw, libSDL2.dll.a over libSDL2.a).
  # Replace -lSDL2 with -l:libSDL2.a to force the static archive specifically
  # — system libs (X11, ALSA, mingw32, ...) keep their default lookup.
  SDL := $(patsubst -lSDL2,-l:libSDL2.a,$(SDL))
  ifeq ($(WIN),1)
    # SDL2main on Windows expects the user to define SDL_main(); we have a
    # plain main() instead (in asm.cpp / v2_main.cpp / headless_main.cpp).
    # Strip from pkg-config output:
    #   -lSDL2main      — SDL2main library (would also call SDL_main)
    #   -mwindows       — GUI subsystem flag (mingw startup would expect WinMain)
    #   -Dmain=SDL_main — mingw sdl2.pc injects this in Cflags, which renames
    #                     our main() to SDL_main BEFORE the source sees
    #                     SDL_MAIN_HANDLED. Must be filtered too.
    # Then add -DSDL_MAIN_HANDLED (so SDL.h does not rename main inside source)
    # and -mconsole (so mingw startup expects plain main()).
    SDL := $(filter-out -lSDL2main -mwindows -Dmain=SDL_main,$(SDL))
    PLATFORM_DEFINES += -DSDL_MAIN_HANDLED
    PLATFORM_LDFLAGS += -mconsole
  endif
endif

ADL_DEFINES := -DADLMIDI_DISABLE_DOSBOX_EMULATOR \
               -DADLMIDI_DISABLE_OPAL_EMULATOR \
               -DADLMIDI_DISABLE_JAVA_EMULATOR

INCLUDES := -I ./src/runtime/ -I ./src/rendering/ -I ./src/sdl

V2_DEFINES := -DV2_RENDER_FROM_SHADOW
# The game — the standalone v2 build (-DV2_ONLY: the orig sub_* functions are
# never called, the v2 phase functions run everything on the shadow DS, v2
# sub_12352 reads SDL input directly) — is the DEFAULT. TEST=1 builds test
# mode: the m2c original and the v2 mirror in lockstep with the DS-hash
# compare, the build the scenario replays verify. `V2_ONLY=1` is accepted as an
# empty synonym of the default (older notes and scripts).
ifndef TEST
V2_DEFINES += -DV2_ONLY
endif
# HEADLESS: no SDL window, no audio device, no adlmidi link. Input from
# --replay-input, render to in-memory buffer (verified via A2), exit on first
# divergence with PPM dump. Composes with both modes: `TEST=1 HEADLESS=1 make`
# is the canon judge of tests/scenarios.sh (orig + mirror), `HEADLESS=1 make`
# the game's headless build (tests/wide_canon.sh, tests/coop_smoke.sh).
# Enable: `HEADLESS=1 make -j$(nproc)` → vikings_headless binary.
ifdef HEADLESS
V2_DEFINES += -DHEADLESS
EXE_NAME := vikings_headless
OBJDIR := .obj-headless
endif

# Test-mode objects live in their own objdir so switching game<->test never
# mixes configurations (multiple-definition trap) and never forces a clean
# rebuild. Suffix applied AFTER the HEADLESS assignment so the combo builds
# compose (.obj-test / .obj-headless-test); -nogen/-bounds suffixes below
# compose on top as before. The binary name stays `vikings`. (Before the game
# became the default, .obj held test mode and .obj-v2only the game: a tree with
# those directories needs one `make clean`.)
ifdef TEST
OBJDIR := $(OBJDIR)-test
endif

# Stage-3A transpiled executors (src/sdl/gen/*.gen.inc) are the DEFAULT in
# every build: the VM fetch-decode loop survives only as the unknown-pc
# fallback (its removal is scheduled for the end of stage B, together with
# the opcode table, once the inlining passes retire the handlers).
# Runtime A/B switch: V2_GENCODE=0 env. Compile-time opt-out: NOGENCODE=1
# (separate objdir/binary suffix so the two configurations never mix).
ifdef NOGENCODE
EXE_NAME := $(EXE_NAME)_nogen
OBJDIR := $(OBJDIR)-nogen
else
V2_DEFINES += -DV2_GENCODE
endif

# V2_GS_BOUNDS=1: stage-4 II.b bounds sanitizer — view accessors report
# (dedup) every runtime-indexed access that leaves its field span. Separate
# objdir/binary so the instrumented build never mixes with the canon one.
ifdef V2_GS_BOUNDS
V2_DEFINES += -DV2_GS_BOUNDS
EXE_NAME := $(EXE_NAME)_bounds
OBJDIR := $(OBJDIR)-bounds
endif

# COV_SEG000=1: instrument ONLY the m2c oracle (vikings.exe_seg000.cpp) with
# gcov, for the fn-test coverage report. Everything else compiles
# as usual; the link adds --coverage for the gcov runtime. Use with HEADLESS:
#   COV_SEG000=1 TEST=1 HEADLESS=1 make -j$(nproc)
#   FNSELFTEST=all ./vikings_headless > /tmp/fnst_cov.log 2>&1
#   gcov --json-format -o .obj-headless-test/src .obj-headless-test/src/vikings.exe_seg000.o
#   python3 python/fn_coverage_report.py vikings.exe_seg000.cpp.gcov.json.gz
ifdef COV_SEG000
COV_LDFLAGS := --coverage
V2_DEFINES += -DFT_COV_BUILD
endif

# SAN=1: AddressSanitizer + UndefinedBehaviorSanitizer on the project's own
# hand-written code (the generated executors and third_party/ stay as they are:
# instrumenting 1.5 million generated lines costs more memory than a build has).
# Separate objdir/binary, like the other instrumented variants. The alignment
# check is off: the engine reads the 8086's unaligned words through pointer
# casts in some nine hundred places, and each would report. A report does not
# end the run (-fsanitize-recover; ASAN_OPTIONS=halt_on_error=0 at run time):
# one replay lists everything it meets.
#   SAN=1 make -j$(nproc)            -> vikings_san
#   SAN=1 HEADLESS=1 make -j$(nproc) -> vikings_headless_san
ifdef SAN
SAN_FLAGS := -fsanitize=address,undefined -fno-sanitize=alignment -fsanitize-recover=address,undefined -fno-omit-frame-pointer
EXE_NAME := $(EXE_NAME)_san
OBJDIR := $(OBJDIR)-san
endif

# TSAN=1: ThreadSanitizer on the same code (the generated executors and
# third_party/ stay as they are, as under SAN=1; the two sanitizers exclude one
# another). The game build has three threads that share state: the game's, the
# presenter's — the main thread — and the audio device's callback. A report
# does not end the run with TSAN_OPTIONS=halt_on_error=0: one replay lists
# every race it meets (tests/tsan_check.sh runs one and counts them).
#   TSAN=1 make -j$(nproc)           -> vikings_tsan
ifdef TSAN
ifdef SAN
$(error SAN=1 and TSAN=1 exclude one another)
endif
SAN_FLAGS := -fsanitize=thread -fno-omit-frame-pointer
EXE_NAME := $(EXE_NAME)_tsan
OBJDIR := $(OBJDIR)-tsan
endif

# $(SDL) is pkg-config's --cflags and --libs in one (the Windows CI passes it
# whole on the command line): the compile lines take it without the linker's
# part, which clang reports as unused on every file.
comma := ,
SDL_CFLAGS := $(filter-out -l% -L% -Wl$(comma)%,$(SDL))

CXXFLAGS := $(STD_CXX) $(SDL_CFLAGS) $(DBG) $(INCLUDES) $(V2_DEFINES) $(PLATFORM_DEFINES)
CFLAGS   := $(STD_C) $(SDL_CFLAGS) $(DBG) $(INCLUDES) $(V2_DEFINES) $(PLATFORM_DEFINES)

# (direction IV) v2_hash_hot.cpp is a pure-function -O2 island: the replay-
# verify hash kernels were ~77% of CPU at the project-wide -O0.
# gcc takes the LAST -O flag, so appending wins over the -O0 in $(DBG).
$(OBJDIR)/src/sdl/v2_hash_hot.o: CXXFLAGS += -O2
# UX stage 11: the Nuked-SC55 core is built for embedding (no window / audio device / MIDI input of its own), optimised like the SPC core
$(OBJDIR)/src/sdl/third_party/nuked_sc55/%.o: CXXFLAGS += -DNUKED_SC55_EMBEDDED -O2
# UX stage 11: libmt32emu (Munt) — static, C++ API, the internal resampler; its headers include each other by bare name
MT32EMU_INC := -I ./src/sdl/third_party/mt32emu -I ./src/sdl/third_party/mt32emu/srchelper/srctools/include
$(OBJDIR)/src/sdl/third_party/mt32emu/%.o: CXXFLAGS += $(MT32EMU_INC) -DMT32EMU_WITH_INTERNAL_RESAMPLER=1 -O2
$(OBJDIR)/src/sdl/v2_mt32.o: CXXFLAGS += $(MT32EMU_INC) -DMT32EMU_WITH_INTERNAL_RESAMPLER=1
# UX stage 11 tail: the HQ scalers of the presenter (FILTER < XBRZ | HQX >) — optimised whatever the build
$(OBJDIR)/src/sdl/third_party/xbrz/%.o: CXXFLAGS += -O2
$(OBJDIR)/src/sdl/third_party/hqx/%.o: CFLAGS += -O2
# The engine: the replicas of the original's game code (engine/), the port's
# services around them (app/), the engine's side of co-op (net/), the
# verification layer of test mode (verify/ — test builds only) and the debug
# probes (debug/) — one unit, v2_vm.cpp, before it was split. The order of the
# objects is the order of their static initialisers: in a test build
# verify/sfx_audit.cpp registers the exit reports before the objects of sound,
# startup and loop register their destructors, as the single unit did.
# engine/engine.cpp — the engine's parts — stands first of them all: the pages'
# lists are made before every other object of the engine and outlive them,
# as they did as objects of the render module (v2_render_funcs.cpp, which
# precedes the engine in the lists below).
# Test mode's verification layer (verify/) is built into TEST=1 builds only: the game has no original to compare
# with, and what the engine reports at its watch points (engine/watch.h) has no listener of that kind there.
ifdef TEST
VERIFY_FIRST := src/sdl/verify/sfx_audit.cpp
VERIFY_SRCS := \
  src/sdl/verify/ds_verify.cpp \
  src/sdl/verify/psnap.cpp \
  src/sdl/verify/render_compare.cpp \
  src/sdl/verify/vm_trace.cpp \
  src/sdl/verify/judge.cpp \
  src/sdl/verify/watch.cpp
endif
ENGINE_SRCS := \
  src/sdl/engine/engine.cpp \
  $(VERIFY_FIRST) \
  src/sdl/engine/memory.cpp \
  src/sdl/engine/host.cpp \
  src/sdl/engine/resources.cpp \
  src/sdl/engine/sound.cpp \
  src/sdl/engine/startup.cpp \
  src/sdl/engine/level.cpp \
  src/sdl/engine/loop.cpp \
  src/sdl/engine/input.cpp \
  src/sdl/engine/camera.cpp \
  src/sdl/engine/objects.cpp \
  src/sdl/engine/vm_core.cpp \
  src/sdl/engine/vm_ops.cpp \
  src/sdl/engine/vm_ops_logic.cpp \
  src/sdl/engine/vm_ops_compare.cpp \
  src/sdl/engine/vm_ops_text.cpp \
  src/sdl/engine/vm_ops_sound.cpp \
  src/sdl/engine/vm_collision.cpp \
  src/sdl/engine/vm_anim.cpp \
  src/sdl/engine/video.cpp \
  src/sdl/engine/palette.cpp \
  src/sdl/engine/hud.cpp \
  src/sdl/engine/text.cpp \
  src/sdl/engine/ds_hash.cpp \
  src/sdl/app/state_image.cpp \
  src/sdl/app/ui_service.cpp \
  src/sdl/app/locale.cpp \
  src/sdl/app/parallax.cpp \
  src/sdl/app/lvx.cpp \
  src/sdl/app/cli.cpp \
  src/sdl/app/log.cpp \
  src/sdl/app/config_dir.cpp \
  src/sdl/app/leave.cpp \
  src/sdl/net/coop_engine.cpp \
  src/sdl/net/wire.cpp \
  $(VERIFY_SRCS) \
  src/sdl/debug/callcount.cpp \
  src/sdl/debug/coverage.cpp \
  src/sdl/debug/dumps.cpp \
  src/sdl/debug/invariants.cpp \
  src/sdl/debug/probes.cpp \
  src/sdl/debug/probes_camera.cpp \
  src/sdl/debug/probes_frame.cpp \
  src/sdl/debug/probes_hud.cpp \
  src/sdl/debug/probes_input.cpp \
  src/sdl/debug/probes_ladder.cpp \
  src/sdl/debug/probes_level.cpp \
  src/sdl/debug/probes_load.cpp \
  src/sdl/debug/probes_text.cpp \
  src/sdl/debug/probes_video.cpp \
  src/sdl/debug/probes_vik.cpp \
  src/sdl/debug/probes_vm.cpp \
  src/sdl/debug/vars.cpp \
  src/sdl/debug/watch.cpp
ENGINE_OBJS := $(patsubst %.cpp, $(OBJDIR)/%.o, $(ENGINE_SRCS))

# The generated world-script executors (src/sdl/gen/exec_01cN.cpp, one unit per
# chunk: piece functions + router, see engine/vm_gen.h) and the engine's files cap
# the debug detail at -g1: with full -ggdb3 var-tracking the old single unit
# (v2_vm.cpp with all twelve executors included) peaked >13G, and even at -g1
# it needed more than 7 GB under gcc -O2 — the split keeps every unit in
# ordinary memory. -fno-var-tracking-assignments is a gcc flag; clang
# (CXX=clang++, the CI's choice on Linux) rejects it, so it is added under gcc
# only.
CXX_IS_CLANG := $(findstring clang,$(shell $(CXX) --version 2>/dev/null | head -1))
ifeq ($(CXX_IS_CLANG),)
$(ENGINE_OBJS): CXXFLAGS += -g1 -fno-var-tracking-assignments
$(OBJDIR)/src/sdl/gen/exec_01c%.o: CXXFLAGS += -g1 -fno-var-tracking-assignments
else
$(ENGINE_OBJS): CXXFLAGS += -g1
$(OBJDIR)/src/sdl/gen/exec_01c%.o: CXXFLAGS += -g1
endif

# The m2c world is NOT -O2-clean: at -O2 the translated goto-labyrinth
# miscompiles (attract: a stray stack word inside seg002 sub_1c155 shifts the
# far-ret frame — "Return address wasn't created by native CALL"; inserting
# opaque no-op probes made it vanish, the classic UB-sensitive-codegen smell).
# RELEASE=1 therefore pins every m2c translation unit at -O0 and lets the
# whole v2/sdl/runtime layer take -O2. The emulated world was ~6% of CPU in the
# attract profile — the -O0 pin costs little.
ifeq ($(RELEASE),1)
$(OBJDIR)/src/vikings.exe.o: CXXFLAGS += -O0
$(OBJDIR)/src/vikings.exe_default_seg.o: CXXFLAGS += -O0
$(OBJDIR)/src/vikings.exe_seg000.o: CXXFLAGS += -O0
$(OBJDIR)/src/vikings.exe_seg002.o: CXXFLAGS += -O0
$(OBJDIR)/src/vikings.exe_seg003.o: CXXFLAGS += -O0
$(OBJDIR)/src/_data.o: CXXFLAGS += -O0
endif

# The m2c-translated units carry hundreds of -Woverflow warnings by design:
# the generated code assigns 16-bit-wrapped x86 constants through narrower
# C types on purpose (exact 8086 semantics). Silence ONLY that category and
# ONLY for the generated files — hand-written sources keep the warning.
$(OBJDIR)/src/vikings.exe.o: CXXFLAGS += -Wno-overflow
$(OBJDIR)/src/vikings.exe_seg002.o: CXXFLAGS += -Wno-overflow
$(OBJDIR)/src/vikings.exe_seg003.o: CXXFLAGS += -Wno-overflow

ifndef TEST
# The game: m2c-decompiled files NOT compiled. v2_main.cpp is the entry point.
# Excluded: vikings.exe*.cpp, _data.cpp, asm.cpp, shadowstack.cpp, memmgr.cpp (all m2c-only).
# Static EXE data (seg001 text/menu, seg004 tables, etc.) is loaded at runtime
# from `exe_static.bin` — a snapshot of m2c::m[0..0x29F00] taken once in test
# mode after the C++ Initializer in vikings.exe.cpp populates it (= the static
# image baked into the original DOS .EXE binary).
CXX_SRCS := \
  src/sdl/v2_main.cpp \
  src/sdl/render.cpp \
  src/sdl/presenter.cpp \
  src/sdl/frame_callback.cpp \
  src/sdl/v2_render_funcs.cpp \
  src/sdl/compose.cpp \
  $(ENGINE_SRCS) \
  src/sdl/gen/exec_01c1.cpp \
  src/sdl/gen/exec_01c2.cpp \
  src/sdl/gen/exec_01c3.cpp \
  src/sdl/gen/exec_01c4.cpp \
  src/sdl/gen/exec_01c5.cpp \
  src/sdl/gen/exec_01c6.cpp \
  src/sdl/v2_hash_hot.cpp \
  src/sdl/v2_input_recorder.cpp \
  src/sdl/v2_native_opl.cpp \
  src/sdl/v2_ail_interp.cpp \
  src/sdl/v2_ail.cpp \
  src/sdl/v2_ail_native.cpp \
  src/sdl/v2_gamestate.cpp \
  src/sdl/v2_assets.cpp \
  src/sdl/v2_keymap.cpp \
  src/sdl/v2_coop.cpp \
  src/sdl/v2_net.cpp \
  src/sdl/v2_ui.cpp \
  src/sdl/v2_snes_sound.cpp \
  src/sdl/third_party/snes_spc/Snes_Spc.cpp \
  src/sdl/third_party/snes_spc/Spc_Cpu.cpp \
  src/sdl/third_party/snes_spc/Spc_Dsp.cpp \
  src/sdl/third_party/snes_spc/Spc_Filter.cpp \
  src/sdl/v2_midi.cpp \
  src/sdl/v2_sc55.cpp \
  src/sdl/third_party/xbrz/xbrz.cpp \
  src/sdl/v2_mt32.cpp \
  src/sdl/third_party/mt32emu/Analog.cpp \
  src/sdl/third_party/mt32emu/BReverbModel.cpp \
  src/sdl/third_party/mt32emu/Display.cpp \
  src/sdl/third_party/mt32emu/File.cpp \
  src/sdl/third_party/mt32emu/FileStream.cpp \
  src/sdl/third_party/mt32emu/LA32FloatWaveGenerator.cpp \
  src/sdl/third_party/mt32emu/LA32Ramp.cpp \
  src/sdl/third_party/mt32emu/LA32WaveGenerator.cpp \
  src/sdl/third_party/mt32emu/MidiStreamParser.cpp \
  src/sdl/third_party/mt32emu/Part.cpp \
  src/sdl/third_party/mt32emu/Partial.cpp \
  src/sdl/third_party/mt32emu/PartialManager.cpp \
  src/sdl/third_party/mt32emu/Poly.cpp \
  src/sdl/third_party/mt32emu/ROMInfo.cpp \
  src/sdl/third_party/mt32emu/SampleRateConverter.cpp \
  src/sdl/third_party/mt32emu/Synth.cpp \
  src/sdl/third_party/mt32emu/Tables.cpp \
  src/sdl/third_party/mt32emu/TVA.cpp \
  src/sdl/third_party/mt32emu/TVF.cpp \
  src/sdl/third_party/mt32emu/TVP.cpp \
  src/sdl/third_party/mt32emu/VersionTagging.cpp \
  src/sdl/third_party/mt32emu/sha1/sha1.cpp \
  src/sdl/third_party/mt32emu/srchelper/InternalResampler.cpp \
  src/sdl/third_party/mt32emu/srchelper/srctools/src/FIRResampler.cpp \
  src/sdl/third_party/mt32emu/srchelper/srctools/src/IIR2xResampler.cpp \
  src/sdl/third_party/mt32emu/srchelper/srctools/src/LinearResampler.cpp \
  src/sdl/third_party/mt32emu/srchelper/srctools/src/ResamplerModel.cpp \
  src/sdl/third_party/mt32emu/srchelper/srctools/src/SincResampler.cpp \
  src/sdl/third_party/nuked_sc55/mcu.cpp \
  src/sdl/third_party/nuked_sc55/mcu_opcodes.cpp \
  src/sdl/third_party/nuked_sc55/mcu_interrupt.cpp \
  src/sdl/third_party/nuked_sc55/mcu_timer.cpp \
  src/sdl/third_party/nuked_sc55/pcm.cpp \
  src/sdl/third_party/nuked_sc55/submcu.cpp \
  src/sdl/third_party/nuked_sc55/lcd_stub.cpp
# audio_device.cpp: only in non-HEADLESS (HEADLESS uses headless_audio_stub.cpp instead)
ifndef HEADLESS
CXX_SRCS += src/sdl/audio_device.cpp
endif
else
CXX_SRCS := \
  src/vikings.exe.cpp \
  src/vikings.exe_default_seg.cpp \
  src/vikings.exe_seg000.cpp \
  src/vikings.exe_seg002.cpp \
  src/vikings.exe_seg003.cpp \
  src/_data.cpp \
  src/runtime/asm.cpp \
  src/runtime/memmgr.cpp \
  src/runtime/shadowstack.cpp \
  src/sdl/render.cpp \
  src/sdl/presenter.cpp \
  src/sdl/frame_callback.cpp \
  src/sdl/v2_render_funcs.cpp \
  src/sdl/compose.cpp \
  $(ENGINE_SRCS) \
  src/sdl/gen/exec_01c1.cpp \
  src/sdl/gen/exec_01c2.cpp \
  src/sdl/gen/exec_01c3.cpp \
  src/sdl/gen/exec_01c4.cpp \
  src/sdl/gen/exec_01c5.cpp \
  src/sdl/gen/exec_01c6.cpp \
  src/sdl/v2_hash_hot.cpp \
  src/sdl/v2_input_recorder.cpp \
  src/sdl/v2_keymap.cpp \
  src/sdl/v2_coop.cpp \
  src/sdl/v2_net.cpp \
  src/sdl/v2_ui.cpp \
  src/sdl/v2_fn_test.cpp \
  src/sdl/v2_native_opl.cpp \
  src/sdl/v2_ail_interp.cpp \
  src/sdl/v2_ail.cpp \
  src/sdl/v2_ail_native.cpp \
  src/sdl/v2_gamestate.cpp \
  src/sdl/v2_assets.cpp \
  src/sdl/v2_snes_sound.cpp \
  src/sdl/third_party/snes_spc/Snes_Spc.cpp \
  src/sdl/third_party/snes_spc/Spc_Cpu.cpp \
  src/sdl/third_party/snes_spc/Spc_Dsp.cpp \
  src/sdl/third_party/snes_spc/Spc_Filter.cpp \
  src/sdl/v2_midi.cpp \
  src/sdl/v2_sc55.cpp \
  src/sdl/third_party/xbrz/xbrz.cpp \
  src/sdl/v2_mt32.cpp \
  src/sdl/third_party/mt32emu/Analog.cpp \
  src/sdl/third_party/mt32emu/BReverbModel.cpp \
  src/sdl/third_party/mt32emu/Display.cpp \
  src/sdl/third_party/mt32emu/File.cpp \
  src/sdl/third_party/mt32emu/FileStream.cpp \
  src/sdl/third_party/mt32emu/LA32FloatWaveGenerator.cpp \
  src/sdl/third_party/mt32emu/LA32Ramp.cpp \
  src/sdl/third_party/mt32emu/LA32WaveGenerator.cpp \
  src/sdl/third_party/mt32emu/MidiStreamParser.cpp \
  src/sdl/third_party/mt32emu/Part.cpp \
  src/sdl/third_party/mt32emu/Partial.cpp \
  src/sdl/third_party/mt32emu/PartialManager.cpp \
  src/sdl/third_party/mt32emu/Poly.cpp \
  src/sdl/third_party/mt32emu/ROMInfo.cpp \
  src/sdl/third_party/mt32emu/SampleRateConverter.cpp \
  src/sdl/third_party/mt32emu/Synth.cpp \
  src/sdl/third_party/mt32emu/Tables.cpp \
  src/sdl/third_party/mt32emu/TVA.cpp \
  src/sdl/third_party/mt32emu/TVF.cpp \
  src/sdl/third_party/mt32emu/TVP.cpp \
  src/sdl/third_party/mt32emu/VersionTagging.cpp \
  src/sdl/third_party/mt32emu/sha1/sha1.cpp \
  src/sdl/third_party/mt32emu/srchelper/InternalResampler.cpp \
  src/sdl/third_party/mt32emu/srchelper/srctools/src/FIRResampler.cpp \
  src/sdl/third_party/mt32emu/srchelper/srctools/src/IIR2xResampler.cpp \
  src/sdl/third_party/mt32emu/srchelper/srctools/src/LinearResampler.cpp \
  src/sdl/third_party/mt32emu/srchelper/srctools/src/ResamplerModel.cpp \
  src/sdl/third_party/mt32emu/srchelper/srctools/src/SincResampler.cpp \
  src/sdl/third_party/nuked_sc55/mcu.cpp \
  src/sdl/third_party/nuked_sc55/mcu_opcodes.cpp \
  src/sdl/third_party/nuked_sc55/mcu_interrupt.cpp \
  src/sdl/third_party/nuked_sc55/mcu_timer.cpp \
  src/sdl/third_party/nuked_sc55/pcm.cpp \
  src/sdl/third_party/nuked_sc55/submcu.cpp \
  src/sdl/third_party/nuked_sc55/lcd_stub.cpp
# audio_device.cpp: only in non-HEADLESS (HEADLESS uses headless_audio_stub.cpp instead)
ifndef HEADLESS
CXX_SRCS += src/sdl/audio_device.cpp
endif
endif

ifdef HEADLESS
# HEADLESS extras: dump helpers + AudioPool stubs + headless main
CXX_SRCS += \
  src/sdl/headless/headless_main.cpp \
  src/sdl/headless/headless_dump.cpp \
  src/sdl/headless/headless_audio_stub.cpp
endif
# The C sources of every build: the presenter's HQ scalers and the Nuked OPL3
# core — the render chip of the native interpreted AIL driver
# (v2_native_opl.cpp; the adlmidi player library around it is gone, and a
# HEADLESS build renders silently for the V2_OPL_TRACE verification channel).
C_SRCS := \
  src/sdl/third_party/hqx/init.c \
  src/sdl/third_party/hqx/hq2x.c \
  src/sdl/third_party/hqx/hq3x.c \
  src/sdl/third_party/hqx/hq4x.c \
  src/adlmidi/src/chips/nuked/nukedopl3.c
# Test mode adds the early seg003 scaffolding its m2c side still calls
# (seg000's hooks into src/rendering/seg003_implementation.c, which also holds
# the weak v2_fntest_isolated_active). Nothing of the game build refers to it,
# and nothing at all to seg003_sdl_adapter.c.
ifdef TEST
C_SRCS += src/rendering/seg003_implementation.c
endif
CXX_OBJS := $(patsubst %.cpp, $(OBJDIR)/%.o, $(CXX_SRCS))
C_OBJS   := $(patsubst %.c,   $(OBJDIR)/%.o, $(C_SRCS))
ALL_OBJS := $(CXX_OBJS) $(C_OBJS)
DEPS     := $(ALL_OBJS:.o=.d)

# Warnings for the project's own code — the hand-written sources and the
# generated executors; never the m2c translation (asm in C++ syntax, see the
# -Wno-overflow above) or third_party/. -Wunused-parameter is off: a handler
# keeps the signature of its table whether it reads the arguments or not.
# WERROR=1 makes them errors (the CI's Linux builds). Under gcc the truncation
# check of snprintf is off too: the bounded lines of the menu and the status
# texts are cut by design.
WARN := -Wall -Wextra -Wno-unused-parameter
ifeq ($(CXX_IS_CLANG),)
WARN += -Wno-format-truncation
endif
ifeq ($(WERROR),1)
# (a `#warning` of a system header stays a warning: a toolchain wrapper that adds
# -D_FORTIFY_SOURCE — nix's — makes glibc's features.h issue one in a -O0 build)
WARN += -Werror -Wno-error=cpp
endif
OWN_CXX_SRCS := $(filter-out src/sdl/third_party/% src/vikings.exe% src/_data.cpp src/runtime/%,$(CXX_SRCS))
OWN_OBJS     := $(patsubst %.cpp, $(OBJDIR)/%.o, $(OWN_CXX_SRCS))
GEN_OBJS     := $(filter $(OBJDIR)/src/sdl/gen/%,$(OWN_OBJS))
$(OWN_OBJS): CXXFLAGS += $(WARN)
# The generated executors guard a uint16_t address with `< 0x10000`
# (tools/data/gen_transpile.py; to go with the next regeneration).
$(GEN_OBJS): CXXFLAGS += -Wno-tautological-constant-out-of-range-compare -Wno-type-limits
$(filter-out $(GEN_OBJS),$(OWN_OBJS)): CXXFLAGS += $(SAN_FLAGS)

.PHONY: all clean keymap_editor content content-check content-smoke content-regress content-tools-check sound-header-check quit-chain-check leave-check camera-scene-check obj-trace-check dump-dir-check cli-check log-channels-check unit-tests debug-vars-check declarations-check opcode-names-check state-access-check compdb

all: $(EXE_NAME)

# The console content pack for the game (the SNES / Genesis material of the UX
# plan): DATA.DAT + the user's SNES DE and Genesis images (roms/, or
# --snes-rom / --genesis-rom) -> content/, which the game binary beside it picks
# up by itself (test mode ignores it). tools/assets/build_content.py.
content:
	python3 tools/assets/build_content.py

# The checks of the pack: the static judge (tools/assets/content_check.py — every
# level's sprite banks, anim chunks, tables and head against what its classes need;
# build_content.py runs it after packing too) and the dynamic smoke
# (tests/content_smoke.sh: the game binary starts every level of the pack and spawns
# every entry of its spawn table once, V2_SPAWN_SWEEP=1; needs the game build).
content-check:
	python3 tools/assets/content_check.py --content content
content-smoke:
	bash tests/content_smoke.sh
content-regress:
	bash tests/content_regress.sh
# The pack does not depend on where it is built: this tree, its tracked files alone (a fresh
# checkout) and content-tools/ as the release bundles carry it give the same store (needs
# DATA.DAT and the console images, as `make content` does).
content-tools-check:
	bash tests/content_tools_check.sh
sound-header-check:
	bash tests/sound_header_check.sh
quit-chain-check:
	bash tests/quit_chain_check.sh
# What the game leaves behind when it ends: the recording's last line, the exit code (needs the game build).
leave-check:
	bash tests/leave_check.sh
# The presenter's own camera (CAMERA SMOOTH) leads and leashes in interactive play only: in a
# scene — the attract demo included — it is the exact logical camera (needs the game build).
camera-scene-check:
	bash tests/camera_scene_check.sh
# The per-object script trace (V2_TRACE_OBJECT) prints what the VM held (needs the game build).
obj-trace-check:
	bash tests/obj_trace_check.sh
# The dumps the sources name themselves go to V2_DUMP_DIR, without it to the system's temporary directory
# (src/sdl/debug/dumps.h; needs the game build).
dump-dir-check:
	bash tests/dump_dir_check.sh
# The command line is read by a table of keys: --help prints it, an argument outside it ends the run
# (src/sdl/app/cli.h; any build, no game data).
cli-check:
	bash tests/cli_check.sh
# Every log line is on a channel: V2_LOG=none leaves a run of the game with nothing printed but verdicts,
# V2_LOG=game with the game channel alone (src/sdl/app/log.h; needs the game build).
log-channels-check:
	bash tests/log_channels_check.sh

# What a module gives the others is declared once, in its header: no source file declares another
# file's function or variable for itself (a text scan: no compiler, no game data).
declarations-check:
	python3 tests/declarations_check.py

# The environment variables the sources read and the table `--debug-vars` prints (src/sdl/debug/vars.cpp)
# agree: every read goes through debug/vars.h and has its row, with the builds that read it (a text scan).
debug-vars-check:
	python3 tests/debug_vars_check.py

# The script VM's opcode handlers carry the words of the decompiler's table: v2_vm_op_<XX>_<word>, the word
# from OP_IDENT of tools/data/lvsd.py (a text scan).
opcode-names-check:
	python3 tests/opcode_names_check.py

# The engine's functions reach the game's state through GameState: no file moved to it takes the DS as a pointer,
# builds a view of it by hand, addresses its image or copies it whole, no pointer overload outlives its callers,
# and the generated executors name no image (a text scan).
state-access-check:
	python3 tests/state_access_check.py

# Every function of the port has a caller; what stands uncalled is a replica of a procedure the port has nothing to call
# for, and says so (a text scan).
unused-functions-check:
	python3 tests/unused_functions_check.py

# The table of the engine's replicas by the original's procedures, docs2/ref/V2_FUNCTION_NAMES.md: written from the
# sources; the check says when it is out of date (a text scan).
replica-names:
	python3 tools/dev/replica_names.py
replica-names-check:
	python3 tools/dev/replica_names.py --check

# compile_commands.json for clangd / clang-tidy: the compile lines of this
# configuration as make itself would run them (the same variables as the build:
# `TEST=1 HEADLESS=1 make compdb` describes the canon judge's sources).
compdb:
	python3 tools/dev/compdb.py $(if $(TEST),TEST=$(TEST)) $(if $(HEADLESS),HEADLESS=$(HEADLESS)) $(if $(filter 1,$(RELEASE)),RELEASE=1) $(if $(filter 1,$(WIN)),WIN=1) CXX=$(CXX) CC=$(CC)

# Standalone keymap editor — links ONLY against SDL2, v2_keymap.cpp and the log's
# channels, which the keymap's lines go through (app/log.cpp). No m2c, no adlmidi,
# no game logic. Independent of HEADLESS / TEST toggles. Its objects have a
# directory of their own for each toolchain: a native build and a mingw one in
# one tree do not take each other's.
KEYMAP_EDITOR_OBJDIR := .obj-keymap-editor$(if $(filter 1,$(WIN)),-win,)
KEYMAP_EDITOR_SRCS := \
  src/sdl/v2_keymap.cpp \
  src/sdl/app/log.cpp \
  src/sdl/keymap_editor/editor.cpp
KEYMAP_EDITOR_OBJS := $(patsubst %.cpp, $(KEYMAP_EDITOR_OBJDIR)/%.o, $(KEYMAP_EDITOR_SRCS))

# Editor binary name picks up .exe under WIN=1 so the same target works for
# both native Linux and mingw cross-compile.
KEYMAP_EDITOR_EXE := vikings_keymap_editor$(if $(filter 1,$(WIN)),.exe,)

keymap_editor: $(KEYMAP_EDITOR_EXE)

$(KEYMAP_EDITOR_EXE): $(KEYMAP_EDITOR_OBJS)
	$(CXX) $(DBG) $(PLATFORM_LDFLAGS) -o $@ $^ $(SDL) $(PLATFORM_LIBS)

# (-I ./src/sdl: the port's sources name their headers from that directory)
$(KEYMAP_EDITOR_OBJDIR)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) -c $(STD_CXX) $(SDL_CFLAGS) $(DBG) -I ./src/sdl $(PLATFORM_DEFINES) $(WARN) -MMD -MP -o $@ $<

-include $(KEYMAP_EDITOR_OBJS:.o=.d)

$(EXE_NAME): $(ALL_OBJS)
	$(CXX) $(DBG) $(SAN_FLAGS) $(PLATFORM_LDFLAGS) $(COV_LDFLAGS) -o $@ $^ $(SDL) $(PLATFORM_LIBS)

# The unit tests of the port's pure parts (tests/unit/): the command line's table, the LZSS decompressor, the
# options file's lines, the keymap file, the lockstep's batch line, the log's channels, the helpers of a word's
# access and of the 8086's instructions, the typed state carrier, the directories of the settings files. One
# binary: the game's own objects and the tests, with the tests' main
# — the game's entry file stays in the link (the other files use what it defines), compiled once more with its
# main under another name. The game's configuration only; `make unit-tests` takes the variables of the build,
# whose objects it reuses.
ifndef TEST
UNIT_EXE  := vikings_unit
UNIT_SRCS := $(wildcard tests/unit/*.cpp)
UNIT_OBJS := $(patsubst %.cpp, $(OBJDIR)/%.o, $(UNIT_SRCS))
$(UNIT_OBJS): CXXFLAGS += $(WARN) -I tests/unit
$(OBJDIR)/unit/v2_main.o: src/sdl/v2_main.cpp
	@mkdir -p $(dir $@)
	$(CXX) -c $(CXXFLAGS) $(WARN) $(ADL_DEFINES) -Dmain=v2_game_main -MMD -MP -o $@ $<
$(UNIT_EXE): $(filter-out $(OBJDIR)/src/sdl/v2_main.o,$(ALL_OBJS)) $(OBJDIR)/unit/v2_main.o $(UNIT_OBJS)
	$(CXX) $(DBG) $(SAN_FLAGS) $(PLATFORM_LDFLAGS) -o $@ $^ $(SDL) $(PLATFORM_LIBS)
unit-tests: $(UNIT_EXE)
	./$(UNIT_EXE)
-include $(UNIT_OBJS:.o=.d) $(OBJDIR)/unit/v2_main.d
endif

ifdef COV_SEG000
$(OBJDIR)/src/vikings.exe_seg000.o: CXXFLAGS += --coverage
endif

$(OBJDIR)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) -c $(CXXFLAGS) $(ADL_DEFINES) -MMD -MP -o $@ $<

$(OBJDIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) -c $(CFLAGS) $(ADL_DEFINES) -MMD -MP -o $@ $<

clean:
	rm -rf .obj .obj-* vikings vikings.exe vikings_headless vikings_unit vikings_keymap_editor vikings_keymap_editor.exe

-include $(DEPS)
