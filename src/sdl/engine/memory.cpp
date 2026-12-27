// memory.cpp — the engine's memory: the shadow DS and the level's segments, the segment resolver, the replay of the
// original's DOS allocations.
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include "engine/memory.h"
#include "engine/engine.h"
#include "app/log.h"
#include "debug/probes.h"
#include "app/lvx.h"
#include "engine/fntest.h"
#include "engine/resources.h"
#include "engine/sound.h"
#include "v2_ail.h"   // the driver's timbre cache: the last of the original's allocations (v2_far_run)
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_render_funcs.h"
#include "engine/words.h"

uint16_t v2_current_ds_val; // DS segment value for rendering calls

// ============================================================================
// V2 VM shadow state — complete copy of DS region used by animation VM.
// Copied from real DS at frame start. VM reads/writes operate on shadow.
// This ensures v2 VM is fully independent from the original VM.
// ============================================================================

// Shadow of DS segment (animation table + globals).
// Covers ds:0x0000 to ds:0x1C00 — all animation fields + globals.
// V2_VM_SHADOW_SIZE (0x10000, the full 64KB DS segment) is defined in engine/memory.h. The image is the segment
// and the bytes a state keeps behind it (v2_gamestate.h, V2_DS_IMAGE_SIZE): zero, as the game starts with them.
// The image is test mode's: there the game's state stands over it, the carrier is bound to it (v2_startup) and
// the verification compares it with the original's DS. The game build has no image: the game's state is the
// carrier's fields themselves.
// (The game's engine, which the game's state names — g_game.eng — is defined in engine/engine.cpp with its parts.)
#ifdef V2_ONLY
GameState g_game{g_gs_evac};         // the game's state (v2_gamestate.h): its fields — what the engine's functions take
#else
uint8_t v2_vm_shadow_ds[V2_DS_IMAGE_SIZE];
GameState g_game{v2_vm_shadow_ds};   // the game's state over it (v2_gamestate.h): what the engine's functions take
#endif
// (The level's segments are the engine's V2FarMemory, engine/memory.h. Of them the FS segment — the render tilemap
// (ds:0x2E69), built from ES (tilemap) + GS (tile masks) by sub_173c7 and used by the original's VGA rendering
// (sub_16dd9) — is one v2's own rendering does not read from; it is maintained for state consistency.)

bool v2_replay_verify_active = false; // when true, resolve_segment uses real memory

// ============================================================================
// V2 Segment Resolver — maps segment:offset to shadow buffer pointers.
// In standalone mode, segment values are fake (assigned by v2_alloc_segments_12ab8).
// This function maps them to the correct shadow buffer + offset.
// ============================================================================
// fn-test hook (wave A, cmd14 unit): the anim decompressor writes through
// [slot+0x94D]/[0x B4D] segment fields; when a unit points them at the game
// DS segment, the oracle writes into its own DS image (compared byte-for-
// byte), and v2 must write into ITS scratch DS — not the m2c fallback zone
// (which is the oracle's restored image). Zero = off.
uint16_t v2_fntest_ds_seg_override = 0;
uint8_t* v2_fntest_ds_seg_ptr = nullptr;

uint8_t* v2_resolve_segment(uint16_t seg, const GameState& g) {
    if (v2_fntest_ds_seg_override && seg == v2_fntest_ds_seg_override && v2_fntest_ds_seg_ptr)
        return v2_fntest_ds_seg_ptr;
    if (v2_replay_verify_active && v2_m2c_base) {
        return v2_m2c_base + (uint32_t)seg * 16;
    }
    V2FarMemory& mem = g.eng.mem;
    // Check each shadow segment by comparing with stored DS value.
    // ORDER MATTERS: narrow ranges first, wide ranges last.
    // Sprite segment: range [base .. base + 0x700 paragraphs]
    uint16_t sprite_base = g.seg_sprite();
    if (sprite_base && seg >= sprite_base && seg < (uint16_t)(sprite_base + 0x700)) {
        return mem.sprite + (uint32_t)(seg - sprite_base) * 16;
    }
    // Exact segment matches
    if (seg == g.seg_tilegfx()) return mem.tilegfx;
    if (seg == g.seg_gs()) return mem.gs;
    if (seg == g.seg_tiledata()) return mem.gs_tiledata;
    if (seg == g.seg_tilemap()) return mem.tilemap;
    if (seg == g.seg_fs()) return mem.fs;
    if (seg == g.seg_anim()) return mem.animdata;
    // Sound buffer alias: 0xE47-paragraph buffer at ds:0x992C contains chunks 1+2+3 (orig
    // sub_111f8). Any seg in [base, base+0xE47) maps to offset within shadow_sound.
    // Covers ds:0x2E6F (chunk 2 start), ds:0x2E6D (chunk 3 start), ds:0x2E6B (after).
    {
        uint16_t snd_base = g.seg_sound_base();
        if (snd_base && seg >= snd_base && seg < (uint16_t)(snd_base + 0xE47)) {
            return mem.sound + (uint32_t)(seg - snd_base) * 16;
        }
    }
    if (seg == g.seg_sound()) return mem.sound;
    // Animdata: range [base .. base + 0xC00 paragraphs] (for normalized pointers)
    uint16_t anim_base = g.seg_anim();
    if (anim_base && seg >= anim_base && seg < (uint16_t)(anim_base + 0xC00)) {
        return mem.animdata + (uint32_t)(seg - anim_base) * 16;
    }
    // Chunk buffer: range [base .. base + 0x2ABA paragraphs] — LAST (widest range)
    uint16_t chunk_base = g.seg_chunk();
    if (chunk_base && seg >= chunk_base && seg < (uint16_t)(chunk_base + 0x2ABA)) {
        static int chunk_dbg = 0;
        if (chunk_dbg < 3) {
            chunk_dbg++;
            v2_log_out(Log::Memory, "V2-RESOLVE-CHUNK: seg=0x%04X chunk_base=0x%04X off=0x%X\n",
                   seg, chunk_base, (uint32_t)(seg - chunk_base) * 16);
        }
        return mem.chunk + (uint32_t)(seg - chunk_base) * 16;
    }
    // Fallback to original emulated memory if available
    if (v2_m2c_base) {
#ifdef V2_ONLY
        // V2_ONLY: the fallback lands in the static-EXE snapshot buffer.
        // Static addresses (< 0x29F00: seg001 text, CS tables) are valid data;
        // a DYNAMIC segment here means the shadow resolve failed and the
        // caller reads zeros — make that visible instead of silent.
        if ((uint32_t)seg * 16 >= V2_EXE_STATIC_SIZE) {
            static int fb_dyn = 0;
            if (fb_dyn < 10) {
                fb_dyn++;
                v2_log_out(Log::Memory, "V2-RESOLVE-FALLBACK(V2_ONLY): dynamic seg 0x%04X not in "
                       "shadow tables — returning snapshot zeros [%d/10]\n", seg, fb_dyn);
            }
        }
#endif
        return v2_m2c_base + (uint32_t)seg * 16;
    }
    v2_log_out(Log::Memory, "V2-RESOLVE: unknown segment 0x%04X!\n", seg);
    return nullptr;
}
uint8_t* v2_vm_real_ds_ptr = nullptr; // for verification — set by init_shadow_early

// ============================================================================
// The game's memory as the 8086 addresses it (v2_far_run and the readers built on it, engine/memory.h).
//
// The original makes ten allocations, all at start-up, none freed before its quit to DOS (loc_10E35): nine in
// sub_12AB8 (INT 21h/48h through sub_10D9F, eips 2ABBh..2B62h) and the sound driver's timbre cache in the driver's
// init (sub_10D96, eip 7612h: (size >> 4) + 1 paragraphs, the size the driver's fn99 returned to ds:9942h). DOS
// carves them one after another out of the free memory behind the program (shrunk to its own size at 2956h, INT
// 21h/4Ah), each behind its 16-byte memory control block, so in the original's memory they lie in this order:
//
//     tile graphics | GS masks | GS tile data | tile map | FS | sprites | sound arena | chunk buffer | animation data
//     | timbre cache
//
// (the sound arena only with the sound on — sub_12AB8 skips it when both mute words carry bit 15). A far address is
// resolved by walking that chain: the block the segment lies in, then for every block's worth the offset is past its
// end the control block and the bytes of the next. The segment values themselves do not matter — test mode replays
// the original's, the game build numbers its own without the control blocks' paragraphs — only the order and the
// sizes do. The engine remembers each block as its allocation gave it (V2FarMemory::block_seg, block_bytes).
//
// The control block of an allocation, as the original's side writes it (src/runtime/memmgr.cpp DosMemAlloc): 4Dh,
// owner 0001h, the size in paragraphs, eleven zero bytes. test mode checks every recorded one against that
// (v2_record_alloc), and after the init compares the walk around every allocation's end with the original's own
// memory (verify/ds_verify.cpp v2_vm_verify_far_seams). A store into a control block stays (the engine's mem.mcb): the
// original's heap is corrupt from there on, which only its exit finds out — v2 keeps the bytes for whoever reads
// them back.
//
// What is not modelled reads as 0 and says so: the memory behind the last allocation (free DOS memory — whatever the
// machine left there). (The driver at the head of the sound arena runs in place, its variables with it: v2_ail_boot.)
//
// Four of the blocks v2 keeps longer than the original allocates them, where a load of the console pack needs it
// (engine/memory.h: the tile graphics, the tile map, the sprites, the FS window of a packed stream): such a block's
// own bytes reach as far as the load that passed its end, and the walk into the neighbours starts behind them.
// ============================================================================
namespace {
struct V2DosBlock {
    uint16_t seg_at;                // the DS word holding the block's segment
    uint16_t paragraphs;            // the size the original asks for; 0 = the timbre cache, sized by ds:9942h
    uint8_t* (*buf)(V2FarMemory&);  // v2's buffer of the block in an engine's memory
};
const V2DosBlock g_dos_blocks[V2_DOS_BLOCKS] = {
    { DS_SEG_TILEGFX,    0x8B8,  [](V2FarMemory& m) -> uint8_t* { return m.tilegfx; }     },   // 2ABBh
    { DS_SEG_GS,         0x200,  [](V2FarMemory& m) -> uint8_t* { return m.gs; }          },   // 2AC4h
    { DS_SEG_TILEDATA,   0x360,  [](V2FarMemory& m) -> uint8_t* { return m.gs_tiledata; } },   // 2ACDh
    { DS_SEG_TILEMAP,    0x313,  [](V2FarMemory& m) -> uint8_t* { return m.tilemap; }     },   // 2AD6h
    { DS_SEG_FS,         0xC08,  [](V2FarMemory& m) -> uint8_t* { return m.fs; }          },   // 2ADFh
    { DS_SEG_SPRITE,     0x700,  [](V2FarMemory& m) -> uint8_t* { return m.sprite; }      },   // 2AE8h
    { DS_SEG_SOUND_BASE, 0xE47,  [](V2FarMemory& m) -> uint8_t* { return m.sound; }       },   // 2AFDh (sound on)
    { DS_SEG_CHUNK,      0x2ABA, [](V2FarMemory& m) -> uint8_t* { return m.chunk; }       },   // 2B4Ah
    { DS_SEG_ANIM,       0xC00,  [](V2FarMemory& m) -> uint8_t* { return m.animdata; }    },   // 2B62h
    { DS_XMI_BUF_PTR,    0,      nullptr                                                   },   // 7612h: the timbre cache (v2_ail_cache_of: the state's sound world's)
};
// every buffer holds its block whole
static_assert(0x8B8 * 16 <= V2_TILEGFX_SHADOW_SIZE && 0x200 * 16 <= V2_GS_SHADOW_SIZE && 0x360 * 16 <= V2_GS_TILEDATA_SIZE &&
              0x313 * 16 <= V2_TILEMAP_SHADOW_SIZE && 0xC08 * 16 <= V2_FS_SHADOW_SIZE && 0x700 * 16 <= V2_SPRITE_SHADOW_SIZE &&
              0xE47 * 16 <= V2_SOUND_SHADOW_SIZE && 0x2ABA * 16 <= V2_CHUNK_SHADOW_SIZE && 0xC00 * 16 <= V2_ANIMDATA_SHADOW_SIZE,
              "a shadow buffer is smaller than the original's allocation");
// a block's segment and size in bytes as the words of the DS have them; 0 bytes = not allocated
uint32_t v2_dos_block_by_words(int b, const GameState& g, uint16_t* seg) {
    const V2DosBlock& k = g_dos_blocks[b];
    *seg = g.word(k.seg_at);
    if (*seg == 0) return 0;
    if (b != V2_DOS_CACHE) return (uint32_t)k.paragraphs * 16u;
    const uint16_t size = g.word(DS_SOUND_FIELD_942);          // the driver's cache size (fn99)
    return size ? ((uint32_t)(size >> 4) + 1u) * 16u : 0;                       // sub_10D96: shr bx,4 / inc bx
}
// The allocation a segment belongs to (engine/memory.h): the one it is the segment of, else the one whose paragraphs
// it lies in — or whose end it names: the paragraph behind a block's last is the next block's control block, sixteen
// bytes past the block for the walk. (The game build's numbers have no paragraph for a control block: there the one
// behind a block is the next block's own segment, which the first test finds.) -1 = none; else its segment and its
// size in bytes.
int v2_dos_block_of(uint16_t seg, const V2FarMemory& mem, uint16_t* base, uint32_t* bytes) {
    int in = -1; uint16_t in_base = 0; uint32_t in_bytes = 0;
    for (int i = 0; i < V2_DOS_BLOCKS; i++) {
        const uint16_t s0 = mem.block_seg[i]; const uint32_t n = mem.block_bytes[i];
        if (!n) continue;
        if (seg == s0) { *base = s0; *bytes = n; return i; }
        if (in < 0 && seg >= s0 && (uint32_t)(seg - s0) * 16u <= n) { in = i; in_base = s0; in_bytes = n; }
    }
    if (in >= 0) { *base = in_base; *bytes = in_bytes; }
    return in;
}
// A block v2 keeps longer than the original's allocation (engine/memory.h): the word of where its load ends, and
// the size of v2's buffer of it. No word = the block is the original's size.
struct V2DosExtent { uint32_t* end; uint32_t room; };
V2DosExtent v2_dos_extent(V2FarMemory& mem, int b) {
    switch (b) {
        case V2_DOS_TILEGFX: return { &mem.tilegfx_loaded_end, V2_TILEGFX_SHADOW_SIZE };
        case V2_DOS_TILEMAP: return { &mem.tilemap_loaded_end, V2_TILEMAP_SHADOW_SIZE };
        case V2_DOS_FS:      return { &mem.fs_stream_end,      V2_FS_SHADOW_SIZE };
        case V2_DOS_SPRITE:  return { &mem.sprite_loaded_end,  V2_SPRITE_SHADOW_SIZE };
        default:             return { nullptr, 0 };
    }
}
// the control block of block b, an allocation of that many bytes: as the original's side writes it, or as a far
// store left it (the engine's memory keeps a stored one: mem.mcb)
uint8_t* v2_dos_mcb(V2FarMemory& mem, int b, uint32_t bytes, bool write) {
    if (mem.mcb_stored[b]) return mem.mcb[b];
    static thread_local uint8_t fresh[V2_DOS_BLOCKS][16];                       // a reader's copy: nothing shared is touched
    uint8_t* mcb = write ? mem.mcb[b] : fresh[b];
    const uint16_t paragraphs = (uint16_t)(bytes >> 4);
    memset(mcb, 0, 16);
    mcb[0] = 0x4D; mcb[1] = 0x01;
    mcb[3] = (uint8_t)paragraphs; mcb[4] = (uint8_t)(paragraphs >> 8);
    if (write) mem.mcb_stored[b] = true;
    return mcb;
}
#ifndef V2_ONLY
// What a mirror has stored into the original's memory (engine/fntest.h FtOnOriginal), the bytes that stood there.
struct FarUndo { uint8_t* at; uint8_t was; };
std::vector<FarUndo> g_far_undo;
#endif
// The byte at seg:off (off = 10000h: the byte behind the segment's 64K, for the high byte of a word at FFFFh); run =
// how many bytes from there lie in the same buffer. nullptr = not modelled. control (where asked for): the byte is one
// of a control block's — a buffer that a reader gets as a copy (v2_dos_mcb).
uint8_t* v2_far_locate(uint16_t seg, uint32_t off, const GameState& g, uint32_t* run, bool write, bool* control = nullptr) {
    if (control) *control = false;
    if (v2_fntest_ds_seg_override && seg == v2_fntest_ds_seg_override && v2_fntest_ds_seg_ptr) {
        // the unit's scratch DS: an image of a state — the segment and the bytes a state keeps behind it, where the
        // high byte of a word at FFFFh lies (v2_gamestate.h, V2_DS_IMAGE_SIZE); nothing behind those
        if (off >= V2_DS_IMAGE_SIZE) return nullptr;
        *run = (off < 0x10000u ? 0x10000u : (uint32_t)V2_DS_IMAGE_SIZE) - off;
        return v2_fntest_ds_seg_ptr + off;
    }
    if (v2_replay_verify_active && v2_m2c_base) {                               // the replay runs on the original's own memory
        *run = off < 0x10000u ? 0x10000u - off : 1;
        uint8_t* const p = v2_m2c_base + (uint32_t)seg * 16u + off;
#ifndef V2_ONLY
        if (write) { g_far_undo.push_back({p, *p}); *run = 1; }                 // each byte stored is noted, to be taken back
#endif
        return p;
    }
    V2FarMemory& mem = g.eng.mem;
    uint16_t base = 0; uint32_t bytes = 0;
    int b = v2_dos_block_of(seg, mem, &base, &bytes);
    if (b < 0) {
        // not one of the allocations: the program's own image — v2_resolve_segment's last resort, the original's
        // flat memory in test mode, the static image of the executable in the game build (1 MB)
        if (!v2_m2c_base) return nullptr;
        const uint32_t lin = (uint32_t)seg * 16u + off;
#ifdef V2_ONLY
        if (lin >= 0x100000u) return nullptr;
        *run = 0x100000u - lin;
#else
        *run = 0x10000u;
#endif
        return v2_m2c_base + lin;
    }
    uint32_t x = (uint32_t)(seg - base) * 16u + off;
    for (;;) {
        uint8_t* buf = g_dos_blocks[b].buf ? g_dos_blocks[b].buf(mem) : nullptr; uint32_t held = bytes;
        if (const V2DosExtent ext = v2_dos_extent(mem, b); ext.end) {           // a segment v2 keeps longer holds what was loaded
            const uint32_t loaded = *ext.end < ext.room ? *ext.end : ext.room;
            if (loaded > held) held = loaded;
            if (b == V2_DOS_FS && mem.fs_loaded_end > held) held = mem.fs_loaded_end;   // the level's render map (sub_173C7)
        } else if (b == V2_DOS_CACHE) {
            buf = v2_ail_cache_of(g);
        }
        if (x < held) { *run = held - x; return buf + x; }
        x -= bytes;                                                             // past the block as DOS sized it
        int nb = -1; uint32_t nbytes = 0;
        for (int i = b + 1; i < V2_DOS_BLOCKS && nb < 0; i++) { nbytes = mem.block_bytes[i]; if (nbytes) nb = i; }
        if (nb < 0) return nullptr;                                             // behind the last allocation
        if (x < 16) { *run = 16 - x; if (control) *control = true; return v2_dos_mcb(mem, nb, nbytes, write) + x; }
        x -= 16;
        b = nb; bytes = nbytes;
    }
}
}  // namespace

void v2_far_allocated(V2FarMemory& mem, int block, uint16_t seg, uint16_t paragraphs) {
    mem.block_seg[block] = seg;
    mem.block_bytes[block] = seg ? (uint32_t)paragraphs * 16u : 0;
}

void v2_far_blocks_from_words(const GameState& g) {
    V2FarMemory& mem = g.eng.mem;
    for (int b = 0; b < V2_DOS_BLOCKS; b++) mem.block_bytes[b] = v2_dos_block_by_words(b, g, &mem.block_seg[b]);
    mem.reg_fs = g.seg_fs();
}

void v2_far_loading(uint16_t seg, uint16_t off, uint32_t n, const GameState& g) {
    if (v2_fntest_ds_seg_override && seg == v2_fntest_ds_seg_override && v2_fntest_ds_seg_ptr) return;   // a unit's scratch DS
    if (v2_replay_verify_active && v2_m2c_base) return;                         // the original's own memory
    uint16_t base = 0; uint32_t bytes = 0;
    const int b = v2_dos_block_of(seg, g.eng.mem, &base, &bytes);
    if (b < 0) return;
    const V2DosExtent ext = v2_dos_extent(g.eng.mem, b);
    if (!ext.end) return;
    const uint32_t x = (uint32_t)(seg - base) * 16u + off;
    const uint32_t to_wrap = 0x10000u - off;                                    // the offset wraps behind FFFFh
    const uint32_t stop = x + (n < to_wrap ? n : to_wrap);
    if (stop > *ext.end) *ext.end = stop;
}

// an address v2 does not model: a byte that reads 0 and keeps no store
static uint8_t* v2_far_nowhere(uint16_t seg, uint32_t off) {
    static int said = 0;
    if (said < 10) { said++; v2_log(Log::Memory, "V2-FAR: %04X:%04X lies outside the memory v2 models — it reads as 0, a store there is lost [%d/10]\n", seg, off, said); }
    static thread_local uint8_t nowhere;
    nowhere = 0;
    return &nowhere;
}

uint8_t* v2_far_run(uint16_t seg, uint16_t off, uint32_t* run, bool write, const GameState& g) {
    uint32_t in_buffer = 0;
    uint8_t* p = v2_far_locate(seg, off, g, &in_buffer, write);
    if (!p) { *run = 1; return v2_far_nowhere(seg, off); }
    const uint32_t to_wrap = 0x10000u - off;                                   // the offset wraps behind FFFFh
    *run = in_buffer < to_wrap ? in_buffer : to_wrap;
    return p;
}

uint8_t v2_far_get(uint16_t seg, uint16_t off, const GameState& g) {
    uint32_t run = 0;
    return *v2_far_run(seg, off, &run, false, g);
}

uint16_t v2_far_get16(uint16_t seg, uint16_t off, const GameState& g) {
    uint32_t run = 0;
    const uint8_t* hi = v2_far_locate(seg, (uint32_t)off + 1u, g, &run, false);
    if (!hi) hi = v2_far_nowhere(seg, (uint32_t)off + 1u);
    return (uint16_t)(v2_far_get(seg, off, g) | (*hi << 8));
}

void v2_far_put(uint16_t seg, uint16_t off, uint8_t v, const GameState& g) {
    uint32_t run = 0;
    *v2_far_run(seg, off, &run, true, g) = v;
}

void v2_far_put16(uint16_t seg, uint16_t off, uint16_t v, const GameState& g) {
    uint32_t run = 0;
    *v2_far_run(seg, off, &run, true, g) = (uint8_t)v;
    uint8_t* hi = v2_far_locate(seg, (uint32_t)off + 1u, g, &run, true);
    if (!hi) hi = v2_far_nowhere(seg, (uint32_t)off + 1u);
    *hi = (uint8_t)(v >> 8);
}

// The handle of a segment (engine/memory.h): the walk's first buffer from the segment's offset 0 on, unless that
// byte is a control block's — a reader's copy of one is no place to store into, so such a segment keeps nothing
// at hand and walks at every access.
V2Seg::V2Seg(const GameState& g_, uint16_t seg_) : g(&g_), seg(seg_) {
    uint32_t run = 0; bool control = false;
    uint8_t* p = v2_far_locate(seg, 0, g_, &run, false, &control);
    if (p && !control) { base = p; own = run < 0x10000u ? run : 0x10000u; }
    held = v2_replay_verify_active ? 0 : own;                                  // on the original's memory every store is the walk's, which notes it
}

const uint8_t* v2_far_read(uint16_t seg, uint16_t off, uint32_t n, uint8_t* scratch, const GameState& g) {
    uint32_t run = 0;
    const uint8_t* p = v2_far_run(seg, off, &run, false, g);
    if (run >= n) return p;                                                    // one buffer, no wrap: in place
    for (uint32_t done = 0; done < n; ) {
        if (done) p = v2_far_run(seg, (uint16_t)(off + done), &run, false, g);
        const uint32_t take = run < n - done ? run : n - done;
        memcpy(scratch + done, p, take);
        done += take;
    }
    return scratch;
}

// sub_12ab8: segment allocation + initial data load.
// Original: 9× sub_10d9f (DOS INT 21h/48h = alloc memory), then chunk decompressions.
// For v2: shadow buffers already allocated. Write segment addresses to DS, load chunks.
// DosMemAlloc replay: original records results, v2 replays them in order.
struct V2McbSnap {
    uint16_t alloc_seg;     // segment returned by DosMemAlloc (data segment)
    uint16_t size_para;     // m_size from MCB (block size in 16-byte paragraphs)
    uint8_t  mcb_bytes[16]; // MCB header bytes at linear ((seg-1)*16)..((seg-1)*16+15)
};
static uint16_t v2_alloc_record[64];
static V2McbSnap v2_mcb_snaps[64];
static int v2_alloc_record_count = 0;
static int v2_mcb_snap_count = 0;
static int v2_alloc_replay_idx = 0;

// Called from asm.cpp INT 21h/48h handler after each successful DosMemAlloc.
// Records both the returned data segment AND the 16-byte MCB header that DOS
// just wrote at (seg-1)*16. v2 replays MCB into shadow buffers via
// v2_apply_mcb_snapshots() so DS-comparison sees no spurious diffs from MCBs
// that alias into shadow GS_tiledata / FS / tilemap regions.
void v2_record_alloc(uint16_t seg, const uint8_t* mcb_ptr) {
    if (v2_alloc_record_count < 64) {
        v2_alloc_record[v2_alloc_record_count++] = seg;
    }
    if (v2_mcb_snap_count < 64 && mcb_ptr) {
        v2_mcb_snaps[v2_mcb_snap_count].alloc_seg = seg;
        // MCB layout (DOS): byte m_type, word m_psp, word m_size, ... — size at offset 3.
        // Use memcpy to avoid unaligned-read UB on aarch64 (offset 3 is odd).
        uint16_t sz_para;
        memcpy(&sz_para, mcb_ptr + 3, sizeof(sz_para));
        v2_mcb_snaps[v2_mcb_snap_count].size_para = sz_para;
        memcpy(v2_mcb_snaps[v2_mcb_snap_count].mcb_bytes, mcb_ptr, 16);
        v2_mcb_snap_count++;
        // the control block v2_far_get models for an allocation: 4Dh, owner 0001h, the size, zeros
        uint8_t modelled[16] = { 0x4D, 0x01, 0x00, (uint8_t)sz_para, (uint8_t)(sz_para >> 8) };
        if (memcmp(modelled, mcb_ptr, 16) != 0)
            fprintf(stderr, "V2-MCB: the original's control block of %04X (%04X paragraphs) is not the modelled one: "
                    "%02X %02X %02X %02X %02X ...\n", seg, sz_para, mcb_ptr[0], mcb_ptr[1], mcb_ptr[2], mcb_ptr[3], mcb_ptr[4]);
    }
}

// Returns the recorded allocation size (in 16-byte paragraphs) for a given segment,
// or 0 if no allocation was recorded for that segment.
uint16_t v2_get_alloc_size_para(uint16_t seg_val) {
    for (int j = 0; j < v2_mcb_snap_count; j++)
        if (v2_mcb_snaps[j].alloc_seg == seg_val) return v2_mcb_snaps[j].size_para;
    return 0;
}

// Apply recorded MCB snapshots into v2 shadow buffers.
// Strategy: each shadow buffer X corresponds to a DosMemAlloc'd segment with a known
// size (the alloc request from v2_alloc_segments_12ab8). MCB at (alloc_seg-1)*16 falls into
// shadow Y iff (Y.seg * 16) <= mcb_lin < (Y.seg + Y.alloc_size_para) * 16.
// We derive Y.alloc_size_para from the recorded MCB's m_size field (since the alloc
// for shadow Y is one of the v2_mcb_snaps with that alloc_seg).
void v2_apply_mcb_snapshots(const GameState& g) {
    struct ShadowSeg { uint16_t ds_off; uint8_t* buf; const char* name; };
    V2FarMemory& mem = g.eng.mem;
    ShadowSeg segs[] = {
        {DS_SEG_TILEGFX, mem.tilegfx,    "tilegfx"},
        {DS_SEG_GS, mem.gs,         "gs_masks"},
        {0x2E5D, mem.gs_tiledata,"gs_tiledata"},
        {DS_SEG_TILEMAP, mem.tilemap,    "tilemap"},
        {DS_SEG_FS, mem.fs,         "fs"},
        {DS_SEG_ANIM, mem.animdata,   "animdata"},
        {0x2E6B, mem.sound,      "sound"},
    };
    auto find_alloc_size = [&](uint16_t seg_val) -> uint16_t {
        for (int j = 0; j < v2_mcb_snap_count; j++)
            if (v2_mcb_snaps[j].alloc_seg == seg_val) return v2_mcb_snaps[j].size_para;
        return 0;
    };
    for (int i = 0; i < v2_mcb_snap_count; i++) {
        uint16_t mcb_seg = (uint16_t)(v2_mcb_snaps[i].alloc_seg - 1);
        uint32_t mcb_lin = (uint32_t)mcb_seg * 16;
        for (auto& s : segs) {
            uint16_t seg_val = g.word(s.ds_off);
            if (seg_val == 0) continue;
            uint16_t size_para = find_alloc_size(seg_val);
            if (size_para == 0) continue;  // unknown size — can't bound check safely
            uint32_t base_lin = (uint32_t)seg_val * 16;
            uint32_t end_lin  = base_lin + (uint32_t)size_para * 16;
            if (mcb_lin >= base_lin && mcb_lin + 16 <= end_lin) {
                uint32_t off = mcb_lin - base_lin;
                memcpy(s.buf + off, v2_mcb_snaps[i].mcb_bytes, 16);
                v2_log(Log::Memory, "V2-MCB-APPLY: alloc_seg=%04X(size=%04Xpara) mcb_seg=%04X → shadow_%s[0x%04X..+15]\n",
                        v2_mcb_snaps[i].alloc_seg, v2_mcb_snaps[i].size_para,
                        mcb_seg, s.name, (uint16_t)off);
                break;
            }
        }
    }
}

// v2 wrapper: returns next recorded allocation result.
// B4 verify: cross-check v2's requested paragraphs vs orig's recorded MCB size.
// Catches regressions in alloc-size constants (sub_12ab8 chunks, sound init etc.)
// that would let v2 silently get a smaller-than-expected segment → overflow on write.
uint16_t v2_alloc_recorded_10d9f(GameState& g, uint16_t paragraphs) {
    if (v2_alloc_replay_idx < v2_alloc_record_count) {
        uint16_t seg = v2_alloc_record[v2_alloc_replay_idx++];
        uint16_t orig_size = v2_get_alloc_size_para(seg);
        if (orig_size != 0 && orig_size != paragraphs) {
            static int _logged = 0;
            if (_logged++ < 10) {
                fprintf(stderr, "V2-ALLOC-SIZE-MISMATCH[idx=%d]: seg=%04X orig_size=%04Xpara v2_request=%04Xpara (delta=%+d)\n",
                    v2_alloc_replay_idx - 1, seg, orig_size, paragraphs,
                    (int)paragraphs - (int)orig_size);
            }
        }
        return seg;
    }
#ifdef V2_ONLY
    // V2_ONLY: orig didn't run, no recorded allocations. Synthesize sequential
    // segments. v2_resolve_segment uses these as keys to map seg→shadow buffer
    // (compares with shadow[0x2E5F], 0x2E69, etc). Just need NON-ZERO + UNIQUE.
    // (From 1000h on; the engine's memory counts the paragraphs it has handed out.)
    uint16_t seg = (uint16_t)(0x1000 + g.eng.mem.synth_paragraphs);
    g.eng.mem.synth_paragraphs += paragraphs;
    v2_log(Log::Memory, "V2: v2_alloc_recorded_10d9f(%04X) → synth seg=%04X\n", paragraphs, seg);
    return seg;
#else
    // Fallback: no recorded value yet (shouldn't happen if original ran first)
    (void)g;
    fprintf(stderr, "V2: v2_alloc_recorded_10d9f(%04X) — no recorded alloc available!\n", paragraphs);
    return 0;
#endif
}

void v2_alloc_segments_12ab8(GameState& g) {
    // Original: sub_10d9f(bx) = INT 21h/48h: allocate bx paragraphs, returns segment in ax.
    // v2 calls sub_10d9f (DosMemAlloc wrapper) to get the same segment addresses.
    // Uses v2_alloc_recorded_10d9f which replays allocation results recorded by original.
    // The engine's memory keeps where each block came to lie (engine/memory.h v2_far_allocated).
    auto alloc = [&g](int block, uint16_t paragraphs) {
        const uint16_t seg = v2_alloc_recorded_10d9f(g, paragraphs);
        v2_far_allocated(g.eng.mem, block, seg, paragraphs);
        return seg;
    };
    g.seg_tilegfx(alloc(V2_DOS_TILEGFX, 0x8B8));   // tilegfx
    g.seg_gs(alloc(V2_DOS_GS, 0x200));   // GS masks
    g.seg_tiledata(alloc(V2_DOS_TILEDATA, 0x360));   // GS tiledata
    g.seg_tilemap(alloc(V2_DOS_TILEMAP, 0x313));   // tilemap
    g.seg_fs(alloc(V2_DOS_FS, 0xC08));   // FS
    g.seg_sprite(alloc(V2_DOS_SPRITE, 0x700));   // sprites

    // Sound driver check: if !(ds:0x302 & ds:0x304 & 0x8000)
    // Original allocates sound driver buffer, decompresses 3 sound chunks, inits AIL.
    // For v2: AIL not used. Copy sound-related DS fields from real DS if available.
    if (!(g.music_mute() & g.sfx_mute() & 0x8000)) {
        // sub_10d9f(0xE47) → ds:0x992C (sound driver buffer base seg)
        uint16_t sound_buf_seg = alloc(V2_DOS_SOUND, 0xE47);
        g.seg_sound_base(sound_buf_seg);
        g.sound_init_92a(0);

        // Mirror orig flow (seg000:6458-6480, eips 2B09h..2B43h): allocate one buffer, decompress 3 chunks
        // sequentially with sub_10E85 normalization (es += (di>>4)+1, di=0) between.
        // shadow_sound mirrors that 0xE47-paragraph buffer; offsets 0..0xE470 contain
        // chunk1+pad+chunk2+pad+chunk3+pad. ds:0x2E6F/0x2E6D/0x2E6B point to chunk
        // boundaries (chunk2-start, chunk3-start, after-chunk3) so sub_177bb / verify
        // can resolve them via segment alias.
        // Chunk 1: 0x1C7 + ds:0x86B6 → at offset 0 (sound driver)
        uint16_t es = sound_buf_seg;                                                  // 2B09 mov es, ax / mov di, 0
        uint32_t sz = v2_read_chunk(g, (uint16_t)(0x1C7 + g.sound_card()), es, 0);    // 2B0E mov ax, 1C7h / add ax, [86B6h] / call sub_10982
        g.eng.sound.chunk_sizes[es] = sz;  // mirror orig chunk_sizes record
        es = v2_para_advance_10e85(es, (uint16_t)sz);                                 // 2B18 call sub_10E85
        g.seg_sound3(es);                                                             // 2B1B mov [2E6Fh], es
        // Chunk 2: 0x20C + ds:0x86B8 (sound bank)
        sz = v2_read_chunk(g, (uint16_t)(0x20C + g.music_card()), es, 0);             // 2B1F mov di, 0 / mov ax, 20Ch / add ax, [86B8h] / call sub_10982
        g.eng.sound.chunk_sizes[es] = sz;
        es = v2_para_advance_10e85(es, (uint16_t)sz);                                 // 2B2C call sub_10E85
        g.seg_sound2(es);                                                             // 2B2F mov [2E6Dh], es
        // Chunk 3: 0x207 + ds:0x86B8
        sz = v2_read_chunk(g, (uint16_t)(0x207 + g.music_card()), es, 0);             // 2B33 mov di, 0 / mov ax, 207h / add ax, [86B8h] / call sub_10982
        g.eng.sound.chunk_sizes[es] = sz;
        es = v2_para_advance_10e85(es, (uint16_t)sz);                                 // 2B40 call sub_10E85
        g.seg_sound(es);                                                              // 2B43 mov [2E6Bh], es
        g.eng.mem.sound_valid = true;
    }

    // sub_10d9f(0x2ABA) → ds:0x2E77 (chunk buffer)
    g.seg_chunk(alloc(V2_DOS_CHUNK, 0x2ABA));
    g.anim_init_off(0);
    g.anim_ptr_hi(g.seg_chunk());
    g.anim_ptr_lo(0);

    // sub_10d9f(0xC00) → ds:0x2E67 (animdata)
    g.seg_anim(alloc(V2_DOS_ANIM, 0xC00));
    // Decompress chunk 0x1C6 → animdata
    // ds:0x2E71 = 0x1C6 (current template chunk ID)
    g.template_chunk(0x1C6);
    { uint32_t tsz = v2_read_chunk(g, 0x1C6, g.seg_anim(), 0);    // 2B68 mov es, ax / mov di, 0 / 2B73 call sub_10982
      v2_gen_tmpl_check(g, 0x1C6, g.eng.mem.animdata, tsz); }
    g.eng.mem.animdata_valid = true;

    // Decompress chunks 4..0xE → DS (level lookup tables)
    // chunk 4 → ds:0x2E7D, chunk 5 → ds:0x317D, ..., chunk 0xE → ds:0x507D
    {
        static const struct { uint16_t chunk; uint16_t offset; } level_tables[] = {
            {4, 0x2E7D}, {5, 0x317D}, {6, 0x347D}, {7, 0x377D},
            {8, 0x3A7D}, {9, 0x3D7D}, {0xA, 0x407D}, {0xB, 0x437D},
            {0xC, 0x467D}, {0xD, 0x497D}, {0xE, 0x507D},
        };
        for (auto& t : level_tables) {
            v2_read_chunk_ds(g, t.chunk, t.offset);   // the header words 2BB4/2BBC go into the same DS (class #22)
        }
    }

    // Decompress chunk 2 → ds:0x687D (password/level select table)
    v2_read_chunk_ds(g, 2, 0x687D);                        // (class #22, as above)

    v2_probe_pwd_table(g);                                 // V2_PWD_DUMP=1: the password table as loaded

    // Post-chunk init: "STRT" marker + VGA/rendering constants
    // Original: lines 6454-6478 in seg000 (eip 0x2C12..0x2CA2)
    g.pw_chars(0, 0x53); // 'S'
    g.pw_chars(1, 0x54); // 'T'
    g.pw_chars(2, 0x52); // 'R'
    g.pw_chars(3, 0x54); // 'T'
    g.keybits_up(INPUT_UP);
    g.keybits_left(INPUT_LEFT);
    g.keybits_right(INPUT_RIGHT);
    g.keybits_kp5(INPUT_DOWN);
    g.keybits_down(INPUT_DOWN);
    g.keybits_ctrl(INPUT_PREV_VIKING);
    g.keybits_home(INPUT_PREV_VIKING);
    g.keybits_ins(INPUT_NEXT_VIKING);
    g.keybits_pgup(INPUT_NEXT_VIKING);
    g.keybits_esc(INPUT_ESC);
    g.keybits_p(INPUT_ESC);
    g.keybits_caps(INPUT_INVENTORY);
    g.keybits_tab(INPUT_INVENTORY);
    g.keybits_s(INPUT_USE);
    g.keybits_f(INPUT_ACTION);
    g.keybits_space(INPUT_ACTION);
    g.keybits_enter(INPUT_ACTION);
    g.keybits_kpplus(INPUT_ACTION);
    g.keybits_e(INPUT_ITEM);
    g.keybits_d(INPUT_ACTION_2);

    // Apply DOS MCB headers into shadow buffers — DosMemAlloc placed MCBs at
    // (alloc_seg-1)*16 in m2c flat memory, which aliases into shadow buffers
    // via raddr_(seg, off) mapping. Without this, GS-FULL/FS-FULL verify shows
    // sparse 'M'/PSP/size byte diffs that are actually DOS plumbing, not game data.
    v2_apply_mcb_snapshots(g);
}

uint8_t* v2_vm_get_shadow_gs_tiledata() { return g_engine.mem.gs_tiledata; }

// Shadow state management
// (v2_vm_real_ds_ptr is defined above; whether the first level has been loaded is the engine's world_loaded)

// sub_10e85: segment para-advance — es += (di >> 4) + 1, di = 0 (register-pure,
// no DS writes). The loaders that lay chunks one behind another call it between
// their loads (sub_116AE, sub_12AB8's sound arena) with di = where the load before
// ended; the unit diffs it against the oracle's ES-out.
uint16_t v2_para_advance_10e85(uint16_t es_in, uint16_t di_in) {
    return (uint16_t)(es_in + (di_in >> 4) + 1);
}
// Sync shadow DS from real DS for rendering. Called right before v2_draw_tiles/sprites.
// Copies all game-loop-updated fields that the renderer needs but v2 VM doesn't produce.
void v2_vm_sync_for_render() {
    // PERSISTENT shadow — NO memcpy. Renderer reads from shadow as-is.
    // Shadow DS, tilemap, tilegfx maintained by v2 game loop.
}

// Accessor for shadow DS — used by v2 renderer when V2_RENDER_FROM_SHADOW is enabled.
// (Test mode's: its verification and the translated original's hooks take the image by it.)
#ifndef V2_ONLY
uint8_t* v2_vm_get_shadow_ds() {
    return v2_vm_shadow_ds;
}
#endif

// Accessor for real DS pointer (orig m2c DS) — used by headless dump etc.
uint8_t* v2_vm_get_real_ds() {
    return v2_vm_real_ds_ptr;
}

// The game's engine's segments, for what has no state at hand (engine/memory.h): the function tests' runners, the
// verification.
uint8_t* v2_vm_get_shadow_tilemap() {
    return g_engine.mem.tilemap;
}

bool v2_vm_is_tilemap_shadow_valid() {
    return g_engine.mem.tilemap_valid;
}

uint8_t* v2_vm_get_shadow_tilegfx() {
    return g_engine.mem.tilegfx;
}

bool v2_vm_is_tilegfx_shadow_valid() {
    return g_engine.mem.tilegfx_valid;
}

uint8_t* v2_vm_get_shadow_animdata() { return g_engine.mem.animdata; }
bool v2_vm_is_animdata_shadow_valid() { return g_engine.mem.animdata_valid; }
uint8_t* v2_vm_get_shadow_gs() { return g_engine.mem.gs; }
bool v2_vm_is_gs_shadow_valid() { return g_engine.mem.gs_valid; }
uint8_t* v2_vm_get_shadow_sound() { return g_engine.mem.sound; }
bool v2_vm_is_sound_shadow_valid() { return g_engine.mem.sound_valid; }
uint8_t* v2_vm_get_shadow_chunk() { return g_engine.mem.chunk; }
bool v2_vm_is_chunk_shadow_valid() { return g_engine.mem.chunk_valid; }

uint8_t* v2_vm_get_shadow_sprite(uint32_t linear_addr) {
    const V2FarMemory& mem = g_engine.mem;
    if (!mem.sprite_active) return nullptr;
    if (linear_addr < mem.sprite_base) return nullptr;
    uint32_t off = linear_addr - mem.sprite_base;
    if (off >= V2_SPRITE_SHADOW_SIZE) return nullptr;
    return g_engine.mem.sprite + off;
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/memory.inc"
#endif
