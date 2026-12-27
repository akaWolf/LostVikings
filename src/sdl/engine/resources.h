// resources.h — what resources.cpp gives the other files: the archive: DATA.DAT chunks and the LZSS decompressor.
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>
#include "v2_gamestate.h"   // GameState

// A DATA.DAT chunk read without the loader's DS / FS effects on the game: the MT-32 world (v2_mt32.cpp) reads its
// driver, bank, SFX set and tracks so, the SNES sound world (v2_snes_sound.cpp) its driver and data. The chunk's
// length, or 0 (no such chunk, max_size too small, a stream that ends early).
uint32_t v2_chunk_read_private(uint16_t cid, uint8_t* dest, uint32_t max_size);

// ---------------------------------------------------------------------------------------------------------------------
// Between the engine's files
// ---------------------------------------------------------------------------------------------------------------------
// A chunk's stream decompressed between buffers of v2's own (the private reads): src_len bytes of stream, dest_max
// bytes of room, `size` the chunk's size word. The bytes written — size + 1 — or 0.
uint32_t v2_lzss_decompress(const uint8_t* src, uint32_t src_len, uint8_t* dest, uint32_t dest_max, uint16_t size);
// sub_10982: a chunk of the archive, decompressed to es:di of the game's memory as the original addresses it
// (engine/memory.h) — di wraps at 64K, and behind the destination's allocation lies what the original's memory
// has there. `g` is the state the load belongs to: the chunk's table entry and its size word, which the original
// reads straight into the DS (ds:2BB4h, ds:2BBCh), go into it, and its ds:2E69h names the FS segment the stream
// and the ring lie in. The bytes stored — the size word + 1, so di behind the load is (uint16_t)(di + that) — or
// 0: chunk FFFAh, which the original does not load.
uint32_t v2_read_chunk(GameState& g, uint16_t chunk_id, uint16_t es, uint16_t di);
// The same with the DS itself as the destination — the original's es = ds, di = dest_off: every byte is stored
// into the state at its 16-bit offset.
uint32_t v2_read_chunk_ds(GameState& g, uint16_t chunk_id, uint16_t dest_off);
FILE* v2_open_data_dat(void);
// A file the game ships with — the images of the original's static data, ds_static.bin and exe_static.bin: the
// current directory first, then the directory of the executable, where the archive is looked for too. nullptr
// when neither has it; `where`, if given, takes the path that was opened.
FILE* v2_open_shipped(const char* name, std::string* where = nullptr);
// A directory the game finds the same way — the ROM sets of the sound modules, roms/sc55 and roms/mt32: the path
// as given when the working directory has it, else that path under the directory of the executable when it is
// there, else the path as given (what a message then names).
std::string v2_shipped_dir(const char* name);
// sub_10cd8's file half: a raw chunk (no LZSS) into the chunk segment (ds:2E77h) from offset 0; its table entry
// and its plane size go into the state's DS (ds:2BB4h, ds:2BBCh), where the original reads them. false = nothing
// was read (chunk FFFAh).
bool v2_read_raw_chunk(GameState& g, uint16_t chunk_id);
