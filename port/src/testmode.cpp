// port/src/testmode.cpp: the deterministic test mode, for replay tests (tools/replay_test.py; docs/PLAN.md,
// "Nightly builds"). A replay feeds the game recorded controller input and checks that it plays out exactly as
// before: after every controller read the game's memory is hashed (a "fingerprint"), and two builds that behave
// the same give the same fingerprints read for read.
//
//   XG2_RECORD=file        play normally, recording every controller read the game makes (and its fingerprint)
//   XG2_RECORD_RETRACES=N  ... and stop after N retraces (scripted recordings, with XG2_PRESS)
//   XG2_REPLAY=file        replay a recording as fast as the game draws, then exit (exit code 0)
//   XG2_REPLAY=idle:N      no input for N retraces (the intro and attract mode), then exit
//   XG2_FINGERPRINT=file   where the fingerprints go (one line per controller read)
//   XG2_TEST_PACED=1       replay at the normal speed (to watch it)
//   XG2_PAK=file           the Controller Pak image to use (port/src/ultra.cpp), so tests start from a known pak
//   XG2_FP_DUMP=N[:K]      also write the game's memory at read N (and the K-1 after) to fp_dump_N.bin (to find
//                          what differs)
//   XG2_FP_NOPOOL=1        the fingerprint leaves the game's memory pool out (0x801A3000-0x803DA400): what is left
//                          does not depend on where things are in the pool, so two builds that lay it out
//                          differently compare by how the game goes (tools/course.py, 2026-12-10)
//
// What makes the game repeatable (port/src/ultra.cpp, port/src/main.cpp, port/src/input.cpp): the retrace comes
// when every game thread is waiting (as if the CPU were infinitely fast), or when a thread runs on in game code
// without changing the game's memory (a loop polling a flag another thread sets); a frame is drawn before the thread that
// submitted it carries on; osGetTime and the audio queue (AI_LEN) count retraces instead of real time; the frame
// rate is the original 30 fps and the HUD is in its original place; the controller ports and Rumble Pak answer come
// from the recording.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#define XG2_NOINLINE __declspec(noinline)
#elif defined(__APPLE__)
#define __STDC_WANT_LIB_EXT1__ 1
#include <string.h>
#include <cstdint>
#include <sys/mman.h>
#include <cstring>
#define XG2_NOINLINE __attribute__((noinline))
extern "C" void xg2_image_range(uint32_t* lo, uint32_t* span);  // port/src/lowmem.cpp
#else
#include <sys/mman.h>
#include <cstring>
#define XG2_NOINLINE __attribute__((noinline))
extern "C" char __ehdr_start[], _end[];  // the program's first and last byte in memory (the linker's)
#endif

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "romdata.h"
#include "p32.h"

// one line in the log per race start (port/drafts/80052F5C.c): the game's mode, track, layout (0-2, 3-5 mirrored:
// which of the track's objects exist), and the class setting it may come from; makes bug reports reproducible
static int sRaceStarts = 0, sRaceMode = -1;
extern "C" void xg2_log_race(int mode, int track, int layout, int cls, int cars) {
    sRaceStarts++;
    sRaceMode = mode;
    std::fprintf(stderr, "[xg2] race start: mode %d, track %d, layout %d%s, class %d, %d bikes\n", mode, track,
                 layout % 3, layout >= 3 ? " mirrored" : "", cls, cars);
    std::fflush(stderr);
}
// how many races have loaded so far, and the game's mode of the last one (14: one of its own demo races). The
// options menu's Cheats page tells by it when a race of the player's own is on (port/src/menu.cpp, CheatWatch)
extern "C" int xg2_race_starts(int* mode) {
    if (mode) *mode = sRaceMode;
    return sRaceStarts;
}
// and how many have ended: the game says so itself when a race has faded out and the results or the menus
// come next (src/funcs/800602A0.c, before it sets those up)
static int sRaceEnds = 0;
extern "C" void xg2_race_over(void) {
    sRaceEnds++;
}
extern "C" int xg2_race_ends(void) {
    return sRaceEnds;
}

namespace {

enum { kPadBytes = 24 };  // 4 x OSContPad {u16 button; s8 x, y; u8 errno; pad}
const char kMagic[4] = { 'X', 'G', '2', 'R' };

struct Header {
    char magic[4];
    uint32_t version;
    uint32_t ports;   // controller ports connected (osContInit)
    uint32_t rumble;  // the title screen's Rumble Pak check (xg2_rumble_on)
};

std::mutex sM;
int sMode = -1;           // 0 off, 1 replay as fast as possible, 2 paced (recording, or XG2_TEST_PACED)
bool sReplay = false;
FILE* sRec = nullptr;     // recording
FILE* sFp = nullptr;      // fingerprints
Header sHdr = {};
// the recording: runs of identical reads (count, pads)
struct Run {
    uint32_t count;
    uint8_t pads[kPadBytes];
};
std::vector<Run> sRuns;   // replay: the whole recording
size_t sRunAt = 0;
uint32_t sRunLeft = 0;
Run sCur = {};            // recording: the run being counted
uint32_t sReads = 0;
uint32_t sIdleRetraces = 0;  // XG2_REPLAY=idle:N
uint32_t sRecordRetraces = 0;  // XG2_RECORD_RETRACES=N: stop recording after N retraces (scripted recordings)
std::atomic<uint32_t> sRetrace{ 0 }, sForced{ 0 };
long sDumpAt = -1, sDumpCount = 1;

void Init() {
    if (sMode >= 0) return;
    sMode = 0;
    const char* rec = std::getenv("XG2_RECORD");
    const char* rep = std::getenv("XG2_REPLAY");
    const bool paced = std::getenv("XG2_TEST_PACED") != nullptr;
    if (const char* d = std::getenv("XG2_FP_DUMP")) {  // "N" or "N:K" (K reads from N)
        char* e;
        sDumpAt = std::strtol(d, &e, 10);
        sDumpCount = (*e == ':') ? std::atol(e + 1) : 1;
    }
    if (rep) {
        sReplay = true;
        sMode = paced ? 2 : 1;
        if (std::strncmp(rep, "idle:", 5) == 0) {
            sIdleRetraces = (uint32_t)std::strtoul(rep + 5, nullptr, 10);
            sHdr.ports = 1;
            sHdr.rumble = 0;
            std::fprintf(stderr, "[xg2] test mode: no input for %u retraces%s\n", sIdleRetraces, paced ? " (paced)" : "");
        } else {
            FILE* f = std::fopen(rep, "rb");
            if (!f || std::fread(&sHdr, sizeof sHdr, 1, f) != 1 || std::memcmp(sHdr.magic, kMagic, 4) != 0 || sHdr.version != 1) {
                std::fprintf(stderr, "[xg2] test mode: %s is not a recording\n", rep);
                std::fflush(nullptr);
                std::_Exit(2);
            }
            Run r;
            while (std::fread(&r, sizeof r, 1, f) == 1) sRuns.push_back(r);
            std::fclose(f);
            uint64_t total = 0;
            for (auto& x : sRuns) total += x.count;
            std::fprintf(stderr, "[xg2] test mode: replaying %s (%llu reads, %u port(s))%s\n", rep,
                         (unsigned long long)total, sHdr.ports, paced ? " (paced)" : "");
        }
    } else if (rec) {
        sMode = 2;
        sRec = std::fopen(rec, "wb");
        if (!sRec) {
            std::fprintf(stderr, "[xg2] test mode: cannot write %s\n", rec);
            std::fflush(nullptr);
            std::_Exit(2);
        }
        std::memcpy(sHdr.magic, kMagic, 4);
        sHdr.version = 1;
        sHdr.ports = 0;  // set by the first osContInit (xg2_test_ports)
        sHdr.rumble = 2; // not asked yet
        std::fwrite(&sHdr, sizeof sHdr, 1, sRec);  // its place; written again once the game has asked (WriteHeader)
        if (const char* n = std::getenv("XG2_RECORD_RETRACES")) sRecordRetraces = (uint32_t)std::strtoul(n, nullptr, 10);
        std::fprintf(stderr, "[xg2] test mode: recording to %s\n", rec);
    }
    if (sMode && std::getenv("XG2_FINGERPRINT")) {
        sFp = std::fopen(std::getenv("XG2_FINGERPRINT"), "w");
        if (sFp) std::setvbuf(sFp, nullptr, _IOFBF, 1 << 16);
    }
}

void WriteHeader() {  // recording: the header, with the answers the game got (ports, Rumble Pak)
    if (!sRec) return;
    Header h = sHdr;
    if (h.rumble == 2) h.rumble = 0;
    std::fseek(sRec, 0, SEEK_SET);
    std::fwrite(&h, sizeof h, 1, sRec);
    std::fseek(sRec, 0, SEEK_END);
}

void Flush() {  // recording: the run being counted; both files to disk
    std::lock_guard<std::mutex> lk(sM);
    if (sRec) {
        WriteHeader();
        if (sCur.count) std::fwrite(&sCur, sizeof sCur, 1, sRec);
        sCur.count = 0;
        std::fflush(sRec);
    }
    if (sFp) std::fflush(sFp);
}

// The fingerprint leaves out every word that points into a game thread's stack. The game keeps such pointers in
// its globals (800AE674: D_8018F310 = its local bone-matrix array, kept after it returns; 800FB74C: D_801636B8's
// a and c; arrays of them at 8016E2A0). In test mode the stacks sit at fixed addresses (ultra.cpp, StartHost), so
// the pointers repeat from run to run, but they move whenever a stack frame changes size: a matched function
// taking a pin's place, say. Leaving them out keeps such a change from showing up as a change of behaviour.
extern "C" void xg2_test_stack_range(unsigned* lo, unsigned* hi);  // port/src/ultra.cpp
uint32_t sStackLo, sStackSpan;

// Pointers into the program itself are the same kind of problem. The game's RAM regions, its functions and the
// port's own statics all live in xg2.exe, so the game keeps PC addresses where the N64 had fixed ones (callback
// tables, list heads, pointers to static data), and every one of them moves when the program is rebuilt with
// a single function changed (all of them shift by the size difference). A first attempt counted each such word as
// what it stands for (an N64 address, or a symbol and offset from xg2.pdb), but the game also keeps values that
// only look like pointers (colours, packed or random-looking data), and when one falls in xg2.exe's range it is
// counted by whatever object happens to be there, which moves with the build.
uint32_t sImgLo, sImgSpan;
const uint32_t kImgSpan = 32u << 20;  // xg2.exe: 15 MB (32-bit), 16.3 MB (64-bit) on 2026-12-09

// A word's type can't be told from its value, so every word in xg2.exe's
// range now counts as 0: the same in every build. A changed pointer still shows up through the data the game then
// reads or writes differently (positions, timers, states). The port's big frame buffers sit at a fixed address
// outside the exe (xg2_big_buffer below), so pointers into them count as they are.
// The game also keeps such pointers with the top bit cleared, as the N64's physical addresses (800503F8:
// lst->ptr = (u32)vtx & 0x7FFFFFFF; it sets the bit again to use one): those count as 0 too.
inline uint32_t Norm(uint32_t w) {
    if (w - sStackLo < sStackSpan) return 0;
    if ((w | 0x80000000u) - sImgLo < sImgSpan) return 0;  // (the program is at 0x90000000: bit 31 set)
    return w;
}

// the fingerprint: a hash of the game's RAM (every N64 RAM region the PC build lays out: data, bss, heaps)
uint64_t Fingerprint() {
    if (!sStackSpan) {
        unsigned lo, hi;
        xg2_test_stack_range(&lo, &hi);
        sStackLo = lo;
        sStackSpan = hi - lo;
        // the same span in every build (the 64-bit program is larger), so values that only look like pointers
        // count the same and the two builds' fingerprints compare; it grows only if the program outgrows it
#ifdef _WIN32
        const uint8_t* m = (const uint8_t*)GetModuleHandleW(nullptr);
        const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(m + ((const IMAGE_DOS_HEADER*)m)->e_lfanew);
        sImgLo = xg2_p32_encode(m);
        sImgSpan = nt->OptionalHeader.SizeOfImage > kImgSpan ? nt->OptionalHeader.SizeOfImage : kImgSpan;
#elif defined(__APPLE__)
        uint32_t size = 0;
        xg2_image_range(&sImgLo, &size);
        sImgSpan = size > kImgSpan ? size : kImgSpan;
#else
        const uint32_t size = (uint32_t)(_end - __ehdr_start);
        sImgLo = xg2_p32_encode(__ehdr_start);
        sImgSpan = size > kImgSpan ? size : kImgSpan;
#endif
    }
    static const bool noPool = std::getenv("XG2_FP_NOPOOL") != nullptr;
    const uint32_t kPoolLo = 0x801A3000u, kPoolSpan = 0x803DA400u - kPoolLo;  // D_801A3000..D_803DA400
    uint64_t h = 0xCBF29CE484222325ull;
    for (unsigned i = 0; i < xg2_data_seg_count; i++) {
        const XG2DataSeg& s = xg2_data_segs[i];
        const uint64_t* p = (const uint64_t*)s.pc;
        const uint64_t* end = p + (s.end - s.start) / 8;
        for (; p < end; p++) {
            if (noPool && s.start + (uint32_t)((const uint8_t*)p - (const uint8_t*)s.pc) - kPoolLo < kPoolSpan) continue;
            uint64_t v = *p;
            v = ((uint64_t)Norm((uint32_t)(v >> 32)) << 32) | Norm((uint32_t)v);
            h ^= v;
            h *= 0x9E3779B97F4A7C15ull;
            h ^= h >> 29;
        }
    }
    return h;
}

// XG2_FP_DUMP_N64=1: the dump holds the words as they are, but for a pointer into the game's RAM the N64's address
// for the same place: to compare with an emulator's RAM (tools/emu_ram.py). (Not what the fingerprint counts.)
uint32_t AsN64(uint32_t w) {
    for (unsigned i = 0; i < xg2_data_seg_count; i++) {
        const XG2DataSeg& s = xg2_data_segs[i];
        const uint32_t pc = xg2_p32_encode(s.pc);
        if (w - pc < s.end - s.start) return s.start + (w - pc);
    }
    return w;
}

void Dump(uint32_t read) {
    static const bool n64 = std::getenv("XG2_FP_DUMP_N64") != nullptr;
    char name[64];
    std::snprintf(name, sizeof name, "fp_dump_%u.bin", read);
    FILE* f = std::fopen(name, "wb");
    if (!f) return;
    // per region: start, end (N64), then the words as the fingerprint counts them (so dumps from two builds compare)
    for (unsigned i = 0; i < xg2_data_seg_count; i++) {
        const XG2DataSeg& s = xg2_data_segs[i];
        std::fwrite(&s.start, 4, 1, f);
        std::fwrite(&s.end, 4, 1, f);
        const uint32_t* p = (const uint32_t*)s.pc;
        for (uint32_t n = 0; n < (s.end - s.start) / 4; n++) {
            const uint32_t w = n64 ? AsN64(p[n]) : Norm(p[n]);
            std::fwrite(&w, 4, 1, f);
        }
    }
    std::fclose(f);
}

[[noreturn]] void Finish(const char* why) {
    {
        std::lock_guard<std::mutex> lk(sM);
        if (sFp) std::fprintf(sFp, "end %u %u forced %u\n", sReads, sRetrace.load(), sForced.load());
    }
    Flush();
    std::fprintf(stderr, "[xg2] test mode: %s after %u reads, %u retraces (%u forced)\n", why, sReads, sRetrace.load(),
                 sForced.load());
    std::fflush(nullptr);
    std::quick_exit(0);
}

}  // namespace

extern "C" {

// 0: normal play; 1: replay, as fast as the game draws; 2: test mode at the normal pace (recording)
int xg2_test_mode(void) {
    static std::once_flag once;
    std::call_once(once, [] {
        Init();
        if (sMode) std::at_quick_exit([] { Flush(); });
    });
    return sMode;
}

// the controller ports connected and the Rumble Pak answer: a replay's from its recording; a recording keeps the
// first answer for the whole session (as the replay will)
int xg2_test_ports(int real) {
    if (!xg2_test_mode()) return real;
    std::lock_guard<std::mutex> lk(sM);
    if (!sReplay && sHdr.ports == 0) {
        sHdr.ports = (uint32_t)real;
        WriteHeader();
    }
    return (int)sHdr.ports;
}
int xg2_test_rumble(int real) {
    if (!xg2_test_mode()) return real;
    std::lock_guard<std::mutex> lk(sM);
    if (!sReplay && sHdr.rumble == 2) {
        sHdr.rumble = real ? 1 : 0;
        WriteHeader();
    }
    return (int)sHdr.rumble;
}

// a replay's next controller read (1), or 0 to read the controllers
int xg2_test_replay(uint8_t* pads) {
    if (!xg2_test_mode() || !sReplay) return 0;
    std::unique_lock<std::mutex> lk(sM);
    std::memset(pads, 0, kPadBytes);
    if (sIdleRetraces) {
        for (int i = 1; i < 4; i++) pads[i * 6 + 4] = 8;  // ports 2-4: not connected
        return 1;
    }
    while (sRunLeft == 0) {
        if (sRunAt >= sRuns.size()) {
            lk.unlock();
            Finish("replay finished");
        }
        sRunLeft = sRuns[sRunAt++].count;
    }
    std::memcpy(pads, sRuns[sRunAt - 1].pads, kPadBytes);
    sRunLeft--;
    return 1;
}

// XG2_VARLOG="80184580,80091E74/600": log game words (32-bit, N64 addresses) to the error log whenever one
// changes; "/N" logs that one only every N reads (for counters). A developer aid for finding what the game is doing
// in a replay without watching it.
void VarLog() {
    static std::vector<std::pair<const uint32_t*, uint32_t>> vars;  // (word, every N reads; 0 = on change)
    static std::vector<uint32_t> last;
    static bool init = false;
    if (!init) {
        init = true;
        if (const char* s = std::getenv("XG2_VARLOG")) {
            while (*s) {
                char* e;
                const unsigned long a = std::strtoul(s, &e, 16);
                if (e == s) break;
                unsigned long every = 0;
                if (*e == '/') every = std::strtoul(e + 1, &e, 10);
                if (const void* p = xg2_n64_to_pc((unsigned)a)) vars.emplace_back((const uint32_t*)p, (uint32_t)every);
                s = (*e == ',') ? e + 1 : e;
            }
            last.assign(vars.size(), 0xDEADBEEFu);
        }
    }
    if (vars.empty()) return;
    bool show = false;
    for (size_t i = 0; i < vars.size(); i++) {
        const uint32_t v = *vars[i].first;
        if (vars[i].second ? (sReads % vars[i].second) == 0 : v != last[i]) show = true;
    }
    if (!show) return;
    std::fprintf(stderr, "[xg2] vars at read %u:", sReads);
    for (size_t i = 0; i < vars.size(); i++) {
        last[i] = *vars[i].first;
        std::fprintf(stderr, " %08X", last[i]);
    }
    std::fprintf(stderr, "\n");
}

// XG2_HWWATCH="8024E8D8@7900": from that read on, a hardware data breakpoint on that game word (N64 address) logs
// every write that changes it (the first 40): the value and the call stack of the code that wrote it. A developer
// aid for "who changes this?"
// (x86 debug register DR0, set in every thread of the process). Windows only: on Linux, gdb's watch does this.
#ifndef _WIN32
void HwWatch() {
    static bool told = false;
    if (!told && std::getenv("XG2_HWWATCH")) std::fprintf(stderr, "[xg2] XG2_HWWATCH is Windows only (on Linux: gdb watch)\n");
    told = true;
}
#else
extern "C" LONG xg2_crash_stack(CONTEXT* ctx, int frames);  // port/src/crash.cpp
static uintptr_t sWatchPc = 0;
static int sWatchHits = 0;
static LONG CALLBACK WatchHandler(EXCEPTION_POINTERS* ep) {
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    CONTEXT* c = ep->ContextRecord;
    if (code == 0x48473257u) {  // "XG2W": arm this thread from inside the handler (its own context)
        c->Dr0 = sWatchPc;
        c->Dr7 = (c->Dr7 & ~0xF0003ull) | 1 | (1u << 16) | (3u << 18);  // L0, write, 4 bytes
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code != EXCEPTION_SINGLE_STEP || !(c->Dr6 & 1)) return EXCEPTION_CONTINUE_SEARCH;
    c->Dr6 = 0;
    static uint32_t last = 0xFFFFFFFFu;  // (only writes that change the value: a word rewritten in a loop says it once)
    const uint32_t v = *(const uint32_t*)sWatchPc;
    if (v != last && sWatchHits++ < 40) {
        last = v;
        std::fprintf(stderr, "[xg2] watch: read %u wrote %08X (thread %lu)\n", sReads, v, GetCurrentThreadId());
        CONTEXT copy = *c;
        xg2_crash_stack(&copy, 8);
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}
void HwWatch() {
    static long at = -2;
    if (at == -2) {
        at = -1;
        if (const char* s = std::getenv("XG2_HWWATCH")) {
            char* e;
            const unsigned long a = std::strtoul(s, &e, 16);
            sWatchPc = (uintptr_t)xg2_n64_to_pc((unsigned)a);
            at = (*e == '@') ? std::strtol(e + 1, nullptr, 10) : 0;
            if (!sWatchPc) at = -1;
        }
    }
    if (at < 0 || (long)sReads != at) return;
    AddVectoredExceptionHandler(1, WatchHandler);
    const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te = {sizeof te};
    int n = 0;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
        HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, te.th32ThreadID);
        if (!t) continue;
        SuspendThread(t);
        CONTEXT c = {};
        c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        if (GetThreadContext(t, &c)) {
            c.Dr0 = sWatchPc;
            c.Dr7 = (c.Dr7 & ~0xF0003ull) | 1 | (1u << 16) | (3u << 18);
            if (SetThreadContext(t, &c)) n++;
        }
        ResumeThread(t);
        CloseHandle(t);
    }
    CloseHandle(snap);
    RaiseException(0x48473257u, 0, 0, nullptr);  // this thread too
    std::fprintf(stderr, "[xg2] watch armed at read %u on %p (%d other threads)\n", sReads, (void*)sWatchPc, n);
}
#endif

// the attract demo's track (800DE4B0 picks one of three from D_800E4414): XG2_DEMO_TRACK=N runs it on track N, so
// tests can watch the game's own AI race any track
// The port's big per-frame buffers (display lists 8006CF98, matrices 8004EC54 / 80052F5C: 18 MB), at a fixed
// address outside the exe (port/src/lowmem.cpp: 0xB0000000 in both builds, below 4 GB). Inside the exe, game values
// that only look like pointers (colours like 0x90FF9F00) fell into them and the fingerprint counted them by symbol
// + offset, which shifts from build to build. Out here every word is counted as it is, and the address is the same
// in every build. Fixed slots, so the order of the first calls doesn't matter; zero-filled like the static arrays
// they replace.
extern "C" void* xg2_low_reserve(int which);  // port/src/lowmem.cpp
void* xg2_big_buffer(int which, unsigned size) {
    static const unsigned kSlot[4] = {0, 8u << 20, 16u << 20, 17u << 20}, kSlotSize[4] = {8u << 20, 8u << 20, 1u << 20, 1u << 20};
    static uint8_t* base = nullptr;
    if (!base) {
        const size_t total = 18u << 20;
#ifdef _WIN32
        base = (uint8_t*)VirtualAlloc(xg2_low_reserve(0), total, MEM_COMMIT, PAGE_READWRITE);
#else
        base = (uint8_t*)xg2_low_reserve(0);
        if (mprotect(base, total, PROT_READ | PROT_WRITE) != 0) base = nullptr;
#endif
        if (!base) { std::fprintf(stderr, "[xg2] out of memory for the frame buffers\n"); std::abort(); }
        std::fprintf(stderr, "[xg2] big buffers at %p\n", base);
    }
    if (which < 0 || which > 3 || size > kSlotSize[which]) std::abort();
    return base + kSlot[which];
}

int xg2_test_demo_track(int track) {
    static const char* s = std::getenv("XG2_DEMO_TRACK");
    return s ? (int)std::strtol(s, nullptr, 10) : track;
}

// XG2_FORCE_WEAPON=N: every weapon a bike gets (801114B0: pickups, the time-trial start) is weapon type N
// (80111590's switch: 0-30), for every bike, the AI's too; to test each weapon, by hand or in a demo race.
// A level loads the models of only the weapons it hands out (80097040: 800EAFE8 per pickup's weapon list, 26 in
// time trial on track 11, 8013C2A0's set), and a weapon without its models reads an empty slot of D_8017CA50
// (21, 26, 28 crashed in their draw functions): so the forced weapon's models are loaded with the level's
int xg2_test_weapon(int type) {
    static const char* s = std::getenv("XG2_FORCE_WEAPON");
    if (!s || type < 0) return type;
    const int forced = (int)std::strtol(s, nullptr, 10);
    std::fprintf(stderr, "[xg2] weapon %d given as %d (XG2_FORCE_WEAPON)\n", type, forced);
    return forced;
}

int func_800EAFE8(int n);  // (game C: loads weapon n's models)
void xg2_test_weapon_load(void) {
    static const char* s = std::getenv("XG2_FORCE_WEAPON");
    if (s) func_800EAFE8((int)std::strtol(s, nullptr, 10));
}

// after every controller read: record it, write the fingerprint
void xg2_test_read_done(const uint8_t* pads) {
    if (!xg2_test_mode()) return;
    std::lock_guard<std::mutex> lk(sM);
    if (sRec) {
        if (sCur.count && std::memcmp(sCur.pads, pads, kPadBytes) == 0) {
            sCur.count++;
        } else {
            if (sCur.count) {
                std::fwrite(&sCur, sizeof sCur, 1, sRec);
                std::fflush(sRec);  // a recording cut short (the game killed) keeps all but its last run
            }
            sCur.count = 1;
            std::memcpy(sCur.pads, pads, kPadBytes);
        }
    }
    if (sFp) std::fprintf(sFp, "%u %u %016llX\n", sReads, sRetrace.load(), (unsigned long long)Fingerprint());
    if (sDumpAt >= 0 && (long)sReads >= sDumpAt && (long)sReads < sDumpAt + sDumpCount) Dump(sReads);
    VarLog();
    HwWatch();
    sReads++;
}

// the game's memory, hashed (port/src/ultra.cpp's test timer: a thread that changes nothing is waiting in a loop)
uint64_t xg2_test_ram_hash(void) {
    std::lock_guard<std::mutex> lk(sM);
    return Fingerprint();
}

// Called after a library call that did host work on a game thread (reading the controllers, playing audio, rumble):
// zeroes the stack below the caller, where that work left its own values. Game code that reads a local before
// setting it would otherwise see them, and they are not the same when recording (real controllers, audio playing)
// as when replaying.
XG2_NOINLINE void xg2_test_scrub(void) {
    if (sMode <= 0) return;
    uint8_t buf[24 * 1024];
#ifdef _WIN32
    SecureZeroMemory(buf, sizeof buf);
#elif defined(__APPLE__)
    memset_s(buf, sizeof buf, 0, sizeof buf);
#else
    explicit_bzero(buf, sizeof buf);  // (not removed by the optimiser, as SecureZeroMemory)
#endif
}

// every retrace (port/src/ultra.cpp's test timer); forced: a thread was still running (see the top of this file)
void xg2_test_retrace(unsigned n, int forced) {
    sRetrace = n;
    if (forced) sForced++;
    if (sIdleRetraces && n >= sIdleRetraces) Finish("idle replay finished");
    if (sRecordRetraces && n >= sRecordRetraces) Finish("recording finished");
}

}  // extern "C"
