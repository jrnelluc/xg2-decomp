// port/src/romdata.cpp: fill the game's global data from the player's own ROM at start-up.
//
// The build contains no game data. The data blob (port/gen/data64.asm) is zeroed storage laid out like the N64
// image; port/gen/data_recipe.c says, for every run of values, where it comes from in the N64 image and how
// to convert it (byte order, pointer widening). Here we read the ROM the player supplies, check that it is
// Extreme-G 2 (USA), unpack the code blocks (LZSS / LZHUF, the same formats as tools/lzss.py and
// tools/lhuf.py) and apply the recipe.
#include "romdata.h"
#include "p32.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <zip.h>  // libzip (built with libultraship): ROMs inside a .zip

namespace {

// Extreme-G 2 (USA): ROM size and header checksums (bytes 0x10-0x17)
constexpr size_t kRomSize = 12582912;
constexpr uint32_t kCrc1 = 0x5CD4150B, kCrc2 = 0x470CC2F1;

struct Region {
    uint32_t start;    // N64 address
    uint32_t size;     // bytes once unpacked
    uint32_t romOff;   // ROM offset of the data (boot stub) or of the block header
    int codec;         // 0 = stored, 1 = LZSS, 2 = LZHUF
};
// same table as port/gen_data.py REGIONS (docs/NOTES.md "Memory layout")
const Region kRegions[] = {
    { 0x8004B400, 0x8004BA20 - 0x8004B400, 0x1000, 0 },
    { 0x8004BA20, 305952, 0x162C, 1 },
    { 0x80096540, 127104, 0x2CBB4, 2 },
    { 0x800B55C0, 202876, 0x3D994, 2 },
    { 0x800E6E40, 545668, 0x54C24, 2 },
};

uint32_t Be32(const uint8_t* p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// LZSS (Okumura): N=4096, F=18, threshold 2, flag bits LSB first, window zeroed, starts at N-F
std::vector<uint8_t> UnLzss(const uint8_t* buf, size_t len, size_t outSize) {
    const int N = 4096, F = 18;
    std::vector<uint8_t> out;
    out.reserve(outSize);
    uint8_t win[N] = {};
    int r = N - F;
    size_t pos = 0;
    unsigned flags = 0, nbits = 0;
    while (out.size() < outSize) {
        if (nbits == 0) {
            if (pos >= len) break;
            flags = buf[pos++];
            nbits = 8;
        }
        int bit = flags & 1;
        flags >>= 1;
        nbits--;
        if (bit) {
            if (pos >= len) break;
            uint8_t c = buf[pos++];
            out.push_back(c);
            win[r] = c;
            r = (r + 1) % N;
        } else {
            if (pos + 1 >= len) break;
            int b1 = buf[pos], b2 = buf[pos + 1];
            pos += 2;
            int off = b1 | ((b2 & 0xF0) << 4), n = (b2 & 0x0F) + 3;
            for (int k = 0; k < n && out.size() < outSize; k++) {
                uint8_t c = win[(off + k) % N];
                out.push_back(c);
                win[r] = c;
                r = (r + 1) % N;
            }
        }
    }
    return out;
}

// LZHUF (Yoshizaki): adaptive Huffman + LZSS, N=4096, F=60, window zeroed (the game's func_8005B7D8)
class UnLzhuf {
    static constexpr int N = 4096, F = 60, THRESHOLD = 2, N_CHAR = 256 - THRESHOLD + F, T = N_CHAR * 2 - 1,
                         R = T - 1, MAX_FREQ = 0x8000;
    unsigned freq[T + 1];
    int prnt[T + N_CHAR], son[T];
    uint8_t dCode[256], dLen[256];
    const uint8_t* buf;
    size_t bitpos, nbitsTotal;

    int GetBit() {
        if (bitpos >= nbitsTotal) return 0;
        int b = (buf[bitpos >> 3] >> (7 - (bitpos & 7))) & 1;
        bitpos++;
        return b;
    }
    void Reconst() {
        int j = 0;
        for (int i = 0; i < T; i++) {
            if (son[i] >= T) {
                freq[j] = (freq[i] + 1) / 2;
                son[j] = son[i];
                j++;
            }
        }
        for (int i = 0, j2 = N_CHAR; j2 < T; i += 2, j2++) {
            unsigned f = freq[j2] = freq[i] + freq[i + 1];
            int k = j2 - 1;
            while (f < freq[k]) k--;
            k++;
            int l = j2 - k;
            std::memmove(&freq[k + 1], &freq[k], l * sizeof(freq[0]));
            freq[k] = f;
            std::memmove(&son[k + 1], &son[k], l * sizeof(son[0]));
            son[k] = i;
        }
        for (int i = 0; i < T; i++) {
            int k = son[i];
            if (k >= T) prnt[k] = i;
            else prnt[k] = prnt[k + 1] = i;
        }
    }
    void Update(int c) {
        if (freq[R] == MAX_FREQ) Reconst();
        c = prnt[c + T];
        do {
            unsigned k = ++freq[c];
            int l = c + 1;
            if (k > freq[l]) {
                while (k > freq[++l]) {}
                l--;
                freq[c] = freq[l];
                freq[l] = k;
                int i = son[c];
                prnt[i] = l;
                if (i < T) prnt[i + 1] = l;
                int j = son[l];
                son[l] = i;
                prnt[j] = c;
                if (j < T) prnt[j + 1] = c;
                son[c] = j;
                c = l;
            }
        } while ((c = prnt[c]) != 0);
    }

  public:
    std::vector<uint8_t> Run(const uint8_t* in, size_t len, size_t outSize) {
        static const uint8_t pLen[64] = { 3, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
                                          6, 6, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
                                          7, 7, 7, 7, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8 };
        static const uint8_t pCode[64] = {
            0x00, 0x20, 0x30, 0x40, 0x50, 0x58, 0x60, 0x68, 0x70, 0x78, 0x80, 0x88, 0x90, 0x94, 0x98, 0x9C,
            0xA0, 0xA4, 0xA8, 0xAC, 0xB0, 0xB4, 0xB8, 0xBC, 0xC0, 0xC2, 0xC4, 0xC6, 0xC8, 0xCA, 0xCC, 0xCE,
            0xD0, 0xD2, 0xD4, 0xD6, 0xD8, 0xDA, 0xDC, 0xDE, 0xE0, 0xE2, 0xE4, 0xE6, 0xE8, 0xEA, 0xEC, 0xEE,
            0xF0, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF
        };
        for (int s = 0; s < 64; s++) {
            for (int i = pCode[s]; i < pCode[s] + (1 << (8 - pLen[s])); i++) {
                dCode[i] = s;
                dLen[i] = pLen[s];
            }
        }
        for (int i = 0; i < N_CHAR; i++) {
            freq[i] = 1;
            son[i] = i + T;
            prnt[i + T] = i;
        }
        for (int i = 0, j = N_CHAR; j <= R; i += 2, j++) {
            freq[j] = freq[i] + freq[i + 1];
            son[j] = i;
            prnt[i] = prnt[i + 1] = j;
        }
        freq[T] = 0xFFFF;
        prnt[R] = 0;
        buf = in;
        bitpos = 0;
        nbitsTotal = len * 8;
        std::vector<uint8_t> out;
        out.reserve(outSize);
        std::vector<uint8_t> text(N, 0);
        int r = N - F;
        while (out.size() < outSize) {
            int c = son[R];
            while (c < T) c = son[c + GetBit()];
            c -= T;
            Update(c);
            if (c < 256) {
                out.push_back((uint8_t)c);
                text[r] = (uint8_t)c;
                r = (r + 1) & (N - 1);
            } else {
                int i = 0;
                for (int b = 0; b < 8; b++) i = (i << 1) | GetBit();
                int hi = dCode[i] << 6;
                for (int j = dLen[i] - 2; j > 0; j--) i = (i << 1) | GetBit();
                int start = (r - (hi | (i & 0x3F)) - 1) & (N - 1);
                int n = c - 255 + THRESHOLD;
                for (int k = 0; k < n && out.size() < outSize; k++) {
                    uint8_t ch = text[(start + k) & (N - 1)];
                    out.push_back(ch);
                    text[r] = ch;
                    r = (r + 1) & (N - 1);
                }
            }
        }
        return out;
    }
};

// ROM dumps come in three byte orders; make it big-endian (.z64)
bool NormaliseRom(std::vector<uint8_t>& rom) {
    if (rom.size() < 0x40) return false;
    uint32_t magic = Be32(rom.data());
    if (magic == 0x80371240) return true;
    if (magic == 0x37804012) {  // .v64: byte-swapped halfwords
        for (size_t i = 0; i + 1 < rom.size(); i += 2) std::swap(rom[i], rom[i + 1]);
        return true;
    }
    if (magic == 0x40123780) {  // .n64: little-endian words
        for (size_t i = 0; i + 3 < rom.size(); i += 4) {
            std::swap(rom[i], rom[i + 3]);
            std::swap(rom[i + 1], rom[i + 2]);
        }
        return true;
    }
    return false;
}

bool IsOurRom(const std::vector<uint8_t>& rom) {
    return rom.size() == kRomSize && Be32(&rom[0x10]) == kCrc1 && Be32(&rom[0x14]) == kCrc2;
}

std::vector<uint8_t> ReadFile(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// the unpacked N64 image regions
struct Image {
    std::vector<std::vector<uint8_t>> parts;
    const uint8_t* At(uint32_t addr, uint32_t len) const {
        for (size_t i = 0; i < parts.size(); i++) {
            const Region& r = kRegions[i];
            if (addr >= r.start && addr + len <= r.start + parts[i].size()) return &parts[i][addr - r.start];
        }
        return nullptr;
    }
};

// N64 pointer value -> PC address (a global or a function), else nullptr
void* Relocate(uint32_t v) {
    if (v == 0) return nullptr;
    const XG2DataFunc* fe = xg2_data_funcs + xg2_data_func_count;
    const XG2DataFunc* f =
        std::lower_bound(xg2_data_funcs, fe, v, [](const XG2DataFunc& a, uint32_t b) { return a.n64 < b; });
    if (f != fe && f->n64 == v) return f->pc;
    // every N64 RAM region is mirrored at the same size on PC (stored pointers stay 4 bytes): same offset
    for (unsigned i = 0; i < xg2_data_seg_count; i++) {
        const XG2DataSeg& s = xg2_data_segs[i];
        if (v >= s.start && v < s.end) return s.pc + (v - s.start);
    }
    return nullptr;
}

// kept after loading: the ROM (for PI DMA) and the unpacked image (for library tables such as sins())
std::vector<uint8_t> gRom;
Image gImg;
unsigned gIntPointers = 0;

// ---------------------------------------------------------------- conversion map (developer aid, XG2_AUDIT)
// What each byte of static data was converted as, so the renderer's audit can check every use of data against
// its conversion (vertices left as ROM bytes, a texture swapped as 32-bit words, ...). Kinds (bit flags, the
// renderer's xg2_audit_* code uses the same numbers): 1 ROM bytes left as they are (non-zero), 2 typed u16,
// 4 typed 32/64-bit or pointer, 8 auto-typed 32-bit, 16 display list, 32 vertices, 64 matrix/viewport,
// 128 texture or palette bytes kept. 0: zero in the ROM (filled at run time) or not described.
std::vector<std::vector<uint16_t>> gKind;
bool AuditOn() {
    static const bool on = std::getenv("XG2_AUDIT") != nullptr;
    return on;
}
// the bytes as the port left them (after the fill and its fix-ups, or a conversion by use): a byte that differs
// now was rewritten by the game, so its kinds are stale
std::vector<std::vector<uint8_t>> gSnap;
std::vector<std::pair<const uint8_t*, uint32_t>> gResnap;  // converted by use since the last query
void SnapPc(const uint8_t* p, uint32_t len) {
    if (gSnap.size() != xg2_data_seg_count) gSnap.resize(xg2_data_seg_count);
    for (unsigned i = 0; i < xg2_data_seg_count; i++) {
        const XG2DataSeg& s = xg2_data_segs[i];
        uint32_t segLen = s.end - s.start;
        if (p + len <= s.pc || p >= s.pc + segLen) continue;
        if (gSnap[i].empty()) gSnap[i].assign(s.pc, s.pc + segLen);
        uint32_t lo = p > s.pc ? (uint32_t)(p - s.pc) : 0, hi = std::min<uint32_t>(segLen, (uint32_t)(p + len - s.pc));
        std::memcpy(gSnap[i].data() + lo, s.pc + lo, hi - lo);
    }
}
void SnapN64(uint32_t lo, uint32_t hi) {
    if (!AuditOn()) return;
    for (unsigned i = 0; i < xg2_data_seg_count; i++) {
        const XG2DataSeg& s = xg2_data_segs[i];
        uint32_t a = std::max(lo, s.start), b = std::min(hi, s.end);
        if (a < b) SnapPc(s.pc + (a - s.start), b - a);
    }
}
void ResnapPending() {
    for (auto& r : gResnap) SnapPc(r.first, r.second);
    gResnap.clear();
}
bool Unchanged(unsigned seg, uint32_t off) {
    return seg >= gSnap.size() || gSnap[seg].empty() || gSnap[seg][off] == xg2_data_segs[seg].pc[off];
}
void TagN64(uint32_t a, uint32_t len, uint16_t kind, bool add = false) {
    if (!AuditOn()) return;
    // only the static data the ROM fills (kRegions); the heap is reused by every file the game loads
    if (a < kRegions[0].start || a >= kRegions[4].start + kRegions[4].size) return;
    if (gKind.size() != xg2_data_seg_count) gKind.resize(xg2_data_seg_count);
    for (unsigned i = 0; i < xg2_data_seg_count; i++) {
        const XG2DataSeg& s = xg2_data_segs[i];
        if (a < s.start || a >= s.end) continue;
        if (gKind[i].empty()) gKind[i].assign(s.end - s.start, 0);
        uint32_t off = a - s.start, n = std::min<uint32_t>(len, s.end - a);
        if (add) {
            // conversions by use (16 and up) add to each other (one block used two ways shows both) and
            // replace "ROM bytes"
            for (uint32_t j = off; j < off + n; j++) gKind[i][j] = (gKind[i][j] & ~1) | kind;
        } else {
            std::fill(gKind[i].begin() + off, gKind[i].begin() + off + n, kind);
        }
        return;
    }
}

// ---------------------------------------------------------------- fix-ups after the fill
// Data the typed recipe cannot describe (structures reached only through pointers, unnamed tables) is
// converted here, in place, from the big-endian bytes the fill copied. Each fix-up checks the bytes are
// still big-endian first, so running it twice is harmless.
bool IsFuncStart(uint32_t v) {
    const XG2DataFunc* fe = xg2_data_funcs + xg2_data_func_count;
    const XG2DataFunc* f =
        std::lower_bound(xg2_data_funcs, fe, v, [](const XG2DataFunc& a, uint32_t b) { return a.n64 < b; });
    return f != fe && f->n64 == v;
}
void FixPtr(uint8_t* p) {  // big-endian N64 address -> PC pointer
    uint32_t v = Be32(p);
    uint32_t q = xg2_p32_encode(Relocate(v));
    std::memcpy(p, &q, 4);
}
void FixU32(uint8_t* p) {
    uint32_t v = Be32(p);
    std::memcpy(p, &v, 4);
}
void FixU16(uint8_t* p) {
    uint16_t v = (uint16_t)(p[0] << 8 | p[1]);
    std::memcpy(p, &v, 2);
}

// overlay 1 menu nodes (passed to func_800C9138; layout from func_800C3A44):
//   {fn; s32 f4, f8; entry *entries; s32 count; s32 f14[4]; u16 f24..f2E; s32 f30, f34, f38}  (60 bytes)
//   entry {u32 value; u8 b[4]}  (8 bytes), count of them at `entries`
// (800E1840: the driver/vehicle select's R menu, func_800BA608 -> handler 800BD958, 14 entries. Missing in 1.0.0
// and 1.0.1: its title id 110 stayed big-endian, 0x6E000000, which func_80061894 passed on as a pointer, and
// func_800C1594 crashed reading it (issue #5). A scan of overlay 1's data finds no other node shape missing.)
const uint32_t kMenuNodes[] = { 0x800E1794, 0x800E1840, 0x800E1BB4, 0x800E1EF0, 0x800E3848, 0x800E38B4,
                                0x800E3908, 0x800E3964, 0x800E39B8, 0x800E3A44, 0x800E3BBC, 0x800E3BF8,
                                0x800E3C34, 0x800E3D28, 0x800E3D94, 0x800E3E00, 0x800E3F10, 0x800E3F5C,
                                0x800E3FA8, 0x800E4010, 0x800E4064, 0x800E40B8 };
void FixMenus(uint32_t lo, uint32_t hi) {
    for (uint32_t a : kMenuNodes) {
        if (a < lo || a >= hi) continue;
        uint8_t* n = (uint8_t*)Relocate(a);
        if (!n || !IsFuncStart(Be32(n))) continue;  // not big-endian (already converted) or not a node
        uint32_t entries = Be32(n + 12), count = Be32(n + 16);
        FixPtr(n);
        // the title (f4) is a text id or, for 800E1EF0 (func_800C1408's message box), a pointer to its text
        // buffer 800E4738 (func_80061894 passes pointers through)
        if (Be32(n + 4) >= 0x80000000u) FixPtr(n + 4);
        else FixU32(n + 4);
        FixU32(n + 8);
        FixPtr(n + 12);
        for (int i = 4; i < 9; i++) FixU32(n + i * 4);
        for (int i = 0; i < 6; i++) FixU16(n + 36 + i * 2);
        for (int i = 12; i < 15; i++) FixU32(n + i * 4);
        if (uint8_t* e = entries ? (uint8_t*)Relocate(entries) : nullptr) {
            for (uint32_t i = 0; i < count && i < 64; i++) {
                // the fill may have converted an entry as part of a neighbouring global the recipe sized up to
                // the next symbol (the u16 string D_800E1B68 swallows 800E1BAC, the intro ring's entry, and
                // turned its texture byte 7 into 0): start again from the ROM bytes
                if (const uint8_t* rom = gImg.At(entries + i * 8, 8)) std::memcpy(e + i * 8, rom, 8);
                if (Be32(e + i * 8) < 0x10000) FixU32(e + i * 8);  // still big-endian: small numbers
            }
        }
    }
    // entry tables that func_800C1408 puts into node 800E1EF0 at run time (the node's own pointer is 0):
    // the password letters (29) and the name letters (36); their ids are the characters typed. The results
    // screen's options: 800CD200 points node 800E3F10 at one of 800E3E44 (1 entry), 800E3E4C (2) or 800E3E5C
    // (4 entries); unconverted, its handler 800D2F2C saw ids like 0x01000000 and no
    // option did anything
    static const uint32_t kRuntimeEntries[][2] = { { 0x800E1E08, 29 }, { 0x800E1CE8, 36 },
                                                   { 0x800E3E44, 1 },  { 0x800E3E4C, 2 }, { 0x800E3E5C, 4 } };
    for (const auto& t : kRuntimeEntries) {
        if (t[0] < lo || t[0] >= hi) continue;
        if (uint8_t* e = (uint8_t*)Relocate(t[0])) {
            for (uint32_t i = 0; i < t[1]; i++) {
                if (Be32(e + i * 8) < 0x10000) FixU32(e + i * 8);
            }
        }
    }
}

// ---------------------------------------------------------------- automatic typing
// Data the C declares loosely (u8[]) is copied unconverted. Most of it is really 32-bit: floats, N64 pointers,
// small integers. A block whose non-zero big-endian words are nearly all of those kinds, with a real share of
// floats or pointers, is converted as 32-bit words (pointers relocated). Byte data (textures, colours, text)
// almost never passes: random bytes rarely look like floats, and palette indices are small but never
// floats or pointers.
enum WordKind { W_ZERO, W_PTR, W_FLOAT, W_SMALL, W_OTHER };
WordKind Classify(uint32_t w) {
    if (w == 0) return W_ZERO;
    if (w >= 0x80000000u && w < 0x80800000u) return W_PTR;
    if (w < 0x10000u || w >= 0xFFFF0000u) return W_SMALL;
    uint32_t e = (w >> 23) & 0xFF;
    if (e >= 0x70 && e <= 0x90) return W_FLOAT;  // magnitude about 1e-5 .. 1e5
    return W_OTHER;
}

bool Looks32(const uint8_t* p, uint32_t nwords) {
    uint32_t nz = 0, good = 0, strong = 0, ptrs = 0;
    for (uint32_t i = 0; i < nwords; i++) {
        WordKind k = Classify(Be32(p + i * 4));
        if (k == W_ZERO) continue;
        nz++;
        if (k != W_OTHER) good++;
        if (k == W_PTR || k == W_FLOAT) strong++;
        if (k == W_PTR) ptrs++;
    }
    if (nz >= 4 && good * 100 >= nz * 95 && strong * 4 >= nz) return true;
    // tables of records with a pointer (handler) and small integers, e.g. the list at 800E4234: every word
    // small or a pointer, and some pointers
    return nz >= 8 && good == nz && ptrs >= 1;
}

void Convert32(uint8_t* p, uint32_t nwords) {
    for (uint32_t i = 0; i < nwords; i++) {
        uint32_t w = Be32(p + i * 4);
        uint32_t out = w;
        if (w >= 0x80000000u && w < 0x80800000u) {
            if (void* q = Relocate(w)) out = xg2_p32_encode(q);
        }
        std::memcpy(p + i * 4, &out, 4);
    }
}

// Text inside blocks AutoTypeStatic converts: overlay 2's rodata packs the text-printer format strings
// (func_80066574) between float constants and jump tables, all one byte-declared block, and the floats made it
// convert as 32-bit, reversing the strings in 4-byte groups. "/mclzprszprs" read as "lcm/srpz..." made the end
// credits (func_8010ACFC, attract mode after ~5 min) pass the number 15 as a string pointer: crash (12-07).
// Found by scanning every auto-typed block for NUL-terminated text: these are the only real strings.
const uint32_t kTextData[][2] = {
    { 0x800E7BF0, 0x10 },  // "/mzclrs", "/mzcrs" (func_80109988, func_8010ACFC)
    { 0x800E7C3C, 0x1C },  // "/mclzprszprs", "/mzc", "lrs" (func_8010ACFC: end credits)
};

bool InTextData(uint32_t a) {
    for (const auto& t : kTextData)
        if (a >= t[0] && a < t[0] + t[1]) return true;
    return false;
}

void AutoTypeStatic(uint32_t lo, uint32_t hi, const std::vector<std::pair<uint8_t*, uint32_t>>& keep) {
    int blocks = 0;
    uint32_t bytes = 0;
    std::string names;
    for (unsigned i = 0; i < xg2_data_op_count; i++) {
        const XG2DataOp& op = xg2_data_ops[i];
        if ((op.kind != XG2_KIND_RAW && op.kind != 1) || op.n64 < lo || op.n64 >= hi) continue;
        uint32_t skip = (4 - (op.n64 & 3)) & 3;
        if (op.count < skip + 16) continue;
        uint8_t* p = op.pc + skip;
        uint32_t n = (op.count - skip) / 4;
        bool touched = false;  // anything here already handled (display lists, vertices, textures)?
        for (auto& k : keep) {
            if (k.first < p + n * 4 && p < k.first + k.second) touched = true;
        }
        if (touched) continue;
        if (!Looks32(p, n)) {
            // developer aid: XG2_SMALL_REPORT lists blocks left as bytes that look like small big-endian
            // integers (tables the C declares as u8[]; the auto-typing needs floats or pointers to act)
            static const bool report = std::getenv("XG2_SMALL_REPORT") != nullptr;
            if (report) {
                uint32_t nz = 0, small = 0, kinds[5] = {};
                for (uint32_t w = 0; w < n; w++) {
                    uint32_t v = Be32(p + w * 4);
                    kinds[Classify(v)]++;
                    if (v == 0) continue;
                    nz++;
                    if (v < 0x10000u || v >= 0xFFFF0000u) small++;
                }
                if (nz >= 8 && small * 100 >= nz * 40)
                    std::fprintf(stderr, "[xg2] small-int block %08X (%u bytes, %u/%u small; ptr %u float %u other %u)\n",
                                 op.n64 + skip, n * 4, small, nz, kinds[W_PTR], kinds[W_FLOAT], kinds[W_OTHER]);
            }
            continue;
        }
        // text the C declares as bytes can share a block with the 32-bit constants around it: keep it as bytes
        for (uint32_t w = 0; w < n; w++) {
            if (!InTextData(op.n64 + skip + w * 4)) Convert32(p + w * 4, 1);
        }
        TagN64(op.n64 + skip, n * 4, 8);
        blocks++;
        bytes += n * 4;
        if (names.size() < 600) {
            char b[16];
            std::snprintf(b, sizeof b, " %08X", op.n64 + skip);
            names += b;
        }
    }
    std::fprintf(stderr, "[xg2] auto-typed %d blocks (%u bytes) as 32-bit data in %08X-%08X:%s\n", blocks, bytes,
                 lo, hi, names.c_str());
}

} // namespace

int Xg2ConvertStaticDls(unsigned lo, unsigned hi, std::vector<std::pair<uint8_t*, uint32_t>>* keep);
extern "C" void* xg2_n64_to_pc(unsigned int addr);
extern "C" int xg2_n64_is_raw(unsigned int addr);

namespace {

void ApplyFixups(uint32_t lo, uint32_t hi) {
    FixMenus(lo, hi);
    std::vector<std::pair<uint8_t*, uint32_t>> keep;
    int n = Xg2ConvertStaticDls(lo, hi, &keep);
    std::fprintf(stderr, "[xg2] %d static display lists converted in %08X-%08X\n", n, lo, hi);
    // static vertices that only code hands to G_VTX (no static display list points at them):
    // {s16 x, y, z; u16 flag; s16 s, t; u8 rgba[4]}
    static const uint32_t kCodeVertices[][2] = {
        { 0x800B2D28, 4 },  // func_8009BB50
        { 0x800B3450, 4 },  // func_800A6F58 (a textured quad)
        { 0x800E3688, 5 },  // func_800C6EB8 (the menu wipe)
        { 0x8015D178, 32 },  // func_8012E408 and the quads after it (8015D1B8-8015D377, found by XG2_AUDIT)
        { 0x80160530, 4 },  // func_801491B0 (light beams along the track)
        { 0x80160570, 4 },  // func_80149DAC
    };
    for (const auto& v : kCodeVertices) {
        if (v[0] < lo || v[0] >= hi || !xg2_n64_is_raw(v[0])) continue;
        uint8_t* p = (uint8_t*)xg2_n64_to_pc(v[0]);
        bool done = false;
        for (auto& k : keep)
            if (k.first < p + v[1] * 16 && p < k.first + k.second) done = true;
        if (done) {
            std::fprintf(stderr, "[xg2] code vertices %08X already converted\n", v[0]);
            continue;
        }
        std::fprintf(stderr, "[xg2] code vertices %08X swapped\n", v[0]);
        for (uint32_t i = 0; i < v[1] * 16; i += 16)
            for (int k = 0; k < 12; k += 2) std::swap(p[i + k], p[i + k + 1]);
        keep.push_back({ p, v[1] * 16 });
        TagN64(v[0], v[1] * 16, 32, true);
    }
    AutoTypeStatic(lo, hi, keep);
}

// fill the globals in N64 range [lo, hi) from the unpacked image
void ApplyOps(const Image& img, uint32_t lo, uint32_t hi) {
    for (unsigned i = 0; i < xg2_data_op_count; i++) {
        const XG2DataOp& op = xg2_data_ops[i];
        if (op.n64 < lo || op.n64 >= hi) continue;
        unsigned elem = op.kind == XG2_KIND_PTR ? 4 : op.kind == XG2_KIND_RAW ? 1 : op.kind;
        const uint8_t* src = img.At(op.n64, elem * op.count);
        if (src == nullptr) continue;
        uint8_t* dst = op.pc;
        for (unsigned n = 0; n < op.count; n++, src += elem) {
            switch (op.kind) {
                case XG2_KIND_RAW:
                case 1:
                    *dst++ = *src;
                    break;
                case 2: {
                    uint16_t v = (uint16_t)(src[0] << 8 | src[1]);
                    std::memcpy(dst, &v, 2);
                    dst += 2;
                    break;
                }
                case 4: {
                    uint32_t v = Be32(src);
                    // an integer holding an N64 RAM address (pointers kept in s32/u32 globals): relocate it.
                    // Genuine integers in this range (about -2.1e9) or floats (about -1e-38) do not occur.
                    if (v >= 0x8004B400u && v < 0x80800000u) {
                        if (void* p = Relocate(v)) {
                            v = xg2_p32_encode(p);
                            gIntPointers++;
                        }
                    }
                    std::memcpy(dst, &v, 4);
                    dst += 4;
                    break;
                }
                case 8: {
                    uint64_t v = (uint64_t)Be32(src) << 32 | Be32(src + 4);
                    std::memcpy(dst, &v, 8);
                    dst += 8;
                    break;
                }
                case XG2_KIND_PTR: {
                    uint32_t v = Be32(src);
                    // an N64 address becomes the PC address; anything else is a number kept as is
                    // (4 bytes in both builds: the game's pointers are 4 bytes, docs/PORT_64BIT.md)
                    uint32_t out = (v >= 0x80000000u && v < 0x80800000u) ? xg2_p32_encode(Relocate(v)) : v;
                    std::memcpy(dst, &out, 4);
                    dst += 4;
                    break;
                }
            }
        }
        if (AuditOn()) {
            if (op.kind == XG2_KIND_RAW || op.kind == 1) {
                for (unsigned n = 0; n < op.count;) {  // runs of non-zero / zero bytes
                    unsigned e = n;
                    bool nz = op.pc[n] != 0;
                    while (e < op.count && (op.pc[e] != 0) == nz) e++;
                    TagN64(op.n64 + n, e - n, nz ? 1 : 0);
                    n = e;
                }
            } else {
                TagN64(op.n64, (op.kind == XG2_KIND_PTR ? 4 : elem) * op.count, op.kind == 2 ? 2 : 4);
            }
        }
    }
}

} // namespace

extern "C" unsigned int xg2_pc_to_n64(const void* p);

// LZHUF stream at ROM offset rom -> size bytes at dst, with the port's decoder (verified against tools/lhuf.py)
extern "C" int xg2_unlzhuf(uint32_t rom, void* dst, uint32_t size) {
    static const bool game = std::getenv("XG2_GAME_LZHUF") != nullptr;  // developer: let the game's decoder run
    if (game) {
        // and compare its previous output with the port's decoder (the game writes after this returns)
        static std::vector<uint8_t> want;
        static uint8_t* prevDst = nullptr;
        static uint32_t prevRom = 0;
        if (prevDst) {
            size_t bad = 0, first = (size_t)-1;
            for (size_t i = 0; i < want.size(); i++)
                if (prevDst[i] != want[i]) {
                    if (first == (size_t)-1) first = i;
                    bad++;
                }
            std::fprintf(stderr, "[xg2] LZHUF check ROM %08X (%zu bytes): %zu differ, first at %zX\n", prevRom,
                         want.size(), bad, first);
        }
        rom &= 0x0FFFFFFF;
        prevDst = nullptr;
        if (rom < gRom.size()) {
            want = UnLzhuf().Run(&gRom[rom], gRom.size() - rom, size);
            prevDst = (uint8_t*)dst;
            prevRom = rom;
        }
        return 0;
    }
    rom &= 0x0FFFFFFF;
    if (rom >= gRom.size()) return 0;
    std::vector<uint8_t> out = UnLzhuf().Run(&gRom[rom], gRom.size() - rom, size);
    std::memcpy(dst, out.data(), out.size());
    return out.size() == size;
}

// the game's byte-at-a-time LZHUF stream (func_8005B7D8 starts one at a ROM offset, func_8005B864 returns
// the next byte; used for compressed meshes, func_800DA8E8): the game's decoder misdecodes when built for
// PC, so the port unpacks ahead with its own and hands out the bytes
namespace {
std::vector<uint8_t> gStream;
size_t gStreamPos = 0;
uint32_t gStreamRom = 0;
size_t gStreamAhead = 0;
}  // namespace

extern "C" int xg2_lzhuf_stream_begin(uint32_t rom) {
    static const bool game = std::getenv("XG2_GAME_LZHUF") != nullptr;
    if (game) return 0;
    rom &= 0x0FFFFFFF;
    if (rom >= gRom.size()) return 0;
    gStreamRom = rom;
    gStreamAhead = 0x20000;  // ahead of need; doubled when the game reads past it (track geometry is larger)
    gStream = UnLzhuf().Run(&gRom[rom], gRom.size() - rom, gStreamAhead);
    gStreamPos = 0;
    return 1;
}

extern "C" int xg2_lzhuf_stream_active(void) {
    static const bool game = std::getenv("XG2_GAME_LZHUF") != nullptr;
    return !game;
}

extern "C" int xg2_lzhuf_stream_byte(void) {
    if (gStreamPos >= gStream.size() && gStream.size() == gStreamAhead && gStreamAhead < 0x1000000) {
        gStreamAhead *= 2;
        gStream = UnLzhuf().Run(&gRom[gStreamRom], gRom.size() - gStreamRom, gStreamAhead);
    }
    return gStreamPos < gStream.size() ? gStream[gStreamPos++] : 0;
}

// overlay start + the size the game passes when loading it (D_0001F080, D_00031880, D_00085388)
static const uint32_t kOverlays[][2] = { { 0x80096540, 0x1F080 }, { 0x800B55C0, 0x31880 }, { 0x800E6E40, 0x85388 } };
// Which overlays are in memory. While one is not, the game uses its area as heap: the menus' (overlay 1) during
// a race (func_8004D3A8 in 80052F5C), overlay 2's in the menus (unpacked into: func_8005B224). What is there then
// is not the overlay's data, so what the recipe says about those addresses does not hold (xg2_is_native16: the
// headlamp's icon, loaded where the menus keep 16-bit tables, had its palette read as PC-order numbers and was
// drawn in scrambled colours; xg2_n64_is_raw, xg2_n64_is_typed). The game's other pool starts at 801A3000, past
// every overlay (func_8004D358), and overlay 0 stays loaded from boot on.
static std::atomic<bool> sOverlayLive[3];
static int OverlayAt(uint32_t n64) {
    for (int i = 0; i < 3; i++)
        if (n64 >= kOverlays[i][0] && n64 - kOverlays[i][0] < kOverlays[i][1]) return i;
    return -1;
}
static void OverlayGone(int at) {  // (said once per change, to follow it in the log)
    if (at >= 0 && sOverlayLive[at].exchange(false))
        std::fprintf(stderr, "[xg2] overlay %08X's area is heap now\n", kOverlays[at][0]);
}
// the game gives out [p, p + bytes) from one of its pools (xg2_heap_alloc): an overlay's area in use as heap
extern "C" void xg2_area_reused(const void* p) {
    if (!sOverlayLive[0] && !sOverlayLive[1] && !sOverlayLive[2]) return;
    OverlayGone(OverlayAt(xg2_pc_to_n64(p)));
}
// 1 if addr is in an overlay's area while that overlay is not loaded
static bool InUnloadedOverlay(uint32_t n64) {
    const int at = OverlayAt(n64);
    return at >= 0 && !sOverlayLive[at];
}

// the game loads an overlay (its code block) into its RAM area: on PC the code is built in, so reset the
// area to the overlay's starting data instead (zero, then refill from the ROM). Returns 1 if dst is an overlay.
extern "C" int xg2_overlay_load(void* dst, uint32_t size) {
    // (the same address with another size is an ordinary unpack into the heap that shares overlay 2's area)
    uint32_t a = xg2_pc_to_n64(dst);
    for (int k = 0; k < 3; k++) {
        const uint32_t* o = kOverlays[k];
        uint32_t ov = o[0];
        if (a != ov || size != o[1]) continue;
        sOverlayLive[k] = true;
        for (unsigned i = 0; i < xg2_data_seg_count; i++) {
            const XG2DataSeg& sg = xg2_data_segs[i];
            if (sg.start == ov) {
                std::memset(sg.pc, 0, sg.end - sg.start);
                ApplyOps(gImg, sg.start, sg.end);
                ApplyFixups(sg.start, sg.end);
                SnapN64(sg.start, sg.end);
                std::fprintf(stderr, "[xg2] overlay %08X loaded (data reset)\n", ov);
                return 1;
            }
        }
    }
    OverlayGone(OverlayAt(a));  // something else unpacked into its area: heap now
    return 0;
}

extern "C" void* xg2_n64_to_pc(unsigned int addr) {
    return Relocate(addr);
}

// an unknown loaded file: convert it as 32-bit data if it clearly is (see Looks32); returns 1 if it did
extern "C" int xg2_autotype_buffer(void* data, unsigned size) {
    uint8_t* p = (uint8_t*)data;
    if (size < 16 || !Looks32(p, size / 4)) return 0;
    Convert32(p, size / 4);
    return 1;
}

// 1 if addr is static data the C types (u16, u32, pointers), i.e. converted by type when it was filled
// (not while the address is heap: an overlay's area when the overlay is not loaded)
extern "C" int xg2_n64_is_typed(unsigned int addr) {
    if (InUnloadedOverlay(addr)) return 0;
    for (unsigned i = 0; i < xg2_data_op_count; i++) {
        const XG2DataOp& op = xg2_data_ops[i];
        if (op.kind == XG2_KIND_RAW || op.kind == 1) continue;
        unsigned elem = op.kind == XG2_KIND_PTR ? 4 : op.kind;
        if (addr >= op.n64 && addr < op.n64 + op.count * elem) return 1;
    }
    return 0;
}

extern "C" int xg2_n64_is_raw(unsigned int addr) {
    if (InUnloadedOverlay(addr)) return 0;
    for (unsigned i = 0; i < xg2_data_op_count; i++) {
        const XG2DataOp& op = xg2_data_ops[i];
        if (addr >= op.n64 && addr < op.n64 + op.count && (op.kind == XG2_KIND_RAW || op.kind == 1)) return 1;
    }
    return 0;
}

// for the renderer: 1 if the halfwords at p are numbers the game stored itself (PC byte order), not N64-order bytes.
// That is data typed u16 in the recipe, and the HUD palettes func_80102850 (overlay 2) builds with u16 copies on the
// heap: D_80168FBC (32 bytes per player, count D_80091968), D_80168FB8 and D_80168FB4 (0x800 bytes each)
extern "C" unsigned int xg2_pc_to_n64(const void* p);
extern "C" int xg2_is_native16(const void* p) {
    const uint8_t* b = (const uint8_t*)p;
    static const struct { unsigned ptr, count, unit; } kHeap[] = {
        {0x80168FBC, 0x80091968, 32}, {0x80168FB8, 0, 0x800}, {0x80168FB4, 0, 0x800}};
    for (const auto& h : kHeap) {
        // (the pointers are overlay 2's: only while it is loaded. In the menus its area is heap, and whatever
        // is in those 4 bytes then is no pointer to a palette)
        if (InUnloadedOverlay(h.ptr)) break;
        // (the game keeps these pointers in 4-byte slots: P32. Read as 8 bytes in the 64-bit build, the next
        // global came along, no palette matched, and the speed and shield bars were drawn in scrambled colours)
        const uint8_t* base = *(const uint8_t* P32 const*)xg2_n64_to_pc(h.ptr);
        unsigned size = h.count ? *(const int32_t*)xg2_n64_to_pc(h.count) * h.unit : h.unit;
        if (base != nullptr && b >= base && b < base + size) return 1;
    }
    unsigned addr = xg2_pc_to_n64(p);
    if (addr == 0) return 0;
    // the u16 ranges of the recipe, sorted and merged once (the renderer asks for every palette it loads: a scan
    // of all the recipe's entries each time took a quarter of the render thread's time at high frame rates)
    static const std::vector<std::pair<unsigned, unsigned>> sU16 = [] {  // [start, end) N64 addresses
        std::vector<std::pair<unsigned, unsigned>> v;
        for (unsigned i = 0; i < xg2_data_op_count; i++) {
            const XG2DataOp& op = xg2_data_ops[i];
            if (op.kind == 2 && op.count != 0) v.push_back({ op.n64, op.n64 + op.count * 2 });
        }
        std::sort(v.begin(), v.end());
        size_t n = 0;
        for (size_t i = 0; i < v.size(); i++) {
            if (n > 0 && v[i].first <= v[n - 1].second) {
                v[n - 1].second = (std::max)(v[n - 1].second, v[i].second);
            } else {
                v[n++] = v[i];
            }
        }
        v.resize(n);
        return v;
    }();
    auto it = std::upper_bound(sU16.begin(), sU16.end(), std::make_pair(addr, 0xFFFFFFFFu));
    if (it == sU16.begin() || addr >= (it - 1)->second) return 0;
    // an overlay's area in use as heap: what the game loaded there is not that overlay's 16-bit data
    if (InUnloadedOverlay(addr)) {
        static unsigned sSaid[8], sSaidN = 0;  // (render thread only) the first few, once each, for the log
        if (sSaidN < 8 && std::find(sSaid, sSaid + sSaidN, addr) == sSaid + sSaidN) {
            sSaid[sSaidN++] = addr;
            std::fprintf(stderr, "[xg2] palette at %08X: heap in an unloaded overlay's area, read as bytes\n", addr);
        }
        return 0;
    }
    return 1;
}

extern "C" unsigned int xg2_pc_to_n64(const void* p) {
    for (unsigned i = 0; i < xg2_data_seg_count; i++) {
        const XG2DataSeg& s = xg2_data_segs[i];
        if ((const unsigned char*)p >= s.pc && (const unsigned char*)p < s.pc + (s.end - s.start)) {
            return s.start + (unsigned)((const unsigned char*)p - s.pc);
        }
    }
    return 0;
}

// conversion map (XG2_AUDIT): record how bytes at p were converted (ignored outside static data). The bytes are
// converted after this call, so their snapshot is refreshed at the next query (ResnapPending).
extern "C" void xg2_tag_static(const void* p, unsigned len, int kind) {
    if (!AuditOn() || p == nullptr) return;
    if (unsigned a = xg2_pc_to_n64(p)) {
        TagN64(a, len, (uint16_t)kind, true);
        gResnap.push_back({ (const uint8_t*)p, len });
    }
}

// conversion map (XG2_AUDIT): the kinds of the bytes at p (OR of the bit flags), -1 if p is not static data.
// Bytes the game has rewritten since the port filled or converted them (memory reused for loaded files) no
// longer hold what their kinds describe and count as kind 0.
extern "C" int xg2_static_kind(const void* p, unsigned len) {
    if (!AuditOn() || p == nullptr) return -1;
    ResnapPending();
    for (unsigned i = 0; i < xg2_data_seg_count && i < gKind.size(); i++) {
        const XG2DataSeg& s = xg2_data_segs[i];
        const uint8_t* b = (const uint8_t*)p;
        if (b < s.pc || b >= s.pc + (s.end - s.start)) continue;
        if (gKind[i].empty()) return 0;
        uint32_t off = (uint32_t)(b - s.pc), n = std::min<uint32_t>(len, (s.end - s.start) - off);
        uint32_t a = s.start + off;
        if (a < kRegions[0].start || a >= kRegions[4].start + kRegions[4].size) return -1;  // not ROM-filled
        // a block mostly rewritten is memory the game reused for something it loaded: the bytes that happen to
        // match the old contents say nothing either
        uint32_t changed = 0;
        for (uint32_t j = 0; j < n; j++) changed += !Unchanged(i, off + j);
        if (changed * 8 >= n) return 0;
        int k = 0;
        for (uint32_t j = 0; j < n; j++)
            if (Unchanged(i, off + j)) k |= gKind[i][off + j];
        return k;
    }
    return -1;
}

// conversion map (XG2_AUDIT): of the bytes at p, how many have any of the kinds in mask, and the offset of the first
extern "C" unsigned xg2_static_kind_span(const void* p, unsigned len, int mask, unsigned* first) {
    *first = 0;
    unsigned count = 0;
    for (unsigned i = 0; i < xg2_data_seg_count && i < gKind.size(); i++) {
        const XG2DataSeg& s = xg2_data_segs[i];
        const uint8_t* b = (const uint8_t*)p;
        if (b < s.pc || b >= s.pc + (s.end - s.start) || gKind[i].empty()) continue;
        uint32_t off = (uint32_t)(b - s.pc), n = std::min<uint32_t>(len, (s.end - s.start) - off);
        for (uint32_t j = 0; j < n; j++)
            if ((gKind[i][off + j] & mask) && Unchanged(i, off + j)) {
                if (count++ == 0) *first = j;
            }
    }
    return count;
}

extern "C" const unsigned char* xg2_rom(unsigned* size) {
    if (size) *size = (unsigned)gRom.size();
    return gRom.data();
}

extern "C" const unsigned char* xg2_image(unsigned addr, unsigned len) {
    return gImg.At(addr, len);
}

namespace {

// our own copy of the player's ROM (Xg2InstallRom), in the game's folder
const std::filesystem::path kRomCopy = std::filesystem::path("rom") / "xg2.z64";

bool IsZipName(const std::string& path) {
    // (u8string: path::string() throws on Windows for a name the code page cannot hold)
    auto u8 = std::filesystem::u8path(path).extension().u8string();
    std::string ext(u8.begin(), u8.end());
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    return ext == ".zip";
}

bool IsRomFileName(const char* name) {  // .z64, .n64, .v64
    std::string n = name ? name : "";
    std::transform(n.begin(), n.end(), n.begin(), ::tolower);
    auto ends = [&n](const char* e) { return n.size() >= 4 && n.compare(n.size() - 4, 4, e) == 0; };
    return ends(".z64") || ends(".n64") || ends(".v64");
}

// the N64 ROMs inside a .zip (read into memory first: libzip's own file open takes ANSI paths), big-endian.
// named: only the files named as ROMs are unpacked (the ROM picker's search, over every zip it finds)
std::vector<std::vector<uint8_t>> RomsInZip(const std::string& path, std::string* err, bool named = false) {
    std::vector<std::vector<uint8_t>> out;
    std::vector<uint8_t> zipData = ReadFile(std::filesystem::u8path(path));
    zip_error_t ze;
    zip_error_init(&ze);
    zip_source_t* src = zipData.empty() ? nullptr : zip_source_buffer_create(zipData.data(), zipData.size(), 0, &ze);
    zip_t* z = src ? zip_open_from_source(src, ZIP_RDONLY, &ze) : nullptr;
    if (!z) {
        if (src) zip_source_free(src);
        zip_error_fini(&ze);
        if (err) *err = "Could not open that .zip file.";
        return out;
    }
    zip_int64_t n = zip_get_num_entries(z, 0);
    for (zip_int64_t i = 0; i < n; i++) {
        zip_stat_t st;
        if (zip_stat_index(z, i, 0, &st) != 0 || !(st.valid & ZIP_STAT_SIZE)) continue;
        if (st.size < 0x40 || st.size > 64u * 1024 * 1024) continue;
        if (named && (!(st.valid & ZIP_STAT_NAME) || !IsRomFileName(st.name))) continue;
        zip_file_t* f = zip_fopen_index(z, i, 0);
        if (!f) continue;
        std::vector<uint8_t> rom((size_t)st.size);
        bool ok = zip_fread(f, rom.data(), st.size) == (zip_int64_t)st.size;
        zip_fclose(f);
        if (ok && NormaliseRom(rom)) out.push_back(std::move(rom));
    }
    zip_close(z);  // also frees the source
    zip_error_fini(&ze);
    if (out.empty() && err) *err = "There is no N64 ROM in that .zip file.";
    return out;
}

// why a big-endian N64 ROM is not ours, in plain words ("" if it is)
std::string WhyNotOurs(const std::vector<uint8_t>& rom) {
    if (IsOurRom(rom)) return "";
    std::string name(rom.begin() + 0x20, rom.begin() + 0x34);
    std::transform(name.begin(), name.end(), name.begin(), ::toupper);
    if (name.find("EXTREME") == std::string::npos && name.find("XG2") == std::string::npos)
        return "That is a different N64 game. Extreme-G 2 is needed.";
    switch (rom[0x3E]) {
        case 'P': case 'D': case 'F': case 'X': case 'Y':
            return "That is the European version of Extreme-G 2. For now only the US version works.";
        case 'J':
            return "That is the Japanese version of Extreme-G 2. For now only the US version works.";
    }
    return "That is Extreme-G 2, but not the US release SkylineDrop needs (a modified or bad dump?).";
}

// our ROM from a file (.z64/.n64/.v64, or a .zip holding one), big-endian; "" or why not, in plain words
std::string LoadOurRom(const std::string& path, std::vector<uint8_t>* out) {
    if (IsZipName(path)) {
        std::string err;
        auto roms = RomsInZip(path, &err);
        if (roms.empty()) return err;
        for (auto& r : roms)
            if (IsOurRom(r)) {
                *out = std::move(r);
                return "";
            }
        return WhyNotOurs(roms[0]);
    }
    std::error_code ec;
    auto size = std::filesystem::file_size(std::filesystem::u8path(path), ec);
    if (ec) return "Could not open that file.";
    if (size > 64u * 1024 * 1024) return "That is not an N64 ROM (too big).";
    std::vector<uint8_t> rom = ReadFile(std::filesystem::u8path(path));
    if (!NormaliseRom(rom)) return "That is not an N64 ROM.";
    std::string why = WhyNotOurs(rom);
    if (why.empty()) *out = std::move(rom);
    return why;
}

}  // namespace

// is this file (or .zip) the ROM we need? "" if so, else why not, in plain words (the ROM picker)
std::string Xg2CheckRom(const std::string& path) {
    std::vector<uint8_t> rom;
    return LoadOurRom(path, &rom);
}

// the ROM picker's search: is this file our ROM, or a .zip (up to 64 MB) with it inside, named as a ROM? Quiet
// and quick for anything else (12-14: it listed every zip with "xg2" in its name, the game's own download too)
bool Xg2IsOurRomFile(const std::string& path) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(std::filesystem::u8path(path), ec);
    if (ec || size < 0x40 || size > 64u * 1024 * 1024) return false;
    if (IsZipName(path)) {
        for (auto& r : RomsInZip(path, nullptr, true))
            if (IsOurRom(r)) return true;
        return false;
    }
    std::vector<uint8_t> rom = ReadFile(std::filesystem::u8path(path));
    return NormaliseRom(rom) && IsOurRom(rom);
}

// the picked ROM, copied to rom/xg2.z64 in the game's folder (big-endian), so the original can be moved or
// deleted afterwards; "" or why not
std::string Xg2InstallRom(const std::string& path) {
    std::vector<uint8_t> rom;
    std::string why = LoadOurRom(path, &rom);
    if (!why.empty()) return why;
    std::error_code ec;
    std::filesystem::create_directories(kRomCopy.parent_path(), ec);
    std::filesystem::path tmp = kRomCopy;
    tmp += ".tmp";
    {
        std::ofstream o(tmp, std::ios::binary);
        o.write((const char*)rom.data(), rom.size());
        if (!o) return "Could not save a copy of the ROM in the game's folder.";
    }
    std::filesystem::rename(tmp, kRomCopy, ec);
    if (ec) return "Could not save a copy of the ROM in the game's folder.";
    return "";
}

std::string Xg2LoadRomData(const std::string& appDir, const std::string& romPathHint) {
    // find the ROM: our copy (rom/xg2.z64), the given path, else any .z64/.n64/.v64 next to the executable
    std::vector<std::filesystem::path> candidates = { kRomCopy };
    if (!romPathHint.empty()) candidates.push_back(std::filesystem::u8path(romPathHint));  // UTF-8 (the ROM picker)
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator(appDir, ec)) {
        auto u8 = e.path().extension().u8string();  // (not string(): it throws for a name the code page can't hold)
        std::string ext(u8.begin(), u8.end());
        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
        if (ext == ".z64" || ext == ".n64" || ext == ".v64") candidates.push_back(e.path());
    }
    std::vector<uint8_t> rom;
    for (auto& p : candidates) {
        rom = ReadFile(p);
        if (NormaliseRom(rom) && IsOurRom(rom)) break;
        rom.clear();
    }
    if (rom.empty()) {
        return "You need your own copy of Extreme-G 2.\n\nPut your Extreme-G 2 (USA) ROM (.z64, .n64 or .v64) in:\n" +
               appDir;
    }

    Image img;
    for (const Region& r : kRegions) {
        if (r.codec == 0) {
            img.parts.emplace_back(rom.begin() + r.romOff, rom.begin() + r.romOff + r.size);
            continue;
        }
        const uint8_t* h = &rom[r.romOff];
        uint32_t usize = Be32(h + 4), csize = Be32(h + 8);
        if (usize != r.size || r.romOff + 12 + csize > rom.size()) return "ROM check failed: unexpected code block";
        img.parts.push_back(r.codec == 1 ? UnLzss(h + 12, csize, usize) : UnLzhuf().Run(h + 12, csize, usize));
        if (img.parts.back().size() != usize) return "ROM check failed: could not unpack a code block";
    }

    if (const char* dump = std::getenv("XG2_DUMP_IMAGE")) {  // developer check: compare with extracted/*.bin
        for (size_t i = 0; i < img.parts.size(); i++) {
            std::ofstream o(std::filesystem::path(dump) / ("region_" + std::to_string(i) + ".bin"), std::ios::binary);
            o.write((const char*)img.parts[i].data(), img.parts[i].size());
        }
    }

    // as on the N64 at boot: only the boot stub and the main block are in memory; each overlay is filled when
    // the game loads it (xg2_overlay_load). Overlay 2's area doubles as the asset pool until then.
    ApplyOps(img, 0x8004B400, 0x80096540);
    ApplyFixups(0x8004B400, 0x80096540);
    SnapN64(0x8004B400, 0x80096540);
    std::fprintf(stderr, "[xg2] data filled from the ROM (%u integers held N64 addresses and were relocated)\n",
                 gIntPointers);
    if (const char* t = std::getenv("XG2_TRACK")) {  // developer aid: the first race of every championship list
        int track = std::atoi(t);                    // (D_80093120... RaceEntry {s8 track, ...}) is that track
        for (unsigned a : { 0x80093120u, 0x8009315Cu, 0x800931C8u, 0x80093264u }) *(int8_t*)xg2_n64_to_pc(a) = (int8_t)track;
        std::fprintf(stderr, "[xg2] XG2_TRACK: first championship race is track %d\n", track);
    }
    gRom = std::move(rom);
    gImg = std::move(img);
    return "";
}

// A word of the game's memory as the N64 has it, where the word is an address. Here a pointer is an address inside
// this program, which moves with every build and differs between Windows and Linux; code that reads memory as what
// it is not (xg2_stray_view, assets.cpp) must not see that.
//   a pointer into the game's RAM  -> the N64's address for the same place
//   the same with the top bit clear (the N64's "physical" form, which the game keeps too: 800503F8) -> likewise
//   any other address inside the program (a function, the port's own data) -> 0: the N64 has no such place
//   anything else -> as it is
#ifdef _WIN32
extern "C" char __ImageBase;  // the program's first byte in memory (the linker's)
#elif defined(__APPLE__)
extern "C" void xg2_image_range(uint32_t* lo, uint32_t* span);  // port/src/lowmem.cpp
#else
extern "C" char __ehdr_start[], _end[];
#endif
extern "C" uint32_t xg2_n64_word(uint32_t w) {
    static uint32_t imgLo, imgSpan;
    if (!imgSpan) {
#ifdef _WIN32
        const uint8_t* m = (const uint8_t*)&__ImageBase;
        int32_t nt;  // (the PE header: e_lfanew at 0x3C; SizeOfImage 0x50 into the NT headers)
        std::memcpy(&nt, m + 0x3C, 4);
        imgLo = xg2_p32_encode(m);
        std::memcpy(&imgSpan, m + nt + 0x50, 4);
#elif defined(__APPLE__)
        xg2_image_range(&imgLo, &imgSpan);
#else
        imgLo = xg2_p32_encode(__ehdr_start);
        imgSpan = (uint32_t)(_end - __ehdr_start);
#endif
    }
    if (w - imgLo < imgSpan) return xg2_pc_to_n64(xg2_p32_decode(w));
    const uint32_t v = w | 0x80000000u;
    if (v != w && v - imgLo < imgSpan) {
        if (const uint32_t a = xg2_pc_to_n64(xg2_p32_decode(v))) return a & 0x7FFFFFFFu;
    }
    return w;
}
