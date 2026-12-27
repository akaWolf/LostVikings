// memory.h — what memory.cpp gives the other files: the engine's memory: the shadow DS and the level's segments, the
// program's image, the replay of the original's DOS allocations.
#pragma once
#include <cstdint>
#include "v2_gamestate.h"   // GameState
#include "engine/words.h"

// Shadow of DS segment (animation table + globals): the full 64KB DS segment.
constexpr uint32_t V2_VM_SHADOW_SIZE = 0x10000;

// Test mode: the original's memory lies here, its data segment in it. The verification reads it there, the engine does
// not. (In a unit's process it takes the place of the program's image, below.)
#ifndef V2_ONLY
extern uint8_t* v2_m2c_base;
void v2_set_m2c_base(void* base);
#endif
// Where that data segment lies; nullptr in the game, which has no original.
uint8_t* v2_vm_get_real_ds();

// ---------------------------------------------------------------------------------------------------------------------
// The program's own image
// ---------------------------------------------------------------------------------------------------------------------
// The program as DOS has loaded it, before its first instruction, at the segments the listing has: the code with the tables
// that stand in it, the texts, the data segment as the file has it — exe_static.bin. The engine reads its constants here,
// in either build. (The function tests make their texts and tables in the original's memory: a unit's process has that in
// the image's place, v2_set_m2c_base.)
constexpr uint32_t V2_EXE_STATIC_SIZE = 0x29F00;
constexpr uint16_t V2_SEG_CODE  = 0x01A2;   // seg000: the game
constexpr uint16_t V2_SEG_TEXTS = 0x0948;   // seg001: the texts, their index in front
constexpr uint16_t V2_SEG_BLITS = 0x0E25;   // seg003: the drawing passes
constexpr uint16_t V2_SEG_DATA  = 0x19F0;   // seg004: the data segment
extern uint8_t* v2_exe_image;
extern uint32_t v2_exe_image_size;
inline const uint8_t* v2_exe_at(uint16_t seg, uint16_t off = 0) { return v2_exe_image + (uint32_t)seg * 16u + off; }
inline uint16_t v2_exe_word(uint16_t seg, uint16_t off) { return ld16u(v2_exe_at(seg, off)); }

// ---------------------------------------------------------------------------------------------------------------------
// The level's segments
// ---------------------------------------------------------------------------------------------------------------------
// Shadow tile map — copy of the tile map segment (ES = ds:0x2E63).
// v2 writes go here, not to real memory.
static const uint32_t V2_TILEMAP_SHADOW_SIZE = 0x10000; // 64KB max segment
// Shadow tile graphics — copy of the tile graphics segment (ds:0x2E5F).
// Read-only level data, but shadowed for full v2 independence.
static const uint32_t V2_TILEGFX_SHADOW_SIZE = 0x10000;
// Shadow animation data — copy of animation bytecode segment (ds:0x2E67).
// Contains 21-byte anim records + bytecodes. Read by VM, not normally modified.
static const uint32_t V2_ANIMDATA_SHADOW_SIZE = 0x10000;
// Shadow GS segment — tile mask data (ds:0x2E61).
// Used by sub_1c8f1 / v2_draw_flagged_tiles for masked tile rendering.
static const uint32_t V2_GS_SHADOW_SIZE = 0x10000;
// Shadow GS tile data segment (ds:0x2E5D).
// Contains per-tile lookup data (8 bytes per tile). Used by sub_173c7 to build FS.
// Loaded from bg_chunk (word_2AAC5) during level init.
// SEPARATE from ds:0x2E61 (masks) — different segment, different data.
static const uint32_t V2_GS_TILEDATA_SIZE = 0x10000;
// Shadow sound data segment (ds:0x2E6B).
// Sound sequences read by sound opcodes (0x02, 0x04, 0xD5, 0xD7).
static const uint32_t V2_SOUND_SHADOW_SIZE = 0x10000;
// Shadow chunk buffer segment (ds:0x2E77).
// Large multi-purpose buffer: animation bytecodes (from sub_116ae) + intro chunk data.
// Original allocation: 0x2ABA paragraphs = 175,392 bytes (~171KB).
// sub_10E85 normalizes es:di across 64KB segment boundaries within this allocation.
// For v2 linear shadow: single contiguous buffer, offset = (es - base_seg) * 16 + di.
static const uint32_t V2_CHUNK_SHADOW_SIZE = 0x2ABA0; // 0x2ABA * 16 = 175,392 bytes
// Shadow FS segment — the render tilemap (ds:0x2E69), built from ES (tilemap) + GS (tile masks) by sub_173c7
constexpr uint32_t V2_FS_SHADOW_SIZE = 0x10000;
// Shadow sprite data buffer — for decompressed sprite graphics.
// Decompression (anim cmd 0x34DC) writes here instead of real game memory.
// v2_draw_sprites reads from here when available.
// Max: 128 sub-sprites × 1152 bytes each = 147KB.
// Indexed by absolute address (segment*16 + offset).
// We use a map-like approach: track which addresses have shadow data.
static const uint32_t V2_SPRITE_SHADOW_SIZE = 256 * 1024; // 256KB
// The original's allocations in the order it makes them, which is the order they lie in (memory.cpp has the list).
enum { V2_DOS_TILEGFX, V2_DOS_GS, V2_DOS_TILEDATA, V2_DOS_TILEMAP, V2_DOS_FS, V2_DOS_SPRITE, V2_DOS_SOUND, V2_DOS_CHUNK,
       V2_DOS_ANIM, V2_DOS_CACHE, V2_DOS_BLOCKS };

// The segments v2 keeps longer than the original's allocations. The original's levels fit their blocks; the console
// pack's do not: its tile graphics run to FF00h bytes (the block is 8B80h), a tile map to 36B0h (3130h), a scene's
// sprite banks to 7FF7h (7000h) — and a packed record's stream, which is all literals, may be longer than what the
// FS block has behind FS:1000h (the archive's streams fit: the original refuses B080h bytes and more, loc_1098E).
// v2's buffers hold them: a load that ends behind such a block's own bytes, inside v2's buffer of it, makes the
// block that long — up to that offset a far address of the segment is the buffer's byte, behind it the original's
// neighbours (the next allocation's control block and so on), as it is from the block's own end when the load
// fits. With the original's data every address is the original's.
//   sprite_loaded_end    the sprite segment: the offset behind the last byte of the level's sprite banks
//                        (sub_1167A fills the segment from 0)
//   tilegfx_loaded_end   the tile graphics segment: behind the level's tile set (sub_11204, 1225h)
//   tilemap_loaded_end   the tile map segment: behind the level's map (1240h)
//   fs_stream_end        the FS segment: behind a packed record's stream while the record is decompressed;
//                        0 outside such a load — the stream is the load's own
//   fs_loaded_end        the FS segment: behind the render map of the level (sub_173C7), eight bytes a cell of its map
// All but the stream's travel with the state image. A loader sets its segment's offset to 0 before it loads; the
// chunk reader raises it for the bytes it is about to store (v2_far_loading).

// The level's segments as v2 keeps them — the original's DOS allocations, each in a buffer of its own — and what
// v2 keeps about them. A part of the engine (engine/engine.h): a function reaches it through its state,
// g.eng.mem.fs. Plain data, zero when made.
struct V2FarMemory {
    uint8_t tilemap[V2_TILEMAP_SHADOW_SIZE];
    uint8_t tilegfx[V2_TILEGFX_SHADOW_SIZE];
    uint8_t animdata[V2_ANIMDATA_SHADOW_SIZE];
    uint8_t gs[V2_GS_SHADOW_SIZE];
    uint8_t gs_tiledata[V2_GS_TILEDATA_SIZE];
    uint8_t sound[V2_SOUND_SHADOW_SIZE];
    uint8_t chunk[V2_CHUNK_SHADOW_SIZE];
    uint8_t fs[V2_FS_SHADOW_SIZE];
    uint8_t sprite[V2_SPRITE_SHADOW_SIZE];
    // a loader has filled the segment (the game build's passes and probes ask before they read one)
    bool animdata_valid, gs_valid, chunk_valid, fs_valid;
    uint32_t sprite_base;    // the linear address the sprite buffer starts at: the sprite segment << 4
    uint32_t sprite_loaded_end, tilegfx_loaded_end, tilemap_loaded_end, fs_stream_end, fs_loaded_end;   // (above)
    // the control block of each allocation once a far store has reached it (memory.cpp v2_dos_mcb)
    uint8_t mcb[V2_DOS_BLOCKS][16];
    bool    mcb_stored[V2_DOS_BLOCKS];
    // The allocations as DOS handed them out: the segment of each and its size in bytes, 0 bytes = not made. The
    // words of the DS that hold the segments are the game's — a script can store into one — and the blocks stay
    // where they are (v2_far_allocated, v2_far_blocks_from_words below).
    uint16_t block_seg[V2_DOS_BLOCKS];
    uint32_t block_bytes[V2_DOS_BLOCKS];
    // The 8086's FS as it stands between the original's routines: sub_173C7 loads it from ds:2E69h at a level's start
    // (73E9h, 7453h), and whoever addresses the render map after that — sub_13FC2, sub_1406D, sub_16DC1, sub_16DD9, the
    // drawing passes of 0E25h — takes it as it is.
    uint16_t reg_fs;
    // the game build: the paragraphs DOS has handed out so far, the control blocks' with them (v2_alloc_recorded_10d9f)
    uint16_t dos_paragraphs;
};

// The game's engine's segments, for what has no state at hand: the function tests' runners, the verification.
uint8_t* v2_vm_get_shadow_tilemap();
uint8_t* v2_vm_get_shadow_tilegfx();
// V2 VM shadow animation data (ds:0x2E67)
uint8_t* v2_vm_get_shadow_animdata();
// V2 VM shadow GS segment (ds:0x2E61, tile masks)
uint8_t* v2_vm_get_shadow_gs();
// V2 VM shadow chunk buffer (ds:0x2E77)
uint8_t* v2_vm_get_shadow_chunk();
// V2 VM shadow GS tile data segment (ds:0x2E5D): the per-tile lookup data sub_173c7 builds FS from
uint8_t* v2_vm_get_shadow_gs_tiledata();

// Called from asm.cpp's INT 21h/48h handler after each successful DosMemAlloc: the returned segment and the 16-byte
// MCB header DOS wrote before it (replayed into the shadow buffers, so the comparisons see no MCB diffs).
void v2_record_alloc(uint16_t seg, const uint8_t* mcb_ptr);

// The game's memory as the 8086 addresses it. A far address is a segment and a 16-bit offset: the offset wraps at
// 64K, and the byte it names lies wherever the original's memory has it — inside the allocation the segment belongs
// to, or, past that allocation's end, in what DOS laid behind it: the 16-byte control block of the next allocation,
// then that allocation's own bytes, and so on. v2 keeps every allocation in a buffer of its own (V2FarMemory above),
// so such an address is found by walking them in the order the original allocates them (memory.cpp has the
// list). The allocation a segment belongs to is the one it is the segment of, as DOS handed it out, and, for a
// segment that is none's, the one whose paragraphs it lies in (a normalized pointer); the original's allocations do
// not overlap, so the two never disagree there. The offset may leave the allocation — a stream that starts at [si-1]
// with si = 0 starts at offset FFFFh. An address that is no allocation's is the program's: its data segment is the
// state's own (V2_SEG_DATA), what lies in front of it the image's; what lies behind it — the stack, the free
// memory — is not modelled.
//   v2_far_run    where the byte at seg:off is, and how many bytes from there (one or more) lie in the same buffer
//                 before the offset wraps — the step of a byte cursor (V2FarCursor). write: the caller stores there;
//                 nullptr then for a byte of the data segment, which the state stores itself (v2_far_put).
//                 An address outside everything v2 models gives a byte that reads 0 and keeps no store, and is
//                 reported.
//   v2_far_get    the byte at seg:off.
//   v2_far_get16  the word at seg:off as the original's side reads it: the byte there and the next byte of memory —
//                 at offset FFFFh that is the first byte past the 64K, not offset 0 (src/runtime/asm_16.h raddr_
//                 gives one address, the word is read through it).
//   v2_far_read   n bytes from seg:off, each at (uint16_t)(off + i): in place when they lie in one buffer and do
//                 not wrap, else gathered into scratch (n bytes); returns where they are.
//   v2_far_put    a byte stored at seg:off.
//   v2_far_put16  a word stored at seg:off as the original's MOV [seg:off], reg stores it: the low byte there, the
//                 high byte in the next byte of memory — at offset FFFFh the first byte past the 64K, like the
//                 read of v2_far_get16.
// The memory is the engine's of the state they are given.
uint8_t* v2_far_run(uint16_t seg, uint16_t off, uint32_t* run, bool write, const GameState& g);
uint8_t v2_far_get(uint16_t seg, uint16_t off, const GameState& g);
uint16_t v2_far_get16(uint16_t seg, uint16_t off, const GameState& g);
const uint8_t* v2_far_read(uint16_t seg, uint16_t off, uint32_t n, uint8_t* scratch, const GameState& g);
void v2_far_put(uint16_t seg, uint16_t off, uint8_t v, const GameState& g);
void v2_far_put16(uint16_t seg, uint16_t off, uint16_t v, const GameState& g);
// Where the blocks lie. The allocator's mirror says it of each it makes (paragraphs as the original asks for them);
// a world that was not allocated here — a state image written before the blocks travelled with it, a unit's case —
// has them where the DS words that hold their segments say, and FS where ds:2E69h says.
void v2_far_allocated(V2FarMemory& mem, int block, uint16_t seg, uint16_t paragraphs);
void v2_far_blocks_from_words(const GameState& g);
// A block of the original's allocations (V2_DOS_*) as the engine holds it: its bytes, where it lies and how long it is;
// nullptr — it was not allocated.
const uint8_t* v2_dos_block(const GameState& g, int block, uint16_t* seg, uint32_t* bytes);

// A segment of that memory as one function of the engine addresses it — the original's `es:[bx]`, `fs:[di]`,
// `gs:[si]` with a 16-bit offset. Inside the segment's own bytes — from its first byte to the end of its allocation,
// as v2 holds it, or of the 64K, whichever comes first — an access is the buffer's byte; behind them it is the far
// walk's (v2_far_get and the others above). The byte is the same by either way: the handle is the walk with its
// first buffer kept at hand.
// It is made where it is used and lives as long as that function: a load that makes a block longer (v2_far_loading)
// is not followed by a handle made before it.
struct V2Seg {
    const GameState* g = nullptr;   // the state whose engine's memory it is
    uint16_t seg = 0;
    uint8_t* base = nullptr;   // the bytes at offsets 0 .. own-1
    uint32_t own = 0;          // how many: at most 10000h; 0 = none at hand (every access walks)
    uint32_t held = 0;         // the same for a store: own, but 0 where the buffer is not the place for one — in the data segment,
                               // whose bytes the state stores, and in a function test on the original's memory
    V2Seg() = default;         // no segment yet: made to be assigned
    V2Seg(const GameState& g_, uint16_t seg_);
    uint8_t  byte(uint16_t off) const { return off < own ? base[off] : v2_far_get(seg, off, *g); }
    uint16_t word(uint16_t off) const { return (uint32_t)off + 1u < own ? ld16u(base + off) : v2_far_get16(seg, off, *g); }
    void     byte(uint16_t off, uint8_t v) const { if (off < held) base[off] = v; else v2_far_put(seg, off, v, *g); }
    void     word(uint16_t off, uint16_t v) const { if ((uint32_t)off + 1u < held) st16(base + off, v); else v2_far_put16(seg, off, v, *g); }
    uint8_t  operator[](uint16_t off) const { return byte(off); }
};
// A byte cursor over that memory — the original's LODSB / STOSB with si / di: the byte at seg:off, then the offset
// one further, wrapping at 64K. Reads and stores go to the buffers themselves, in the order they are made: a read
// behind a store into the same bytes sees it, as the original's does.
struct V2FarCursor {
    uint16_t seg, off;
    bool write;
    const GameState& g;
    uint8_t* at = nullptr;
    uint32_t run = 0;
    V2FarCursor(uint16_t seg_, uint16_t off_, bool write_, const GameState& g_)
        : seg(seg_), off(off_), write(write_), g(g_) {}
    // the next byte of the run at hand; false — it is the data segment's, and the cursor one that stores: it goes through the state
    bool step() {
        if (!run) at = v2_far_run(seg, off, &run, write, g);
        run--; off++;
        return at != nullptr;
    }
    uint8_t get() { return step() ? *at++ : v2_far_get(seg, (uint16_t)(off - 1), g); }
    void put(uint8_t v) { if (step()) *at++ = v; else v2_far_put(seg, (uint16_t)(off - 1), v, g); }
};
// n bytes are about to be stored from seg:off on — the first 10000h - off of them before the offset wraps: when
// the address lies in one of the four segments v2 keeps longer (above), its offset is raised to the end of that
// store.
void v2_far_loading(uint16_t seg, uint16_t off, uint32_t n, const GameState& g);

// ---------------------------------------------------------------------------------------------------------------------
// Between the engine's files
// ---------------------------------------------------------------------------------------------------------------------
extern uint16_t v2_current_ds_val;
#ifndef V2_ONLY
extern uint8_t v2_vm_shadow_ds[V2_DS_IMAGE_SIZE];   // the segment and the bytes behind it (v2_gamestate.h)
#endif
extern bool v2_replay_verify_active;
extern uint8_t * v2_vm_real_ds_ptr;
uint16_t v2_get_alloc_size_para(uint16_t seg_val);
uint16_t v2_para_advance_10e85(uint16_t es_in, uint16_t di_in);   // sub_10e85: es behind a load that ended at es:di
constexpr uint16_t V2_DOS_FREE = 0x343A;   // the first paragraph behind the program: the first control block is there
uint16_t v2_alloc_recorded_10d9f(GameState& g, uint16_t paragraphs);
void v2_alloc_segments_12ab8(GameState& g);
