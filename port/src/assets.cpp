// port/src/assets.cpp: putting the game's ROM files into PC byte order as they are loaded.
//
// Everything in the ROM is big-endian; the game C reads it natively. Each kind of file gets a converter that
// knows its layout (layout knowledge only: no game data here; ranges are worked out at start-up from the
// player's ROM and the game's own tables):
// - raw ROM reads (osPiStartDma): a list of ROM ranges with a conversion rule, applied as data arrives;
// - sound banks: alBnkfNew, which on the N64 turns the bank file's offsets into pointers, here also swaps
//   every field it visits.
// Texture and sample bytes stay as they are: the renderer and the audio code read them byte by byte.
#include "romdata.h"
#include "p32.h"

#include <algorithm>
#ifdef _WIN32
#include <intrin.h>
#endif
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <utility>
#include <vector>

typedef int16_t s16;
typedef uint8_t u8;
typedef uint16_t u16;
typedef int32_t s32;
typedef uint32_t u32;

int Xg2ConvertModuleDls(uint8_t* file, uint32_t size, std::set<uint32_t>* words,
                        std::vector<std::pair<uint8_t*, uint32_t>>* keep);  // gfxconv.cpp

namespace {

u32 Be32(const u8* p) {
    return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}
void Swap32(void* p) {
    u8* b = (u8*)p;
    u8 t = b[0];
    b[0] = b[3];
    b[3] = t;
    t = b[1];
    b[1] = b[2];
    b[2] = t;
}
void Swap16(void* p) {
    u8* b = (u8*)p;
    u8 t = b[0];
    b[0] = b[1];
    b[1] = t;
}
void Swap32s(void* p, size_t n) {
    for (size_t i = 0; i < n; i++) Swap32((u8*)p + i * 4);
}
void Swap16s(void* p, size_t n) {
    for (size_t i = 0; i < n; i++) Swap16((u8*)p + i * 2);
}

// a 32-bit bitfield word: GCC on the N64 allocates the fields from the top bit, MSVC from the bottom one.
// Moves each field (widths in declaration order) so the PC build's bitfield struct reads the same values.
u32 RepackBitfields(u32 w, const u8* widths, int n) {
    u32 out = 0;
    int top = 32, low = 0;
    for (int i = 0; i < n; i++) {
        top -= widths[i];
        u32 mask = widths[i] == 32 ? 0xFFFFFFFFu : (1u << widths[i]) - 1;
        out |= ((w >> top) & mask) << low;
        low += widths[i];
    }
    return out;
}

// a recorded lap (time trial ghost; also the 36 default recordings, assets 172-207, whose times
// func_80063158 turns into the default track records), 5800 bytes:
//   0x00 u8 track, class, pad[2]; 0x04 s32 active, count, time; Vec3f start, cur, dir, up
//   0x40, 0xC8 two track trackers {s16 f0, idx, f4, f6; f32 [30]; s32 lap/progress; s32}
//   0x150 675 entries of two bitfield words {x:10, y:10, z:10, :2} {a:5, b:5, c:5, :1, d:5, e:5, f:5, :1}
//   0x1668 16 words (floats)
// the reverse of RepackBitfields: PC (MSVC, from the bottom bit) back to the N64's layout (from the top)
u32 UnpackBitfields(u32 w, const u8* widths, int n) {
    u32 out = 0;
    int top = 32, low = 0;
    for (int i = 0; i < n; i++) {
        top -= widths[i];
        u32 mask = widths[i] == 32 ? 0xFFFFFFFFu : (1u << widths[i]) - 1;
        out |= ((w >> low) & mask) << top;
        low += widths[i];
    }
    return out;
}

// the reverse of ConvertGhost: a recorded lap in PC layout back to the N64's bytes (saves, port/src/ultra.cpp)
void GhostToN64(u8* d, u32 size) {
    static const u8 w0[] = { 10, 10, 10, 2 }, w1[] = { 5, 5, 5, 1, 5, 5, 5, 1 };
    if (size < 0x150) return;
    Swap32s(d + 4, (0x40 - 4) / 4);
    for (u32 t : { 0x40u, 0xC8u }) {
        Swap16s(d + t, 4);
        Swap32s(d + t + 8, (0x88 - 8) / 4);
    }
    u32 end = size < 0x1668 ? size : 0x1668;
    for (u32 o = 0x150; o + 8 <= end; o += 8) {
        u32 a, b;
        std::memcpy(&a, d + o, 4);
        std::memcpy(&b, d + o + 4, 4);
        a = UnpackBitfields(a, w0, 4);
        b = UnpackBitfields(b, w1, 8);
        d[o] = a >> 24, d[o + 1] = a >> 16, d[o + 2] = a >> 8, d[o + 3] = a;
        d[o + 4] = b >> 24, d[o + 5] = b >> 16, d[o + 6] = b >> 8, d[o + 7] = b;
    }
    if (size > 0x1668) Swap32s(d + 0x1668, (size - 0x1668) / 4);
}

void ConvertGhost(u8* d, u32 size) {
    static const u8 w0[] = { 10, 10, 10, 2 }, w1[] = { 5, 5, 5, 1, 5, 5, 5, 1 };
    if (size < 0x150) return;
    Swap32s(d + 4, (0x40 - 4) / 4);
    for (u32 t : { 0x40u, 0xC8u }) {
        Swap16s(d + t, 4);
        Swap32s(d + t + 8, (0x88 - 8) / 4);
    }
    u32 end = size < 0x1668 ? size : 0x1668;
    for (u32 o = 0x150; o + 8 <= end; o += 8) {
        u32 a = Be32(d + o), b = Be32(d + o + 4);
        a = RepackBitfields(a, w0, 4);
        b = RepackBitfields(b, w1, 8);
        std::memcpy(d + o, &a, 4);
        std::memcpy(d + o + 4, &b, 4);
    }
    if (size > 0x1668) Swap32s(d + 0x1668, (size - 0x1668) / 4);
}

// a model file (func_800DA87C, func_800ABE68), still big-endian: a list of u32 offsets to display lists
// (segment-5 addresses 05000010 or plain offsets, 8-aligned, past the list), ending with 0. Returns the
// number of entries, or 0 if it is not one.
u32 ModelListLen(const u8* d, u32 size) {
    u32 k = 0;
    while ((k + 1) * 4 <= size) {
        u32 w = Be32(d + k * 4);
        if (w == 0) break;
        if ((w >> 24) != 0x05 && (w >> 24) != 0) return 0;
        k++;
    }
    if (k == 0 || (k + 1) * 4 > size) return 0;
    for (u32 i = 0; i < k; i++) {
        u32 off = Be32(d + i * 4) & 0xFFFFFF;
        if ((off & 7) || off < (k + 1) * 4 || off + 16 > size) return 0;
        if ((d[off + 8]) != 0xDB) return 0;  // 2nd command: the G_MOVEWORD the game turns into "segment 5 = file"
    }
    return k;
}

// ---------------------------------------------------------------- ROM range rules for raw reads
enum RuleKind { RULE_U32, RULE_FILE };
struct Rule {
    u32 start, end;  // ROM offsets
    RuleKind kind;
    const char* what;
    void (*convert)(u8* file, u32 size);  // RULE_FILE: converts the whole file once it has arrived
};
std::vector<Rule> gRules;

void AddRule(u32 start, u32 end, RuleKind kind, const char* what, void (*convert)(u8*, u32) = nullptr) {
    // once per range: two file-table entries can name the same file (arena tracks 12 and 13 share a pack),
    // and a second 32-bit swap would undo the first
    for (const Rule& r : gRules)
        if (r.start == start && r.end == end && r.kind == kind) return;
    gRules.push_back({ start, end, kind, what, convert });
}

// the font file at D_8004B650, read by func_80063CD8 (offsets from the file start, which the game turns
// into pointers) and drawn by func_80063F7C. Glyph bitmaps are bytes.
//   font {u16 n; u16 pad; u32 off}  ->  n x range {u16 first; u16 count; u16 nvar; u16 pad; u32 off} (12 B)
//   -> nvar x glyph set {u8 f0; u8 height; u16 n; u32 off} (8 B)
//   -> n x character {u8 width, height, base, pad; u32 bitmap} (8 B)  ->  4-bit bitmaps (bytes)
void ConvertTree80063CD8(u8* f, u32 size) {
    auto in = [&](u32 off, u32 len) { return off + len <= size; };
    auto hdr = [&](u8* h) {  // {u8, u8, u16, u32}
        Swap16(h + 2);
        Swap32(h + 4);
    };
    Swap16(f);
    Swap16(f + 2);
    Swap32(f + 4);
    u16 n1;
    u32 o1;
    std::memcpy(&n1, f, 2);
    std::memcpy(&o1, f + 4, 4);
    for (u32 i = 0; i < n1 && in(o1 + i * 12, 12); i++) {
        u8* b = f + o1 + i * 12;
        Swap16(b + 0);
        Swap16(b + 2);
        Swap16(b + 4);
        Swap16(b + 6);
        Swap32(b + 8);
        u16 n2;
        u32 o2;
        std::memcpy(&n2, b + 4, 2);
        std::memcpy(&o2, b + 8, 4);
        for (u32 j = 0; j < n2 && in(o2 + j * 8, 8); j++) {
            u8* c = f + o2 + j * 8;
            hdr(c);
            u16 n3;
            u32 o3;
            std::memcpy(&n3, c + 2, 2);
            std::memcpy(&o3, c + 4, 4);
            // character record {u8 width, height, base, pad; u32 bitmap} (func_8006421C): only the pointer
            for (u32 k = 0; k < n3 && in(o3 + k * 8, 8); k++) Swap32(f + o3 + k * 8 + 4);
        }
    }
}

// ---------------------------------------------------------------- sound banks (libultra ALBankFile, 32-bit)
std::set<void*> gSwapped;  // bank objects are shared (sounds, envelopes, wave tables): convert each once

bool Once(void* p) {
    return p != nullptr && gSwapped.insert(p).second;
}

void* Rel(u8* base, void* field) {  // big-endian offset stored in a pointer field -> pointer (field swapped)
    Swap32(field);
    u32 off;
    std::memcpy(&off, field, 4);
    void* p = off ? base + off : nullptr;
    u32 enc = xg2_p32_encode(p);
    std::memcpy(field, &enc, 4);
    return p;
}

void PatchWaveTable(u8* wt, u8* base, u32 table) {
    if (!Once(wt)) return;
    u32 b;
    Swap32(wt + 0);  // base: offset into the sample file -> ROM address (samples are DMA'd from the ROM)
    std::memcpy(&b, wt, 4);
    b += table;
    std::memcpy(wt, &b, 4);
    Swap32(wt + 4);  // len
    u8 type = wt[8];
    if (type == 0) {  // AL_ADPCM_WAVE: loop, book
        if (u8* loop = (u8*)Rel(base, wt + 12); Once(loop)) {
            Swap32s(loop, 3);
            Swap16s(loop + 12, 16);
        }
        if (u8* book = (u8*)Rel(base, wt + 16); Once(book)) {
            Swap32s(book, 2);
            s32 order, npred;
            std::memcpy(&order, book, 4);
            std::memcpy(&npred, book + 4, 4);
            Swap16s(book + 8, (size_t)order * npred * 8);
        }
    } else {  // AL_RAW16_WAVE: loop
        if (u8* loop = (u8*)Rel(base, wt + 12); Once(loop)) Swap32s(loop, 3);
    }
}

void PatchSound(u8* s, u8* base, u32 table) {
    if (!Once(s)) return;
    if (u8* env = (u8*)Rel(base, s + 0); Once(env)) Swap32s(env, 3);
    Rel(base, s + 4);  // key map: bytes only
    if (u8* wt = (u8*)Rel(base, s + 8)) PatchWaveTable(wt, base, table);
}

void PatchInst(u8* in, u8* base, u32 table) {
    if (!Once(in)) return;
    Swap16(in + 12);  // bendRange
    Swap16(in + 14);  // soundCount
    s16 n;
    std::memcpy(&n, in + 14, 2);
    for (int i = 0; i < n; i++) {
        if (u8* s = (u8*)Rel(base, in + 16 + i * 4)) PatchSound(s, base, table);
    }
}

void PatchBank(u8* b, u8* base, u32 table) {
    if (!Once(b)) return;
    Swap16(b + 0);  // instCount
    Swap32(b + 4);  // sampleRate
    if (u8* perc = (u8*)Rel(base, b + 8)) PatchInst(perc, base, table);
    s16 n;
    std::memcpy(&n, b, 2);
    for (int i = 0; i < n; i++) {
        if (u8* in = (u8*)Rel(base, b + 12 + i * 4)) PatchInst(in, base, table);
    }
}

} // namespace

extern "C" uint32_t xg2_n64_word(uint32_t w);         // romdata.cpp
extern "C" unsigned int xg2_pc_to_n64(const void* p);  // romdata.cpp

// What is where in the game's memory pool, for memory that is not 32-bit words: a track's blocks as
// xg2_convert_track_blk converted them (which table is where, and of what kind) and the stretches the track loader
// says hold something else (xg2_heap_kind), so that their bytes can be given back as the N64 has them
// (xg2_stray_view below). Memory keeps what it holds until the pool gives it out again (xg2_heap_alloc): the pool
// is not cleared between screens, and the N64 reads what an earlier one left there just the same.
namespace {
// (the other kinds are the track header's field offsets)
enum : u32 { kWords = 0x1000, kFaces = 0x1001, kRaw = 0x1002, kVtx = 0x1003, kTx = 0x1004, k16 = 0x1005 };
struct TrackTable {
    u32 start, end, kind;  // offsets in the block; whole records
};
struct TrackBlock {
    u8* blk;
    u32 size;
    std::vector<TrackTable> tables;
    std::vector<std::pair<u32, u32>> live;  // the parts (offsets) the pool has not given out again since
};
std::vector<TrackBlock> sTrackBlocks;
// the block p is in, and (liveEnd) where the part of it that still holds its data ends
const TrackBlock* TrackBlockAt(const u8* p, u32* liveEnd = nullptr) {
    for (const TrackBlock& b : sTrackBlocks) {
        if (p < b.blk || p >= b.blk + b.size) continue;
        const u32 off = (u32)(p - b.blk);
        for (const auto& l : b.live) {
            if (off < l.first || off >= l.second) continue;
            if (liveEnd) *liveEnd = l.second;
            return &b;
        }
    }
    return nullptr;
}
// [lo, hi) holds something new from here on
void DropTyped(const u8* lo, const u8* hi) {
    for (size_t i = sTrackBlocks.size(); i-- > 0;) {
        TrackBlock& b = sTrackBlocks[i];
        if (lo >= b.blk + b.size || b.blk >= hi) continue;
        const u32 a = lo > b.blk ? (u32)(lo - b.blk) : 0, e = hi < b.blk + b.size ? (u32)(hi - b.blk) : b.size;
        std::vector<std::pair<u32, u32>> left;
        for (const auto& l : b.live) {
            if (l.first < a) left.push_back({ l.first, (std::min)(l.second, a) });
            if (l.second > e) left.push_back({ (std::max)(l.first, e), l.second });
        }
        if (left.empty()) sTrackBlocks.erase(sTrackBlocks.begin() + i);
        else b.live = std::move(left);
    }
}

u32 RecordSize(u32 kind) {
    switch (kind) {
    case kFaces: return 12;
    case kVtx: return 16;
    case kTx: return 12;
    case 0x170: return 20;
    case 0x30: return 8;
    case 0x38: return 56;
    case kWords: case 0x54: case 0x5C: return 4;
    case kRaw: return 1;
    default: return 2;  // 0x40, 0x168, 0x160, 0x164, 0x16C, 0x174: 16-bit tables
    }
}
// one record between the N64's bytes and this computer's fields (each is its own reverse): what
// xg2_convert_track_blk does to it. first: the table's first record.
void ConvertRecord(u32 kind, u8* r, bool first) {
    switch (kind) {
    case kFaces:
        Swap16(r);
        Swap16(r + 4);
        Swap16(r + 6);
        if (r[11] != 0) Swap16(r + 8);
        break;
    case 0x170:
        Swap32s(r, 3);
        Swap16s(r + 12, 2);
        break;
    case 0x30:
        Swap16s(r + 4, 2);
        break;
    case 0x38:
        Swap32s(r, 3);
        Swap16s(r + 0x0C, 8);
        Swap16(r + 0x22);
        if (first) Swap16(r + 0x24);
        Swap16s(r + 0x26, 2);
        Swap16s(r + 0x2C, 4);
        Swap32(r + 0x34);
        break;
    case kWords: case 0x54: case 0x5C:
        Swap32(r);
        break;
    case kVtx:  // {s16 ob[3]; u16 flag; s16 tc[2]; u8 cn[4]}
        Swap16s(r, 6);
        break;
    case kTx:  // {u8 w, h, fmt, pad; the texture; its palette}
        Swap32s(r + 4, 2);
        break;
    case kRaw:
        break;
    default:
        Swap16(r);
        break;
    }
}
FILE* StrayLog() {  // XG2_STRAY_LOG=file (see xg2_stray_view)
    static FILE* f = std::getenv("XG2_STRAY_LOG") ? std::fopen(std::getenv("XG2_STRAY_LOG"), "w") : nullptr;
    return f;
}
// the N64's bytes for the block's bytes from offset off: up to n of them, to the end of the record (or the gap
// between tables) they are in; returns how many
u32 TrackN64Bytes(const TrackBlock& b, u32 off, u32 n, u8* out) {
    for (const TrackTable& t : b.tables) {
        if (off < t.start || off >= t.end) continue;
        const u32 rec = RecordSize(t.kind);
        const u32 rs = t.start + (off - t.start) / rec * rec;
        u8 tmp[56];
        std::memcpy(tmp, b.blk + rs, rec);
        // (a 32-bit word can be an address: the header's are, once func_8004F4AC has relocated it)
        for (u32 i = t.kind == kTx ? 4 : 0; (rec == 4 || t.kind == kTx) && i < rec; i += 4) {
            u32 w;
            std::memcpy(&w, tmp + i, 4);
            w = xg2_n64_word(w);
            std::memcpy(tmp + i, &w, 4);
        }
        ConvertRecord(t.kind, tmp, rs == t.start);
        const u32 k = (std::min)(n, rs + rec - off);
        std::memcpy(out, tmp + (off - rs), k);
        return k;
    }
    u32 next = b.size;  // between tables: the bytes as they came
    for (const TrackTable& t : b.tables)
        if (t.start > off && t.start < next) next = t.start;
    const u32 k = (std::min)(n, next - off);
    std::memcpy(out, b.blk + off, k);
    return k;
}
}  // namespace
extern "C" {

void xg2_swap32s(void* p, u32 count) {
    Swap32s(p, count);
}

void xg2_swap16s(void* p, u32 count) {
    Swap16s(p, count);
}

// a track's block data (func_800503F8, just unpacked; func_8004F4AC relocates it): at mdoff a 0x178-byte
// header of 32-bit fields (offsets into the block, counts, f32 matrices); f50 -> f58 face entries
// {u16 vertex indices (3 x 5 bits); u8 flags, type; u16 group, normal; s8 b[4] or s16 at 8}; f1C -> an s32 grid of f8 x fC; the other tables below. Each table
// runs to the next one's start.
void xg2_convert_track_blk(u8* blk, u32 size, u32 mdoff) {
    if (mdoff + 0x178 > size) {
        std::fprintf(stderr, "[xg2] track blocks: header at %X outside %X bytes\n", mdoff, size);
        return;
    }
    u8* md = blk + mdoff;
    std::vector<TrackTable> tables;  // (for xg2_stray_view)
    tables.push_back({ mdoff, mdoff + 0x178, kWords });
    if (const char* path = std::getenv("XG2_DUMP_TRACK")) {  // the unpacked block data, still N64 byte order
        if (FILE* f = std::fopen(path, "wb")) {
            std::fwrite(&mdoff, 4, 1, f);
            std::fwrite(blk, 1, size, f);
            std::fclose(f);
        }
    }
    Swap32s(md, 0x178 / 4);
    auto field = [&](u32 o) { return *(u32*)(md + o); };
    std::vector<std::pair<u32, u32>> done;  // converted ranges [start, end)
    done.push_back({ mdoff, mdoff + 0x178 });
    u32 fe = field(0x50) & 0xFFFFFF, nfe = field(0x58);
    if (fe && fe + nfe * 12 <= size) {
        for (u32 i = 0; i < nfe; i++) {
            u8* e = blk + fe + i * 12;
            Swap16(e);
            Swap16(e + 4);
            Swap16(e + 6);
            if (e[11] != 0) Swap16(e + 8);  // neighbours: s8 b[3] when b[3] (byte 11) is 0, else s16 at 8 (func_800F9C98)
        }
        done.push_back({ fe, fe + nfe * 12 });
        tables.push_back({ fe, fe + nfe * 12, kFaces });
    }
    u32 grid = field(0x1C) & 0xFFFFFF, gw = field(0x08), gh = field(0x0C);
    if (grid && gw * gh * 4 <= size - grid && gw < 0x10000 && gh < 0x10000) {
        Swap32s(blk + grid, gw * gh);
        done.push_back({ grid, grid + gw * gh * 4 });
        tables.push_back({ grid, grid + gw * gh * 4, kWords });
    }
    // the remaining tables: from each offset to the next known start
    std::vector<u32> starts;
    static const u32 kFields[] = { 0x20, 0x28, 0x30, 0x38, 0x40, 0x54, 0x5C, 0x160, 0x164, 0x168, 0x16C, 0x170, 0x174 };
    for (u32 o : kFields)
        if (u32 v = field(o) & 0xFFFFFF; v && v < size) starts.push_back(v);
    std::vector<u32> bounds = starts;
    for (auto& d : done) bounds.push_back(d.first);
    bounds.push_back(size);
    std::sort(bounds.begin(), bounds.end());
    int typed = 0, left = 0;
    for (u32 o : kFields) {
        u32 s = field(o) & 0xFFFFFF;
        if (!s || s >= size) continue;
        bool skip = false;
        for (auto& d : done)
            if (s >= d.first && s < d.second) skip = true;
        if (skip) continue;  // shared with a table already done (f40 = f168)
        u32 e = size;
        for (u32 b : bounds)
            if (b > s) { e = b; break; }
        u8* t = blk + s;
        u32 len = e - s;
        u32 kind = o;
        switch (o) {
        case 0x170:  // lights {s32 x, y, z; s16 r0, r1; u8 col[3], pad} (func_800ED918)
            for (u32 i = 0; i + 20 <= len; i += 20) {
                Swap32s(t + i, 3);
                Swap16s(t + i + 12, 2);
            }
            break;
        case 0x30:  // face colours {u8 r, g, b, a; u16 grp, vtx} (func_800EED34)
            for (u32 i = 0; i + 8 <= len; i += 8) Swap16s(t + i + 4, 2);
            break;
        case 0x38:  // track nodes, 56 bytes (func_8004EC88, func_800F1D3C, func_800EED34): s32 x, y, z;
                    // s16 nx, ny, nz; u16 x12, x14, flags, next, x1A; u8 rgb[3], rgb2[3]; u16 fog; u8 far,
                    // cnt; u16 vidx, stamp; u8 x2A, x2B; s16 x2C[3], x32; u32 x34. Node 0: s16 count at 0x24.
            if (FILE* f = StrayLog()) {
                std::fprintf(f, "table %08X %u\n", xg2_pc_to_n64(t), len);
                std::fflush(f);
            }
            for (u32 i = 0; i + 56 <= len; i += 56) {
                u8* n = t + i;
                Swap32s(n, 3);
                Swap16s(n + 0x0C, 8);  // 0x0C-0x1B
                Swap16(n + 0x22);
                if (i == 0) Swap16(n + 0x24);
                Swap16s(n + 0x26, 2);
                Swap16s(n + 0x2C, 4);
                Swap32(n + 0x34);
            }
            break;
        case 0x54:  // {s32 a, b, c, d} per node type (func_800F7E9C)
        case 0x5C:  // s32 (func_8013BDF4)
            Swap32s(t, len / 4);
            break;
        case 0x40:   // = f168: u16 tree, leaves have 0x8000 (func_8004F3B8, func_800EDF74)
        case 0x168:
        case 0x160:  // u16 tree, leaves > 0xFDFF (func_8004F31C)
        case 0x164:  // u16 list (passed with f160)
        case 0x16C:  // u16 light index list (func_800ED918)
        case 0x174:  // face neighbours {s16 a, b} (func_800F9C98)
            Swap16s(t, len / 2);
            break;
        default:  // f20, f28: not seen yet
            if (xg2_autotype_buffer(t, len)) {
                typed++;
                kind = kWords;
            } else {
                left++;
                kind = kRaw;
            }
            break;
        }
        tables.push_back({ s, s + len / RecordSize(kind) * RecordSize(kind), kind });
        done.push_back({ s, e });
    }
    std::fprintf(stderr, "[xg2] track blocks: %u bytes, %u faces, %d unknown tables typed 32-bit, %d left\n", size,
                 nfe, typed, left);
    DropTyped(blk, blk + size);
    sTrackBlocks.push_back({ blk, size, std::move(tables), { { 0, size } } });
}

// the pool gives out bytes from addr (func_8004D434, func_8004D4A8, func_8004D808): what was there is gone
void xg2_heap_alloc(u32 addr, u32 bytes) {
    if (!addr) return;
    const u8* p = (const u8*)xg2_p32_decode(addr);
    xg2_area_reused(p);  // (romdata.cpp: an unloaded overlay's area is heap)
    if (sTrackBlocks.empty()) return;
    DropTyped(p, p + bytes);
}
// a stretch of the pool that is not 32-bit words (func_800503F8): 1 bytes, 2 16-bit numbers, 3 vertices (Vtx),
// 4 texture headers {u8 w, h, fmt, pad; the texture; its palette}
void xg2_heap_kind(void* p, u32 bytes, int kind) {
    static const u32 kKinds[] = { kRaw, kRaw, k16, kVtx, kTx };
    if (!p || !bytes || kind < 1 || kind > 4) return;
    const u32 k = kKinds[kind], rec = RecordSize(k);
    DropTyped((u8*)p, (u8*)p + bytes);
    sTrackBlocks.push_back({ (u8*)p, bytes, { { 0, bytes / rec * rec, k } }, { { 0, bytes } } });
    if (FILE* f = StrayLog()) {
        std::fprintf(f, "kind %d %08X %u\n", kind, xg2_pc_to_n64(p), bytes);
        std::fflush(f);
    }
}

// Memory the game reads as what it is not. The AI's look-ahead (func_800F8088) takes func_800F02A4's "no next node"
// (-1) for a node at every dead end: it reads "node -1" (the end of the table before the node table: on track 6 its
// "next" is the 0x2E2E of that table's filler), then nodes 0x2E2E and on, 660 KB past the table, in display lists
// the game built on the heap; and func_800F7E9C looks such a node's "id" up in the {s32 a, b, c, d} table, far past
// that one's end. This is the N64 game's own behaviour and most races have it (ending the look-ahead at the dead
// end changed 14 of the 17 replays), so the reads stay; and what the N64 reads there steers its bikes, so the port
// has to read the same.
// It does not by itself: a 16-bit field read out of a 32-bit word is the word's other half here, a table's fields
// were turned to this computer's order by that table's layout, not a node's, and a pointer is an address inside
// this program. (tests/replays demo_6 differed between Windows and Linux from read 4683: a node's flags were half
// of a pointer. Against an emulator's RAM, 2026-12-10, tools/emu_ram.py: node 0x2E2F's link is 0x0214 on the N64,
// was 0x0006 here.)
// So a node (what 0: 56 bytes) or a table entry (what 1: 16 bytes) that is not a record of its own table is read
// through a copy: first the N64's bytes for that memory -
//   inside a track's block: each table's conversion undone (ConvertRecord is its own reverse)
//   in a stretch the loader named (xg2_heap_kind: vertices, on track 8): by that kind
//   anywhere else: 32-bit words in the N64's byte order (the display lists)
//   an address in either: the N64's address for the place (xg2_n64_word; the heap is laid out as the N64's)
// - and then the fields from those bytes, as for a real record. A record of the table itself is returned as it is.
// XG2_STRAY_LOG=file: the node table of each track loaded ("table ADDRESS BYTES") and each such read, once
// ("stray WHAT ADDRESS" and the N64 bytes made for it), with the N64's addresses: tools/stray_check.py compares
// them with an emulator's RAM.
const void* xg2_stray_view(const void* p, int what) {
    const u32 size = what ? 16 : 56, real = what ? 0x54 : 0x38;
    const u8* b = (const u8*)p;
    if (sTrackBlocks.empty()) return p;
    if (const TrackBlock* in = TrackBlockAt(b)) {
        const u32 off = (u32)(b - in->blk);
        for (const TrackTable& t : in->tables)
            if (t.kind == real && off >= t.start && off + size <= t.end && (off - t.start) % size == 0) return p;
    }
    u8 n64[56];
    for (u32 k = 0; k < size;) {
        const u8* q = b + k;
        u32 liveEnd = 0;
        if (const TrackBlock* in = TrackBlockAt(q, &liveEnd)) {
            const u32 off = (u32)(q - in->blk);
            k += TrackN64Bytes(*in, off, (std::min)(size - k, liveEnd - off), n64 + k);
        } else {
            const uintptr_t wa = (uintptr_t)q & ~(uintptr_t)3;
            u32 w;
            std::memcpy(&w, (const void*)wa, 4);
            w = xg2_n64_word(w);
            const u8 be[4] = { (u8)(w >> 24), (u8)(w >> 16), (u8)(w >> 8), (u8)w };
            const u32 i0 = (u32)((uintptr_t)q - wa), n = (std::min)(4 - i0, size - k);
            std::memcpy(n64 + k, be + i0, n);
            k += n;
        }
    }
    if (FILE* f = StrayLog()) {
        static std::set<std::pair<const void*, int>> seen;
        if (seen.insert({ p, what }).second) {
            std::fprintf(f, "stray %d %08X ", what, xg2_pc_to_n64(p));
            for (u32 i = 0; i < size; i++) std::fprintf(f, "%02X", n64[i]);
            std::fprintf(f, "\n");
            std::fflush(f);
        }
    }
    // (the copies are in the program itself, so below 4 GB: the game's pointers are 32-bit. Only the game's
    // threads come here, one at a time; a caller holds a few at once.)
    static u8 ring[16][56];
    static unsigned at;
    u8* out = ring[at++ & 15];
    std::memcpy(out, n64, size);
    if (what) Swap32s(out, 4);
    else ConvertRecord(0x38, out, false);
    return out;
}

// track object stream (func_80097040 walks it in place, from func_800ABE28): records {u8 type, u8 flags, ...}
// handed to one creator per type, each of fixed size, until type 0xFF. Field layouts from the creators
// (b = byte, h = 16-bit, w = 32-bit; the rest of each record is padding): lights, effects, trackside cameras...
static const struct { u8 size; const char* f; } kObjRecs[27] = {
    { 40, "bbhhhwwwhhhbbhhhhh" },              // 0  func_800EB0E8
    { 32, "bbhhhwwwwwbbbb" },                  // 1  func_8009B928
    { 24, "bbhhhwwww" },                       // 2  func_800EFCC8
    { 32, "bbhhhwwwwbbbbbbb" },                // 3  func_8009C9D0
    { 0, nullptr }, { 0, nullptr },            // 4, 5: never in a stream (the walker would not advance)
    { 32, "bbhhhwwwbbhbbbb" },                 // 6  func_800A6C8C (bytes 14/15: 15 is read on its own)
    { 32, "bbhhhwwwbbhbbbb" },                 // 7  func_800A6C8C
    { 24, "bbhhhwww" },                        // 8  func_8012CE18
    { 32, "bbhwwwwbbbbhhhbb" },                // 9  func_800A89C8
    { 24, "bbhhhwwww" },                       // 10 func_8012D5E0
    { 0, nullptr }, { 0, nullptr }, { 0, nullptr },  // 11-13
    { 24, "bbhhhwwww" },                       // 14 func_8012D5E0
    { 0, nullptr },                            // 15
    { 40, "bbhhhwwwwwbbbbbb" },                // 16 func_800A92A8
    { 0, nullptr }, { 0, nullptr }, { 0, nullptr }, { 0, nullptr },  // 17-20
    { 56, "bbhwwwwwbbbbhhhhhhbbbbhhbbbbbbh" }, // 21 func_8012F650
    { 24, "bbhhhwwwhh" },                      // 22 func_801329C0 (trackside cameras)
    { 40, "bbhhhwwwwwww" },                    // 23 func_800E9BB8
    { 40, "bbhhhwwwwhhhhw" },                  // 24 func_800EA170 / func_800EA918
    { 64, "bbhhhwwwwwwwwwwwwwbbb" },           // 25 func_80146A4C
    { 64, "bbhhhwwwwwwwwwwwwwbbb" },           // 26 func_80146A4C
};

// the number of records if this (still big-endian) resource is an object stream, else 0
static u32 ObjectStreamRecords(const u8* d, u32 len) {
    u32 pos = 0, n = 0;
    while (pos < len) {
        u8 t = d[pos];
        if (t == 0xFF) return (n > 0 && len - pos <= 16) ? n : 0;
        if (t >= 27 || kObjRecs[t].size == 0 || pos + kObjRecs[t].size > len) return 0;
        pos += kObjRecs[t].size;
        n++;
    }
    return 0;
}

static void ConvertObjectStream(u8* d) {
    for (u32 pos = 0; d[pos] != 0xFF; pos += kObjRecs[d[pos]].size) {
        u8* p = d + pos;
        for (const char* f = kObjRecs[d[pos]].f; *f; f++) {
            if (*f == 'h') { Swap16(p); p += 2; }
            else if (*f == 'w') { Swap32s(p, 1); p += 4; }
            else p++;
        }
    }
    if (std::getenv("XG2_LIST_OBJECTS")) {  // developer aid: every object, which layouts have it (flags 1/2/4), where
        for (u32 pos = 0, n = 0; d[pos] != 0xFF; pos += kObjRecs[d[pos]].size, n++) {
            const u8* r = d + pos;
            const int at = (kObjRecs[r[0]].f[3] == 'h') ? 8 : 4;  // "bbhhh..." keeps x at 8, "bbhw..." at 4
            std::fprintf(stderr, "[xg2] object %3u: type %2u layouts %c%c%c at %d %d %d\n", n, r[0],
                         (r[1] & 1) ? '0' : '-', (r[1] & 2) ? '1' : '-', (r[1] & 4) ? '2' : '-',
                         *(const s32*)(r + at), *(const s32*)(r + at + 4), *(const s32*)(r + at + 8));
        }
    }
}

// resource pack (func_800AB970, overlay 0), just unpacked: a table of {u32 offset, u32 size, u32 ptr}
// (entry 0's offset = table size) followed by the resources: mostly textures, which stay as bytes
void xg2_convert_pack(u8* pack, u32 size) {
    if (size < 12) return;
    u32 n = Be32(pack) / 12;
    if (n * 12 > size) return;
    Swap32s(pack, n * 3);
    // display lists in a pack reach vertices through segments the game sets at run time; addresses that would
    // land in the index are not the pack's own data, so leave the index alone. Model resources (offset list +
    // display lists, segment 5 = the resource) are left whole: they are converted when the game copies them
    // out (func_800ABE68 -> xg2_convert_resource), where segment 5 is known.
    int models = 0;
    for (u32 i = 0; i < n; i++) {
        u32 off = *(u32*)(pack + i * 12), len = *(u32*)(pack + i * 12 + 4);
        if (off >= size || len > size - off) continue;
        if (ModelListLen(pack + off, len)) {
            models++;
            continue;
        }
        if (u32 recs = ObjectStreamRecords(pack + off, len)) {  // read in place (func_800ABE28), never copied out
            ConvertObjectStream(pack + off);
            std::fprintf(stderr, "[xg2] pack resource %u: track object stream, %u records\n", i, recs);
            continue;
        }
        xg2_convert_dls_range(pack, size, n * 12, off, len);
    }
    if (models) std::fprintf(stderr, "[xg2] pack: %u resources, %d models left for when they are copied out\n", n, models);
}

// relocatable module (func_8004D550 / func_8004D808), just loaded, before the game relocates it:
//   header {u32 entry, u32 relocs, u32 dl patches, ...} (offsets, top byte = flags)
//   relocs: {u32 offset, u32 mask} pairs ending with offset 0; each names a 32-bit word to relocate
//   dl patches: u32 offsets ending with 0 (the game writes those two-word display-list slots itself)
// Everything else in a module is game data: overwhelmingly 32-bit floats, integers and pointers, so it is
// swapped as 32-bit words, except what the display lists showed to be vertices, matrices, viewports or
// texture/palette bytes (textures must stay in N64 byte order for the renderer).
void xg2_convert_module(u8* base, u8* hdr, u32 size) {
    if (hdr < base || hdr + 12 > base + size) return;
    std::vector<bool> handled((size + 3) / 4, false);
    auto mark = [&](u32 off, u32 len) {
        for (u32 w = off / 4; w < (off + len + 3) / 4 && w < handled.size(); w++) handled[w] = true;
    };
    // display lists first, while everything is still big-endian (they also hold relocated words)
    std::set<u32> dlWords;
    std::vector<std::pair<u8*, u32>> keep;
    Xg2ConvertModuleDls(base, size, &dlWords, &keep);
    for (auto& k : keep) {
        if (k.first >= base && k.first < base + size) mark((u32)(k.first - base), k.second);
    }
    Swap32s(hdr, 3);
    mark((u32)(hdr - base), 12);
    u32 rel, seg;
    std::memcpy(&rel, hdr + 4, 4);
    std::memcpy(&seg, hdr + 8, 4);
    rel &= 0xFFFFFF;
    seg &= 0xFFFFFF;
    if (rel) {
        for (u32 at = rel; at + 8 <= size; at += 8) {
            Swap32s(base + at, 2);
            mark(at, 8);
            u32 off;
            std::memcpy(&off, base + at, 4);
            if (off == 0) break;
            off &= 0xFFFFFF;
            if (off + 4 <= size && !dlWords.count(off) && !handled[off / 4]) Swap32(base + off);
            if (off + 4 <= size) mark(off, 4);
        }
    }
    if (seg) {
        for (u32 at = seg; at + 4 <= size; at += 4) {
            Swap32(base + at);
            mark(at, 4);
            u32 off;
            std::memcpy(&off, base + at, 4);
            if (off == 0) break;
        }
    }
    // A module without display lists whose relocated words are all one table of pointers (e.g. the AI bikes'
    // colour schemes, read by func_8004E5F0 into D_80173C70 and used as segment 8 by func_80069A60) is a
    // table of texture sets: what the table points to is texture bytes and stays in N64 byte order.
    if (dlWords.empty() && rel) {
        u32 lo = ~0u, hi = 0, n = 0, firstTarget = ~0u;
        for (u32 at = rel; at + 8 <= size; at += 8) {
            u32 off;
            std::memcpy(&off, base + at, 4);
            if (off == 0) break;
            off &= 0xFFFFFF;
            if (off + 4 > size) continue;
            u32 v;
            std::memcpy(&v, base + off, 4);
            lo = (std::min)(lo, off);
            hi = (std::max)(hi, off + 4);
            firstTarget = (std::min)(firstTarget, v & 0xFFFFFF);
            n++;
        }
        if (n >= 2 && hi - lo == n * 4 && firstTarget >= hi && firstTarget < size) {
            std::fprintf(stderr, "[xg2] module: table of %u texture sets, kept as bytes\n", n);
            for (u32 w = firstTarget / 4; w < handled.size(); w++) handled[w] = true;
        }
    }
    u32 rest = 0;
    for (u32 w = 0; w < size / 4; w++) {
        if (!handled[w]) {
            Swap32(base + w * 4);
            rest++;
        }
    }
    (void)rest;
}

} // extern "C"

namespace {

// motion paths (asset 4; read by func_8009E098 / func_8009DCB4, overlay 0):
//   header {u32 f0, f4, count, f12}, then count x path {u16 f0, n; u32 table, points, knots; u8 x4} (20 B)
//   keys: 12-byte records of u16 {f0, flags, fov, f6, f8, f10}; points: s32 (24.8 fixed);
//   knots (only when n >= 2): {u16 seg, t, f4, f6}
// Each block runs to the next block's offset (or the end of the file).
void ConvertPaths(u8* d, u32 size) {
    if (size < 16) return;
    Swap32s(d, 4);
    u32 n;
    std::memcpy(&n, d + 8, 4);
    if (16 + n * 20 > size) return;
    std::vector<std::pair<u32, int>> blocks;  // offset, element size (4 or 2)
    std::string types;
    for (u32 i = 0; i < n; i++) {
        u8* p = d + 16 + i * 20;
        types += " " + std::to_string((p[0] << 8) | p[1]);
        Swap16(p);
        Swap16(p + 2);
        Swap32s(p + 4, 3);
        u16 cnt;
        u32 o[3];
        std::memcpy(&cnt, p + 2, 2);
        std::memcpy(o, p + 4, 12);
        blocks.push_back({ o[0], 2 });  // keys {u16 f0, flags, fov, f6, f8; s16 f10} (func_8009E5C0)
        blocks.push_back({ o[1], 4 });  // points: s32, 24.8 fixed
        if (cnt >= 2) blocks.push_back({ o[2], 2 });
    }
    std::fprintf(stderr, "[xg2] path set: %u paths, object types%s\n", n, types.c_str());
    std::vector<u32> starts;
    for (auto& b : blocks) starts.push_back(b.first);
    starts.push_back(size);
    std::sort(starts.begin(), starts.end());
    std::set<u32> done;
    for (auto& b : blocks) {
        if (b.first >= size || !done.insert(b.first).second) continue;
        u32 end = *std::upper_bound(starts.begin(), starts.end(), b.first);
        if (b.second == 4) Swap32s(d + b.first, (end - b.first) / 4);
        else Swap16s(d + b.first, (end - b.first) / 2);
    }
}

// does this (still big-endian) asset have the motion-path layout? Path sets are chosen per scene from
// tables in the data, so they are recognised by shape rather than by number.
bool IsPathFile(const u8* d, u32 size) {
    if (size < 36) return false;
    u32 n = Be32(d + 8);
    if (n < 1 || n > 64 || 16 + n * 20 > size) return false;
    u32 first = 16 + n * 20;
    for (u32 i = 0; i < n; i++) {
        const u8* p = d + 16 + i * 20;
        u32 cnt = (u32)(p[2] << 8 | p[3]), t = Be32(p + 4), pts = Be32(p + 8), kn = Be32(p + 12);
        if (t < first || t >= size || pts < first || pts >= size || pts < t) return false;
        if (cnt >= 2 && (kn < first || kn >= size)) return false;
    }
    return true;
}

// texture sets (menus: the asset named by a menu node's f8, read by func_800C3A44):
//   index of u32s up to the first image; image i's offset is the word at 16 + 24 * i
//   image {u16 width, height; u32 ?; pixels (bytes, left as they are)}
bool TextureSetImages(const u8* d, u32 size, std::vector<u32>& offs) {
    if (size < 48) return false;
    u32 first = Be32(d + 16);
    if (first < 40 || first >= size || (first - 16) % 24 != 8) return false;
    u32 prev = 0;
    for (u32 at = 16; at < first; at += 24) {
        u32 o = Be32(d + at);
        if (o < first || o + 8 > size || o <= prev) return false;
        u32 w = (u32)(d[o] << 8 | d[o + 1]), h = (u32)(d[o + 2] << 8 | d[o + 3]);
        if (w == 0 || h == 0 || w > 1024 || h > 1024) return false;
        offs.push_back(o);
        prev = o;
    }
    return !offs.empty();
}

void ConvertTextureSet(u8* d, const std::vector<u32>& offs) {
    Swap32s(d, Be32(d + 16) / 4);  // the index
    for (u32 o : offs) {
        Swap16(d + o);
        Swap16(d + o + 2);
        Swap32(d + o + 4);
    }
}

// skeletal animation ("BMC\x80", then the 12-character source name, e.g. "man2sk.asf"; read by func_800B0B6C
// and func_800AF62C): u16 frames at 0x10, u16 index count at 0x12 (when it differs from the frame count, that
// many u8 frame lengths come first), then key records, each starting with its s16 size in bytes: packed keys
// {s16 size; u16 base, scale; u8 per frame} or raw keys {s16 size; s16 per frame}
bool IsBmc(const u8* d, u32 size) {
    return size >= 0x18 && d[0] == 'B' && d[1] == 'M' && d[2] == 'C' && d[3] == 0x80;
}
void ConvertBmc(u8* d, u32 size) {
    u32 n = d[0x10] << 8 | d[0x11], m = d[0x12] << 8 | d[0x13];
    Swap16s(d + 0x10, 2);
    u32 pos = 0x18 + (n != m ? m : 0);
    pos = (pos + 1) & ~1u;
    u32 keys = 0, raws = 0;
    while (pos + 2 <= size) {
        u32 sz = d[pos] << 8 | d[pos + 1];
        if (sz == 0 && pos + 6 <= size) {  // the last key has size 0 (packed)
            Swap16s(d + pos, 3);
            keys++;
            pos = size;
            break;
        }
        if (sz < 2 || pos + sz > size) break;
        bool packed = false;
        for (u32 f : {n, n + 1})
            if (sz == ((6 + f + 1) & ~1u)) packed = true;
        if (packed) {
            Swap16s(d + pos, 3);  // size, base, scale; the per-frame bytes stay
        } else {
            Swap16s(d + pos, sz / 2);
            raws++;
        }
        keys++;
        pos += sz;
    }
    std::fprintf(stderr, "[xg2] animation %.12s: %u frames, %u keys (%u raw)%s\n", (const char*)d + 4, n, keys, raws,
                 pos + 2 <= size ? " - stopped early" : "");
}

// skeleton ("BSF\x80"; func_800B08A0, func_800AF62C): a 0x50-byte header {u16 bones at 4; u8 count and key
// types at 8; s16 x10 at 0x10; s32 x3 at 0x24}, then per bone 0x50 bytes {s16 parent; u8 x2; u8 types[4];
// s16 x10 at 8; s32 x3 at 0x1C; s16 x10 at 0x28; s32 x3 at 0x3C; s16 x4 at 0x48}
void ConvertSkeleton(u8* d, u32 size) {
    u32 n = d[4] << 8 | d[5];
    if (0x50 * (n + 1) > size) {
        std::fprintf(stderr, "[xg2] skeleton: %u bones do not fit in %u bytes\n", n, size);
        return;
    }
    Swap16s(d + 4, 2);
    Swap16s(d + 0x10, 10);
    Swap32s(d + 0x24, 3);
    for (u32 i = 0; i < n; i++) {
        u8* b = d + 0x50 * (i + 1);
        Swap16(b);
        Swap16s(b + 8, 10);
        Swap32s(b + 0x1C, 3);
        Swap16s(b + 0x28, 10);
        Swap32s(b + 0x3C, 3);
        Swap16s(b + 0x48, 4);
    }
}

// sprite sheets (drawn by func_80073480 through func_80074E6C, e.g. the intro's title pieces):
//   entries (24 B) up to the first glyph block: {s16 x0, x1, y0, y1; u16 count, type (4/8/16 bits);
//   s32 paloff, glyphoff; u32 ?}; glyphs: {u16 w, h; s16 ox, oy} + pixels, one after another;
//   palettes and pixels are bytes as the RDP reads them. Returns the number of entries, 0 if not a sheet.
u32 SpriteSheetEntries(const u8* d, u32 size) {
    if (size < 32) return 0;
    u32 first = Be32(d + 16);
    if (first < 24 || first % 24 || first >= size) return 0;
    for (u32 o = 0; o < first; o += 24) {
        u32 cnt = (u32)(d[o + 8] << 8 | d[o + 9]), type = (u32)(d[o + 10] << 8 | d[o + 11]);
        u32 pal = Be32(d + o + 12), g = Be32(d + o + 16);
        if ((type != 4 && type != 8 && type != 16) || cnt == 0 || cnt > 512 || g < first || g >= size) return 0;
        if (type != 16 && (pal < first || pal + 8 > size)) return 0;
        for (u32 i = 0; i < cnt; i++) {
            if (g + 8 > size) return 0;
            u32 w = (u32)(d[g] << 8 | d[g + 1]), h = (u32)(d[g + 2] << 8 | d[g + 3]);
            if (w == 0 || h == 0 || w > 1024 || h > 1024) return 0;
            g += (type == 4 ? (w + 1) / 2 * h : type == 8 ? w * h : w * h * 2) + 8;
            if (g > size) return 0;
        }
    }
    return first / 24;
}

void ConvertSpriteSheet(u8* d, u32 n) {
    for (u32 e = 0; e < n; e++) {
        u8* h = d + e * 24;
        u32 cnt = (u32)(h[8] << 8 | h[9]), type = (u32)(h[10] << 8 | h[11]), g = Be32(h + 16);
        Swap16s(h, 6);
        Swap32s(h + 12, 3);
        for (u32 i = 0; i < cnt; i++) {
            u32 w = (u32)(d[g] << 8 | d[g + 1]), ht = (u32)(d[g + 2] << 8 | d[g + 3]);
            Swap16s(d + g, 4);
            g += (type == 4 ? (w + 1) / 2 * ht : type == 8 ? w * ht : w * ht * 2) + 8;
        }
    }
}

// a file of unknown type (by number, or a pack resource): recognise what it is by its shape and convert it;
// what is not recognised stays as bytes (textures, samples, text)
void ConvertUnknown(const char* what, u32 id, u8* data, u32 size) {
    if (IsBmc(data, size)) {
        ConvertBmc(data, size);
        return;
    }
    if (IsPathFile(data, size)) {
        ConvertPaths(data, size);
        return;
    }
    if (u32 k = ModelListLen(data, size)) {  // model: offset list, display lists through segment 5 = the file
        int n = xg2_convert_dls_skip(data, size, (k + 1) * 4);
        Swap32s(data, k);
        std::fprintf(stderr, "[xg2] %s %X: model, %u offsets, %d display lists converted\n", what, id, k, n);
        return;
    }
    if (u32 n = SpriteSheetEntries(data, size)) {
        ConvertSpriteSheet(data, n);
        std::fprintf(stderr, "[xg2] %s %X: sprite sheet, %u entries\n", what, id, n);
        return;
    }
    std::vector<u32> imgs;
    if (TextureSetImages(data, size, imgs)) {
        ConvertTextureSet(data, imgs);
        return;
    }
    if (int n = xg2_convert_dls(data, size)) {
        // model files (func_800DA87C, func_800ABE68): a list of u32 offsets to display lists, ending with 0
        u32 k = 0;
        while ((k + 1) * 4 <= size) {  // entries: segment addresses (05000008) or plain offsets
            u32 w = Be32(data + k * 4), off = w & 0xFFFFFF;
            if (w == 0 || (w >> 24) > 0x0F || off >= size || off < (k + 1) * 4) break;
            k++;
        }
        if (k > 0 && (k + 1) * 4 <= size && Be32(data + k * 4) == 0) Swap32s(data, k);
        else k = 0;
        std::fprintf(stderr, "[xg2] %s %X: %d display lists converted%s\n", what, id, n,
                     k ? " (model: offset list too)" : "");
        return;
    }
    if (xg2_autotype_buffer(data, size)) {
        std::fprintf(stderr, "[xg2] %s %X: auto-typed as 32-bit data (%u bytes)\n", what, id, size);
        return;
    }
    static std::set<u32> seen;  // log each unconverted file once, to know what to look at next
    if (seen.insert(id).second) {
        std::fprintf(stderr, "[xg2] %s %X loaded (%u bytes, not converted)\n", what, id, size);
        if (std::getenv("XG2_SAVE_UNCONVERTED")) {  // developer aid: keep a copy (still N64 byte order) to study
            char fn[64];
            std::snprintf(fn, sizeof fn, "unconv_%s_%X.bin", what, id);
            if (FILE* f = std::fopen(fn, "wb")) {
                std::fwrite(data, 1, size, f);
                std::fclose(f);
            }
        }
        if (const char* dir = std::getenv("XG2_DUMP_UNKNOWN")) {  // developer: write it out to look at
            char path[512];
            std::snprintf(path, sizeof(path), "%s/%s_%X.bin", dir, what[0] == 'p' ? "res" : "asset", id);
            if (FILE* f = std::fopen(path, "wb")) {
                std::fwrite(data, 1, size, f);
                std::fclose(f);
            }
        }
    }
}

} // namespace

extern "C" {

// a lap recording read straight from the ROM (func_800AC1E8, time trial)
void xg2_convert_ghost(u8* data, u32 size) {
    ConvertGhost(data, size);
}
// the saved lap in the save file (800DD418 writes it, 800DDC5C reads it): N64 layout there, so a save is
// the same bytes as on the N64 (and moves to and from emulators). to_n64 = 1: PC -> N64, else N64 -> PC.
void xg2_save_ghost(u8* data, u32 size, s32 to_n64) {
    if (to_n64) GhostToN64(data, size);
    else ConvertGhost(data, size);
}

// an asset from the file directory, just unpacked (func_80063B0C, by number)
void xg2_convert_asset(u32 id, u8* data, u32 size) {
    switch (id) {
        case 4:  // front-end camera/object paths (func_800D40A8(4))
            ConvertPaths(data, size);
            return;
        case 78: {  // text for the language: u32 offsets to the strings (first offset = table size), then
                    // the strings in 16-bit characters (UTF-16)
            u32 n = size >= 4 ? Be32(data) / 4 : 0;
            if (n == 0 || n * 4 > size) {
                std::fprintf(stderr, "[xg2] asset %u: unexpected text layout (%u bytes, first word %08X)\n", id,
                             size, size >= 4 ? Be32(data) : 0);
                return;
            }
            Swap32s(data, n);
            Swap16s(data + n * 4, (size - n * 4) / 2);
            std::fprintf(stderr, "[xg2] asset %u: text, %u strings\n", id, n);
            if (std::getenv("XG2_DUMP_TEXT")) {  // developer aid: "id: text" per string (to find text ids)
                if (FILE* f = std::fopen("xg2_text.txt", "w")) {
                    for (u32 i = 0; i < n; i++) {
                        u32 o = ((u32*)data)[i];
                        std::fprintf(f, "%u: ", i);
                        for (const u16* c = (const u16*)(data + o); o < size && (const u8*)c < data + size && *c; c++)
                            std::fputc(*c == '\n' || *c == '\r' ? '|' : *c < 128 ? (int)*c : '?', f);
                        std::fputc('\n', f);
                    }
                    std::fclose(f);
                }
            }
            return;
        }
        default:
            if (id >= 172 && id <= 207 && size == 5800) {  // default lap recordings (func_80066FD0)
                ConvertGhost(data, size);
                return;
            }
            ConvertUnknown("asset", id, data, size);
    }
}

// the animation set (func_800AE1C8 -> D_8018F270; func_800AE614 reads frame counts): a table of
// {s32 offset, s32, s32} (entry 0's offset = table size), each offset to a "BMC" animation
void xg2_convert_anim_table(u8* p, u32 size) {
    if (size < 12) return;
    u32 n = Be32(p) / 12;
    if (n == 0 || n * 12 > size) {
        std::fprintf(stderr, "[xg2] animation table: unexpected first offset %08X (%u bytes)\n", Be32(p), size);
        return;
    }
    Swap32s(p, n * 3);
    std::vector<u32> offs;
    for (u32 i = 0; i < n; i++) offs.push_back(*(u32*)(p + i * 12));
    std::vector<u32> sorted = offs;
    sorted.push_back(size);
    std::sort(sorted.begin(), sorted.end());
    int ok = 0;
    std::set<u32> seen;
    for (u32 o : offs) {
        if (o >= size || !seen.insert(o).second) continue;  // entries may share an animation
        u32 end = size;
        for (u32 b : sorted)
            if (b > o) { end = b; break; }
        if (IsBmc(p + o, end - o)) {
            ConvertBmc(p + o, end - o);
            ok++;
        }
    }
    std::fprintf(stderr, "[xg2] animation table: %u entries, %d animations converted\n", n, ok);
}

// a resource from a front-end pack, just copied out (func_800ABD7C, func_800ABE68): same recognition
void xg2_convert_resource(u32 id, u8* data, u32 size) {
    ConvertUnknown("pack resource", id, data, size);
}

// a skinned model (rider/bike, func_800AE368): 8 u32 offsets (segment 5 addresses) to {display list, s32
// vertex count, s16 index map, s16 positions [3], s16 texture coordinates [2], s8 normals [3] (then the
// textures), skeleton, u16 skin table ("WEM\x85")}; each array runs to the next offset. The header itself is
// swapped by the caller (xg2_swap32s), which then relocates it.
void xg2_convert_skinned(u8* p, u32 size) {
    u32 off[8], sorted[9];
    for (int i = 0; i < 8; i++) sorted[i] = off[i] = Be32(p + i * 4) & 0xFFFFFF;
    xg2_convert_dls_seg(p, size, 5);
    sorted[8] = size;
    std::sort(sorted, sorted + 9);
    auto end = [&](u32 o) {
        for (u32 s : sorted)
            if (s > o) return s;
        return size;
    };
    for (int i = 0; i < 8; i++)
        if (off[i] >= size) {
            std::fprintf(stderr, "[xg2] skinned model: offset %d (%X) outside the file (%X)\n", i, off[i], size);
            return;
        }
    Swap32s(p + off[1], 1);
    for (int i : {2, 3, 4, 7}) Swap16s(p + off[i], (end(off[i]) - off[i]) / 2);
    ConvertSkeleton(p + off[6], end(off[6]) - off[6]);
}

// called by osPiStartDma after copying ROM [dev, dev + n) to dst
void xg2_convert_dma(u32 dev, void* dst, u32 n) {
    for (const Rule& r : gRules) {
        u32 lo = dev > r.start ? dev : r.start, hi = dev + n < r.end ? dev + n : r.end;
        if (lo >= hi) continue;
        if (r.kind == RULE_U32) {
            lo = r.start + ((lo - r.start + 3) & ~3u);
            for (u32 a = lo; a + 4 <= hi; a += 4) Swap32((u8*)dst + (a - dev));
        } else if (r.kind == RULE_FILE) {
            if (lo == r.start && hi == r.end) {
                r.convert((u8*)dst + (r.start - dev), r.end - r.start);
            } else {
                std::fprintf(stderr, "[xg2] %s read in pieces (%08X+%X): not converted\n", r.what, dev, n);
            }
        }
    }
}

// ROM offsets from the boot stub's file table (filled from the player's ROM)
extern s32 D_8004B680;  // music sequence table
extern s32 D_8004B658;  // file directory
extern s32 D_8004B650, D_8004B654;  // tree file read by func_80063CD8: ROM offset, size

// work out the ROM ranges of the files that are read raw (call after the data is filled from the ROM)
void xg2_assets_init(void) {
    unsigned size = 0;
    const u8* rom = xg2_rom(&size);
    // tables of 32-bit words: u32 count, u32 pad, then count 16-byte entries
    auto table = [&](u32 at, const char* what) {
        if (at + 8 > size) return;
        u32 n = Be32(rom + at);
        AddRule(at, at + 8 + n * 16, RULE_U32, what);
    };
    table((u32)D_8004B680, "music sequence table {offset, ?, size, ?}");
    table((u32)D_8004B658, "file directory {magic, unpacked size, packed size, end offset}");
    AddRule((u32)D_8004B650, (u32)D_8004B650 + (u32)D_8004B654, RULE_FILE, "tree file (func_80063CD8)",
            ConvertTree80063CD8);
    // packed files: a 24-byte header {1, 0, 0x18, 'COPY'/'LZSS'/'LHUF', size, packed size} (read by
    // func_800AB970, func_800AE1C8, ...). Their ROM offsets are in the boot stub's file table: find them there.
    int packed = 0;
    for (u32 a = 0x8004B400; a < 0x8004BA20; a += 4) {
        const u8* w = xg2_image(a, 4);
        if (!w) continue;
        u32 off = Be32(w);
        if (off == 0 || off + 24 > size) continue;
        const u8* h = rom + off;
        u32 magic = Be32(h + 12);
        if (Be32(h) == 1 && Be32(h + 4) == 0 && Be32(h + 8) == 0x18 &&
            (magic == 0x434F5059 || magic == 0x4C5A5353 || magic == 0x4C485546)) {
            AddRule(off, off + 24, RULE_U32, "packed file header");
            packed++;
        }
    }
    std::fprintf(stderr, "[xg2] %d packed files found in the file table\n", packed);
    if (std::getenv("XG2_LIST_RULES")) {
        for (const Rule& r : gRules) std::fprintf(stderr, "[xg2] rule %08X-%08X %s\n", r.start, r.end, r.what);
    }
}

void xg2_pcsfx_bank(u8* file);  // port/src/pcsfx.cpp: the PC version's sound effects (an option)

// alBnkfNew (libultra): turn the bank file's offsets into pointers; on PC also convert each field to PC
// byte order. table = ROM address of the matching sample (.tbl) file.
void func_8007D8CC(u8* P32 file, u32 table) {
    if (!Once(file)) return;
    Swap16(file + 0);  // revision
    Swap16(file + 2);  // bankCount
    s16 rev, n;
    std::memcpy(&rev, file, 2);
    std::memcpy(&n, file + 2, 2);
    if (rev != 0x4231) {  // AL_BANK_VERSION 'B1'
        std::fprintf(stderr, "[xg2] alBnkfNew: unexpected bank file revision %04X\n", (unsigned)(u16)rev);
        return;
    }
    for (int i = 0; i < n; i++) {
        if (u8* b = (u8*)Rel(file, file + 4 + i * 4)) PatchBank(b, file, table);
    }
    xg2_pcsfx_bank(file);
}

} // extern "C"
