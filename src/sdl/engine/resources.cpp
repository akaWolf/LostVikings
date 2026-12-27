// resources.cpp — the archive: DATA.DAT chunks and the LZSS decompressor.
#include <cstdint>
#include <cstring>
#include <cstdio>
#ifndef _WIN32
#include <unistd.h>    // _exit, close, syscall — some libcs pull these in transitively, Ubuntu's does not.
#endif
#include <cerrno>
#include <dirent.h>    // the archive's case-insensitive lookup (v2_open_data_dat; mingw-w64 has it too)
#include <sys/stat.h>  // a shipped directory's lookup (v2_shipped_dir)
#include <strings.h>   // strcasecmp
#include <SDL2/SDL.h>
#include "engine/resources.h"
#include "app/log.h"
#include "app/parallax.h"
#include "debug/probes.h"
#include "engine/engine.h"
#include "engine/fntest.h"
#include "engine/memory.h"
#include "engine/startup.h"
#include "engine/words.h"
#include "v2_assets.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_render_funcs.h"

// ============================================================================
// V2 Resource System — LZSS decompressor + DATA.DAT reader
// Exact replica of sub_10982 (read_chunk) and of the file half of sub_10cd8, on the game's memory as the 8086
// addresses it (engine/memory.h): the chunk's stream is read into the FS segment and decompressed where it lies,
// with the ring beside it, to es:di — a far address: the offset wraps at 64K, and what lies behind the
// destination's allocation is what the original's memory has there.
// The original's file access is INT 21h through sub_128a9 — 42h to seek, 3Fh to read — on the handle at ds:2BB2h;
// v2's is the C library's on its own handle of the archive.
// ============================================================================
// (v2's own DATA.DAT handle is the engine's archive, engine/engine.h.)

namespace {
// The handle for a reader that runs without the startup, where sub_12989 opens the archive: the fn-test's units,
// the private reads.
bool v2_archive_open(Engine& eng) {
    if (!eng.archive) eng.archive = v2_open_data_dat();
    return eng.archive != nullptr;
}
// INT 21h/42h (AL = 0) and 3Fh as the two readers use them: the handle's position is set to a 32-bit offset from
// the file's start — any: DOS does not compare it with the file's length — and up to n bytes are read from there
// into buf. Fewer than n — none at or behind the file's end — is no error to DOS: CF comes back clear with the
// count in AX, and the original tests CF alone, so what the read did not reach keeps what it held. The count in
// *got. false = the call itself failed — the original's `jc` to loc_10997 / loc_10D8E, which hands DOS's code to
// sub_10DBA in bx with the message 2CE7h: raised here with DOS's code for the C library's error.
bool v2_dos_read_at(GameState& g, uint32_t pos, uint8_t* buf, uint32_t n, uint32_t* got) {
    *got = 0;
    if (pos > 0x7FFFFFFFu) return true;                         // behind the end of any file there is (and of what the C library's long seeks to)
    if (fseek(g.eng.archive, (long)pos, SEEK_SET)) {
        v2_fatal_10dba(g, 0x2CE7, v2_dos_err_seek(errno));
        return false;
    }
    clearerr(g.eng.archive);                                   // the error flag below is this read's
    const size_t r = fread(buf, 1, n, g.eng.archive);
    const int err = errno;
    if (r < n && ferror(g.eng.archive)) {
        v2_fatal_10dba(g, 0x2CE7, v2_dos_err_read(err));
        return false;
    }
    *got = (uint32_t)r;
    return true;
}
// The dword at ds:addr — two words of the state (the table entry's offsets at ds:2BB4h / 2BB8h).
uint32_t v2_ds_dword(const GameState& g, uint16_t addr) {
    return (uint32_t)g.word(addr) | ((uint32_t)g.word((uint16_t)(addr + 2)) << 16);
}
// n bytes stored from seg:off on, each at the next offset (a block read's DS:DX buffer).
void v2_far_store(uint16_t seg, uint16_t off, const uint8_t* src, uint32_t n, const GameState& g) {
    while (n) {
        uint32_t run = 0;
        uint8_t* p = v2_far_run(seg, off, &run, true, g);
        if (run > n) run = n;
        memcpy(p, src, run);
        src += run; n -= run; off = (uint16_t)(off + run);
    }
}

// Where sub_10982's loop stores a byte — `mov es:[di], ah` / `inc di` (01A2:0A32, 0A63, 0A88 ... a pair for each
// bit of the flags byte): a far address of the original's memory, or — es = ds — the game's data segment, which
// is the state. di is 16 bits wide in both: a load that passes offset FFFFh goes on at 0 of the same segment.
struct V2ChunkToFar {
    uint16_t es, di0;
    V2FarCursor at;
    V2ChunkToFar(uint16_t es_, uint16_t di_, const GameState& g) : es(es_), di0(di_), at(es_, di_, true, g) {}
    void loading(uint32_t n) { v2_far_loading(es, di0, n, at.g); }   // a segment v2 keeps longer takes the load whole (engine/memory.h)
    void put(uint8_t v) { at.put(v); }
    uint16_t di() const { return at.off; }
};
struct V2ChunkToState {
    GameState& g;
    uint16_t off;
    void loading(uint32_t) {}
    void put(uint8_t v) { g.byte(off, v); off++; }
    uint16_t di() const { return off; }
};

// ds of the loop — the segment at [2E69h] — holds the ring at ds:0000..0FFFh. Where those 4 KB lie in one piece of
// v2's memory (the FS block: always) they are taken by their address, else byte by byte through the far model.
struct V2ChunkRing {
    uint16_t seg;
    const GameState& g;
    uint8_t* at = nullptr;
    V2ChunkRing(uint16_t seg_, const GameState& g_) : seg(seg_), g(g_) {
        uint32_t run = 0;
        uint8_t* p = v2_far_run(seg, 0, &run, true, g);
        if (run >= 0x1000) at = p;
    }
    uint8_t get(uint16_t i) const { return at ? at[i] : v2_far_get(seg, i, g); }
    void put(uint16_t i, uint8_t v) {
        if (at) { at[i] = v; return; }
        uint32_t run = 0;
        *v2_far_run(seg, i, &run, true, g) = v;
    }
};
// `add si, 2` / `mov si, [si-2]`: the word of the stream at the cursor, the cursor behind it. A word at offset
// FFFFh is the byte there and the next byte of memory, not offset 0 (v2_far_get16) — and si is 1 behind it.
uint16_t v2_chunk_stream_word(V2FarCursor& src) {
    if (src.off == 0xFFFF) {
        const uint16_t w = v2_far_get16(src.seg, 0xFFFF, src.g);
        src.off = 1; src.run = 0;
        return w;
    }
    const uint8_t lo = src.get();
    return (uint16_t)(lo | (src.get() << 8));
}

// sub_10982's decompression (01A2:0A0B..0CD5), entered with ds = the segment at [2E69h] and the stream read to
// ds:1000h: `size` is the chunk's size word (cs:word_10980). The loop stores size + 1 bytes — dx counts down from
// the size word and the loop ends when it has passed 0 (`dec dx` / `cmp dx, cs:word_10980` / `jb`: 1 byte for a
// size word of 0, 10000h for FFFFh). The stream is read where it lies and the ring is the segment's first 4 KB: a
// destination that reaches either is read back by the loop, as the original's is. Returns the bytes stored.
template <class Out>
uint32_t v2_lzss_10a0b(const GameState& g, uint16_t fs, uint16_t size, Out& out) {
    V2ChunkRing ring(fs, g);
    for (uint16_t si = 0; si < 0x1000; si++) ring.put(si, 0);   // 0A0B mov si, 0 / mov cx, 800h / loc_10A11: mov word ptr [si], 0 / add si, 2 / loop
    // si = 1000h behind that loop: the stream. (The cursor is one that stores: a reader of a control block is given
    // a copy by the far model, and this one has to read what a store of the same load left there.)
    V2FarCursor src(fs, 0x1000, true, g);
    uint16_t bx = 0;                                            // 0A1A mov bx, 0
    uint16_t dx = size;                                         // 0A1D mov dx, cs:word_10980
    uint32_t n = 0;
    if (v2_probe_lzss_on) { uint8_t first[4]; v2_probe_lzss_start(size, v2_far_read(fs, 0x1000, sizeof first, first, g)); }
    for (;;) {
        uint8_t al = src.get();                                 // loc_10A22: mov al, [si] / inc si
        for (int bit = 0; bit < 8; bit++) {                     // the eight copies of the body, loc_10A22..loc_10CD5
            const bool literal = al & 1;                        // rcr al, 1 / jnb short (the back-reference)
            al >>= 1;
            if (literal) {
                const uint8_t ah = src.get();                   // mov ah, [si] (inc si behind the test below, where the loop goes on)
                if (v2_probe_lzss_on) v2_probe_lzss_lit((uint16_t)(src.off - 0x1000), ah, out.di(), bx);   // (the trace counts the stream's bytes from its start)
                ring.put(bx, ah);                               // mov [bx], ah
                bx = (bx + 1) & 0xFFF;                          // inc bx / and bx, 0FFFh
                out.put(ah);                                    // mov es:[di], ah / inc di
                n++;
                dx--;                                           // dec dx
                if (dx >= size) return n;                       // cmp dx, cs:word_10980 / jb (goes on) / jmp loc_10989
            } else {
                const uint16_t ref = v2_chunk_stream_word(src); // add si, 2 / push si / mov si, [si-2]
                uint16_t cx = (uint16_t)(((ref & 0xF000) >> 12) + 3);   // mov cx, 0F000h / and cx, si / shr cx, 0Ch / add cx, 3
                uint16_t si = ref & 0x0FFF;                     // and si, 0FFFh
                if (v2_probe_lzss_on) v2_probe_lzss_ref((uint16_t)(src.off - 0x1000), ref, si, cx, out.di(), bx, ring.get(si));
                do {
                    const uint8_t ah = ring.get(si);            // mov ah, [si]
                    ring.put(bx, ah);                           // mov [bx], ah
                    bx = (bx + 1) & 0xFFF;                      // inc bx / and bx, 0FFFh
                    out.put(ah);                                // mov es:[di], ah / inc di
                    n++;
                    dx--;                                       // dec dx
                    if (dx >= size) return n;                   // cmp dx, cs:word_10980 / jb (goes on) / pop si / jmp loc_10989
                    si = (si + 1) & 0xFFF;                      // inc si / and si, 0FFFh
                } while (--cx);                                 // loop
            }                                                   // pop si
        }                                                       // loc_10CD5: jmp loc_10A22
    }
}

// sub_10982 (01A2:0982..0CD7): chunk ax decompressed to where `out` stores. Returns the bytes stored; 0 = none —
// chunk FFFAh (0984 cmp ax, 0FFFAh: the original returns at once), or one of the two fatal exits where the caller
// gets control back (the fn-test's isolator).
//
// Stage 5.2: with the open-asset store on (V2_ASSETS_DIR, the console pack) the chunk's record comes from there.
// The record carries what the archive's entry does — the 8 bytes of the table entry, the size word, the stream —
// and takes the same way from the size word on: the entry and the size word into the DS, the stream to FS:1000h,
// the loop. Two things are the store's own. Its streams are all literals, a ninth longer than their payload, so
// the original's limit on an entry (loc_1098E: B080h bytes with the size word, what the FS block has behind
// FS:1000h) does not hold for them: v2's FS buffer takes a stream of up to F000h bytes (the engine's mem.fs_stream_end,
// engine/memory.h), and a longer one is refused loudly. And a record that is missing falls through to the archive.
template <class Out>
uint32_t v2_chunk_10982(GameState& g, uint16_t ax, Out& out) {
    if (ax == 0xFFFA) return 0;                                 // 0984 cmp ax, 0FFFAh / 0989 mov ax, es / pop si / pop ds / retn
    if (v2_assets_on()) {
        // Record layout: [8B header][comp block] — the block is the size word and the stream.
        static uint8_t rec[0x10000 + 16];
        uint8_t hdr8[8]; uint16_t first2 = 0;
        const uint32_t clen = v2_assets_read(ax, hdr8, &first2, rec, sizeof(rec));
        if (clen >= 2) {
            g.store(DS_CHUNK_HDR, hdr8, 8);
            g.decomp_size(first2);                              // the block's lead u16
            const uint32_t stream = clen - 2;
            // A packed asset whose stream does not fit v2's FS buffer behind FS:1000h (the 0xD800 SNES sound parts
            // came out as 0xF302, 2026-09-06) — refuse it loudly.
            if (stream > V2_FS_SHADOW_SIZE - 0x1000) {
                fprintf(stderr, "FATAL: chunk %04X: compressed block of %u bytes exceeds v2's "
                        "FS window (0x%X) — repack it in smaller parts\n", ax, stream,
                        (unsigned)(V2_FS_SHADOW_SIZE - 0x1000));
                _exit(1);
            }
            const uint16_t fs = g.seg_fs();
            v2_far_loading(fs, 0x1000, stream, g);              // the FS segment is as long as this stream while it is decompressed
            v2_far_store(fs, 0x1000, rec + 2, stream, g);
            out.loading((uint32_t)first2 + 1);
            const uint32_t n = v2_lzss_10a0b(g, fs, first2, out);
            g.eng.mem.fs_stream_end = 0;
            return n;
        }
        // fall through to DATA.DAT on a miss (loud note already printed)
    }
    if (!v2_archive_open(g.eng)) return 0;
    uint8_t buf[8];
    uint32_t got = 0;
    // 099F mov dx, ax / shl dx, 2 / mov cx, 0 / mov bx, [2BB2h] / mov ax, 4200h: the chunk's table entry — an offset
    // of 16 bits (a chunk number of 4000h and above names the entry of its low 14 bits);
    // 09B3 mov ah, 3Fh / mov cx, 8 / mov dx, 2BB4h: its 8 bytes into the DS
    if (!v2_dos_read_at(g, (uint16_t)(ax << 2), buf, 8, &got)) return 0;
    g.store(DS_CHUNK_HDR, buf, got);
    // 09C0 mov ax, 4200h / mov cx, [2BB6h] / mov dx, [2BB4h]: the entry's offset;
    // 09D0 mov ah, 3Fh / mov cx, 2 / mov dx, 2BBCh: the size word into the DS
    uint32_t pos = v2_ds_dword(g, DS_CHUNK_HDR);
    if (!v2_dos_read_at(g, pos, buf, 2, &got)) return 0;
    g.store(DS_DECOMP_SIZE, buf, got);
    pos += got;                                                 // the handle stands behind what was read
    const uint16_t size = g.decomp_size();                      // 09DD mov ax, [2BBCh] / mov cs:word_10980, ax
    // 09E4 mov ecx, [2BB8h] / sub ecx, [2BB4h] / mov eax, ecx / shr eax, 4 / cmp eax, 0B08h / jge loc_1098E: the
    // entry's length, the size word included (eax is below 2^28 behind the shift: the signed test is an unsigned one)
    const uint32_t ecx = v2_ds_dword(g, (uint16_t)(DS_CHUNK_HDR + 4)) - v2_ds_dword(g, DS_CHUNK_HDR);
    if ((ecx >> 4) >= 0x0B08) {
        // loc_1098E: mov bx, 0 / mov ax, 2D05h / call sub_10DBA. It does not return in production; the fn-test
        // isolator soft-exits.
        fprintf(stderr, "V2-CHUNK-FATAL: id=0x%X compressed=%u >= 0xB080 — orig would "
                "abort via sub_10dba (chunk too big)\n", ax, ecx);
        v2_fatal_10dba(g, 0x2D05, 0);
        return 0;
    }
    // 09FD mov ds, [2E69h] / mov dx, 1000h / mov ah, 3Fh: cx bytes — the low word of ecx, which is all of it —
    // to ds:1000h. That is 2 bytes more than the stream (the size word is counted and already read): the first
    // bytes of the next chunk, which the loop does not reach.
    const uint16_t fs = g.seg_fs();
    static uint8_t stream[0x10000];
    if (!v2_dos_read_at(g, pos, stream, (uint16_t)ecx, &got)) return 0;
    v2_far_store(fs, 0x1000, stream, got, g);
    v2_log_out(Log::Memory, "V2-CHUNK: id=0x%X use_fs_temp comp=%d decomp=%d\n", ax, (int)(uint16_t)ecx, size);
    v2_probe_lzss_chunk_begin(ax, size, ecx, true);            // chunk 1AAh: the trace of its decompression
    out.loading((uint32_t)size + 1);
    const uint32_t n = v2_lzss_10a0b(g, fs, size, out);
    return n;
}
}  // namespace

// The same stream between buffers of v2's own — the reads that are no part of the game's memory (the parallax
// layer's chunks, the MT-32 and the SNES sound worlds'): no DS, no FS, no far address. src_len bytes of stream,
// dest_max bytes of room; the bytes written — size + 1 — or 0 when the room is smaller or the stream ends first.
uint32_t v2_lzss_decompress(const uint8_t* src, uint32_t src_len, uint8_t* dest, uint32_t dest_max, uint16_t size) {
    const uint32_t want = (uint32_t)size + 1;
    if (want > dest_max) return 0;
    uint8_t ring[4096];
    memset(ring, 0, sizeof ring);
    uint16_t bx = 0;
    uint32_t si = 0, n = 0;
    for (;;) {
        if (si >= src_len) return 0;
        uint8_t flags = src[si++];
        for (int bit = 0; bit < 8; bit++, flags >>= 1) {
            if (flags & 1) {
                if (si >= src_len) return 0;
                const uint8_t val = src[si++];
                ring[bx] = val;
                bx = (bx + 1) & 0xFFF;
                dest[n++] = val;
                if (n == want) return n;
            } else {
                // Back-reference: 2 bytes → offset (12 bits) + length (4 bits) + 3
                if (si + 2 > src_len) return 0;
                const uint16_t ref = ld16u(src + si);
                si += 2;
                const uint16_t length = (uint16_t)(((ref >> 12) & 0xF) + 3);
                uint16_t offset = ref & 0xFFF;
                for (uint16_t j = 0; j < length; j++) {
                    const uint8_t val = ring[offset];
                    ring[bx] = val;
                    bx = (bx + 1) & 0xFFF;
                    dest[n++] = val;
                    if (n == want) return n;
                    offset = (offset + 1) & 0xFFF;
                }
            }
        }
    }
}

// v2_read_chunk: sub_10982 — chunk chunk_id to es:di of the original's memory.
// g: the state the load belongs to — it receives the orig side effects (the table entry at 0x2BB4, the size word at
// 0x2BBC — orig sub_10982 reads them straight into DS) and names the segments (the FS segment at ds:2E69h). The
// game's loads pass the game's state; isolated units the state of their test image.
// Returns the bytes stored — the size word + 1 — or 0 (see v2_chunk_10982): di behind the load is
// (uint16_t)(di + that), ax is es.
uint32_t v2_read_chunk(GameState& g, uint16_t chunk_id, uint16_t es, uint16_t di) {
    V2ChunkToFar out(es, di, g);
    const uint32_t n = v2_chunk_10982(g, chunk_id, out);
    v2_probe_lzss_chunk_end(chunk_id, es, di, g);               // chunk 1AAh: the trace ends; test mode shows the first bytes of both sides
    if (n && v2_chunk_trace_on()) {
        uint32_t run = 0;
        v2_chunk_trace_note('C', chunk_id, v2_far_run(es, di, &run, false, g), n, __builtin_return_address(0));
    }
    return n;
}
// The chunk into the DS itself (the original's es = ds, di = dest_off): every byte is stored into the state at
// es:[di], di 16 bits wide — after the header's words, which the reader has put into the same DS before the
// payload (ds:2BB4h, ds:2BBCh): the original's order. Its loop reads nothing of that DS while it runs: ds is the
// ring's segment there ([2E69h]), the size is kept in cs:word_10980.
uint32_t v2_read_chunk_ds(GameState& g, uint16_t chunk_id, uint16_t dest_off) {
    V2ChunkToState out{g, dest_off};
    const uint32_t n = v2_chunk_10982(g, chunk_id, out);
    if (n && v2_chunk_trace_on()) v2_chunk_trace_note('C', chunk_id, nullptr, n, __builtin_return_address(0), dest_off);
    return n;
}
// The archive's open — sub_12989's INT 21h/3Dh of "DATA.DAT" (the name at DS:86A3), and the lazy
// opens of the loaders below for the paths that run without the startup (the fn-test's units, the
// private reads). DOS matched a file name without regard to case, so where the file system is
// case-sensitive the exact name is tried first and then the directory's entries that equal it
// case-insensitively (a copy named data.dat is the same file to the original); the current
// directory first — the original's "current directory", the one its message names — then the
// directory of the executable (README: next to the vikings binary; the console content pack is
// looked up the same way). NULL with errno of the exact name's failure in the current directory
// when no attempt succeeded (the DOS code of the fatal message comes from it).
FILE* v2_open_data_dat(void) {
    FILE* f = nullptr;
    int err = ENOENT;
    char* base = SDL_GetBasePath();                     // ends with the path separator, or NULL
    const char* dirs[2] = { "", base };
    for (int i = 0; i < 2 && !f; i++) {
        if (!dirs[i]) continue;
        char path[4096];
        snprintf(path, sizeof path, "%sDATA.DAT", dirs[i]);
        f = fopen(path, "rb");
        if (f) break;
        if (i == 0) err = errno;
        if (errno != ENOENT) continue;                  // it is there and cannot be opened: no other spelling is meant
        DIR* d = opendir(dirs[i][0] ? dirs[i] : ".");
        if (!d) continue;
        for (struct dirent* e; !f && (e = readdir(d)) != nullptr; ) {
            if (strcasecmp(e->d_name, "DATA.DAT") != 0 || strcmp(e->d_name, "DATA.DAT") == 0) continue;
            snprintf(path, sizeof path, "%s%s", dirs[i], e->d_name);
            f = fopen(path, "rb");
        }
        closedir(d);
    }
    if (base) SDL_free(base);
    if (!f) errno = err;
    return f;
}

// A file the game ships with (engine/resources.h): the current directory, then the directory of the executable —
// a release bundle keeps the binary, the archive and the two images of the original's static data in one
// directory, and a game started from another one (a launcher, a shell standing elsewhere) has them there.
FILE* v2_open_shipped(const char* name, std::string* where) {
    FILE* f = fopen(name, "rb");
    if (f) { if (where) *where = name; return f; }
    char* base = SDL_GetBasePath();                     // ends with the path separator, or NULL
    if (!base) return nullptr;
    const std::string path = std::string(base) + name;
    SDL_free(base);
    f = fopen(path.c_str(), "rb");
    if (f && where) *where = path;
    return f;
}

std::string v2_shipped_dir(const char* name) {
    struct stat st;
    if (stat(name, &st) == 0 && S_ISDIR(st.st_mode)) return name;
    char* base = SDL_GetBasePath();                     // ends with the path separator, or NULL
    if (!base) return name;
    const std::string path = std::string(base) + name;
    SDL_free(base);
    if (stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) return path;
    return name;
}

// UX stage 11: the MT-32 world (v2_mt32.cpp) reads its chunks — the MT-32 driver, bank, SFX set,
// the tracks' MT-32 variants — through the same private path: no DS / FS effects on the game. The SNES sound world
// (v2_snes_sound.cpp) reads its driver, directory, data and tables so too.
uint32_t v2_chunk_read_private(uint16_t cid, uint8_t* dest, uint32_t max_size) {
    uint32_t len = 0;
    if (v2_assets_on()) return v2_parallax_read_private(cid, dest, max_size, &len) ? len : 0;
    // the archive, privately: table entry -> [u16 size-1][LZSS stream], decompressed here (no header
    // mirror, no FS ring — the loader's DS effects belong to the game's own chunk loads only)
    static FILE* f = nullptr;
    if (!f) { f = v2_open_data_dat(); if (!f) return 0; }
    uint8_t header[8];
    if (fseek(f, (long)cid * 4, SEEK_SET) || fread(header, 8, 1, f) != 1) return 0;
    const uint32_t off = (uint32_t)(header[0] | (header[1] << 8) | (header[2] << 16) | ((uint32_t)header[3] << 24));
    const uint32_t nxt = (uint32_t)(header[4] | (header[5] << 8) | (header[6] << 16) | ((uint32_t)header[7] << 24));
    if (nxt <= off + 2 || nxt - off > 0x10000) return 0;
    static uint8_t comp[0x10000 + 16];
    uint8_t sz[2];
    if (fseek(f, (long)off, SEEK_SET) || fread(sz, 2, 1, f) != 1) return 0;
    const uint16_t dsize = (uint16_t)(sz[0] | (sz[1] << 8));
    const uint32_t clen = nxt - off - 2;
    // what the game's reader has behind the size word: the entry's length in bytes — the stream and the two bytes
    // behind it, as far as the file has them
    const uint32_t got = (uint32_t)fread(comp, 1, clen + 2, f);
    if (got < clen) return 0;
    return v2_lzss_decompress(comp, got, dest, max_size, dsize);
}

// sub_10cd8's file half (01A2:0CD8..0D42): the raw chunk ax — a picture, no LZSS — read into the chunk segment
// from its offset 0. The table entry goes into the state's DS at ds:2BB4h and the plane size at ds:2BBCh, where
// the original reads them. false = nothing was read: chunk FFFAh (0CDB cmp ax, 0FFFAh / jz: the original returns
// at once), or the fatal exit where the caller gets control back.
// Stage 5.2: open-asset path (see v2_chunk_10982). Raw records store the u16 plane_size in the same slot the LZSS
// records keep decomp_size, and the planes behind it.
bool v2_read_raw_chunk(GameState& g, uint16_t ax) {
    if (ax == 0xFFFA) return false;
    if (v2_assets_on()) {
        static uint8_t rrec[0x20000];
        uint8_t hdr8[8]; uint16_t psz = 0;
        const uint32_t clen = v2_assets_read(ax, hdr8, &psz, rrec, sizeof(rrec));
        if (clen >= 2) {
            g.store(DS_CHUNK_HDR, hdr8, 8);
            g.decomp_size(psz);
            const uint16_t cx = (uint16_t)(psz << 2);           // the original's count (0D34 below)
            const uint32_t n = cx < clen - 2 ? cx : clen - 2;
            v2_far_store(g.seg_chunk(), 0, rrec + 2, n, g);
            if (v2_chunk_trace_on()) {
                uint32_t run = 0;
                v2_chunk_trace_note('R', ax, v2_far_run(g.seg_chunk(), 0, &run, false, g), n, __builtin_return_address(0));
            }
            return true;
        }
    }
    if (!v2_archive_open(g.eng)) return false;
    uint8_t buf[8];
    uint32_t got = 0;
    // 0CE2 mov dx, ax / shl dx, 2 / mov cx, 0 / mov bx, [2BB2h] / mov ax, 4200h: the table entry, at an offset of
    // 16 bits; 0CF8 mov ax, 3F00h / mov cx, 8 / mov dx, 2BB4h: its 8 bytes into the DS
    if (!v2_dos_read_at(g, (uint16_t)(ax << 2), buf, 8, &got)) return false;
    g.store(DS_CHUNK_HDR, buf, got);
    // 0D08 mov ax, 4200h / mov cx, [2BB6h] / mov dx, [2BB4h]; 0D18 mov ax, 3F00h / mov cx, 2 / mov dx, 2BBCh: the
    // plane size into the DS
    uint32_t pos = v2_ds_dword(g, DS_CHUNK_HDR);
    if (!v2_dos_read_at(g, pos, buf, 2, &got)) return false;
    g.store(DS_DECOMP_SIZE, buf, got);
    pos += got;
    // 0D26 mov ax, [2BBCh] / mov cs:word_10980, ax / 0D2D mov ds, [2E77h] / mov ax, 3F00h / mov cx, cs:word_10980 /
    // shl cx, 2 / mov dx, 0: the four planes — cx bytes, a count of 16 bits — to offset 0 of the chunk segment
    const uint16_t cx = (uint16_t)(g.decomp_size() << 2);
    static uint8_t planes[0x10000];
    if (!v2_dos_read_at(g, pos, planes, cx, &got)) return false;
    v2_far_store(g.seg_chunk(), 0, planes, got, g);
    if (v2_chunk_trace_on()) {
        uint32_t run = 0;
        v2_chunk_trace_note('R', ax, v2_far_run(g.seg_chunk(), 0, &run, false, g), got, __builtin_return_address(0));
    }
    return true;
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/resources.inc"
#endif
