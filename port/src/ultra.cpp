// port/src/ultra.cpp: the N64 system library (libultra) calls the game makes, reimplemented for the PC port.
//
// The game calls the library by address (func_XXXXXXXX, names from docs/libultra_map.txt). Each one defined
// here replaces the logging stub port/gen_stubs.py would otherwise generate. The build is 32-bit, so the
// library's structs (message queues, threads, tasks, matrices) have exactly their N64 layout and the game's
// own memory for them is used as-is; only byte order differs from the N64, and the game C already runs
// native.
//
// Threads: the N64 runs one thread at a time, always the highest-priority ready one, and switches only when
// a thread blocks or a higher-priority thread becomes ready. Each game thread here is a host thread, but a
// single "CPU" token (gRunning) lets only one run at a time, handed over at exactly those points. Events
// from outside (the 60 Hz retrace timer) make threads ready; a running thread notices at its next library
// call. The boot thread lowers itself to priority 0 to become the idle loop; it is parked instead of spinning.
#include "romdata.h"

#include <set>
#include <functional>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>
#include <timeapi.h>
#include <intrin.h>
#pragma comment(lib, "winmm.lib")
#else
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <ctime>
#include <filesystem>
#include "posix.h"  // pausing a game thread, the crash report's stack (port/src/posix.cpp)
#define _ReturnAddress() __builtin_return_address(0)
static inline void timeBeginPeriod(unsigned) {}  // (Windows' coarse default timer; Linux sleeps are already precise)
#endif

#include <atomic>
#include <chrono>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <cstdlib>
#include <map>
#include <string>
#include <mutex>
#include <thread>
#include <vector>

typedef int8_t s8;
typedef uint8_t u8;
typedef int16_t s16;
typedef uint16_t u16;
typedef int32_t s32;
typedef uint32_t u32;
typedef uint64_t u64;
typedef float f32;
typedef void* P32 OSMesg;

// N64 layouts (pointers the game keeps in memory are 4 bytes: P32, docs/PORT_64BIT.md)
struct OSMesgQueue {
    void* P32 mtqueue;
    void* P32 fullqueue;
    s32 validCount;
    s32 first;
    s32 msgCount;
    OSMesg* P32 msg;
};
struct OSThreadHead {  // the start of OSThread; the rest (CPU context) is unused on PC
    void* P32 next;
    s32 priority;
    void* P32 queue;
    void* P32 tlnext;
    u16 state;
    u16 flags;
    s32 id;
};
static_assert(sizeof(OSMesgQueue) == 24 && sizeof(OSThreadHead) == 24, "N64 layouts");
#ifdef _WIN32
#define XG2_CTX_IP Rip
#define XG2_CTX_FP Rbp
#define XG2_CTX_SP Rsp
#define XG2_MACHINE IMAGE_FILE_MACHINE_AMD64
#endif

enum { OS_EVENT_SI = 5, OS_EVENT_AI = 6, OS_EVENT_VI = 7, OS_EVENT_SP = 4, OS_EVENT_DP = 9, OS_NUM_EVENTS = 15 };

namespace {

// ---------------------------------------------------------------- scheduler
struct Thread {
    OSThreadHead* n64 = nullptr;
    s32 pri = 0;
    void (*entry)(void*) = nullptr;
    void* arg = nullptr;
    enum State { Stopped, Ready, Running, Waiting, Parked } st = Stopped;
    uint64_t seq = 0;
    bool hostStarted = false;
    std::condition_variable cv;
    void* host = nullptr;    // the host thread, for preemption (Windows: its handle; Linux: posix.cpp's record)
    bool suspended = false;  // preempted in game code: resume it instead of waking it
    void* recvFrom = nullptr;  // diagnostics: the game code that last called osRecvMesg
#ifdef __aarch64__
    int poolSlot = -1;
#endif
};

std::mutex gM;
Thread* gRunning = nullptr;
std::map<void*, Thread*> gThreads;
std::map<OSMesgQueue*, std::deque<Thread*>> gRecvWait, gSendWait;
uint64_t gSeq = 0;
thread_local Thread* tSelf = nullptr;

struct Event {
    OSMesgQueue* mq = nullptr;
    OSMesg msg = nullptr;
};
Event gEvents[OS_NUM_EVENTS];

// test mode (port/src/testmode.cpp): replay tests need the game to do exactly the same work on every run
extern "C" int xg2_test_mode(void);
extern "C" void xg2_test_retrace(unsigned n, int forced);
extern "C" void xg2_test_scrub(void);
bool TestOn() {
    static const bool on = xg2_test_mode() != 0;
    return on;
}
long long NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
std::condition_variable gQuietCv;            // test mode: every game thread waits (Dispatch found nobody to run)
std::atomic<long long> gLastSwitchNs{ 0 };   // ... when the CPU last changed hands
std::atomic<bool> gTestGfxWait{ false };     // ... a game thread waits for its frame to be drawn (not spinning)
std::atomic<long long> gAiQueued{ 0 };       // ... audio "playing": stereo frames x 1000 (AI_LEN, osAiSetNextBuffer)

// pausing a game thread where it is, and where that is (preemption, the test timer): Windows' own calls, or
// posix.cpp's signals on Linux
#ifdef _WIN32
bool HostSuspend(void* h) {
    return SuspendThread((HANDLE)h) != (DWORD)-1;
}
void HostResume(void* h) {
    ResumeThread((HANDLE)h);
}
uintptr_t HostIp(void* h) {  // (paused)
    CONTEXT ctx = {};
    ctx.ContextFlags = CONTEXT_CONTROL;
    return GetThreadContext((HANDLE)h, &ctx) ? (uintptr_t)ctx.XG2_CTX_IP : 0;
}
#else
bool HostSuspend(void* h) {
    return xg2_host_suspend(h);
}
void HostResume(void* h) {
    xg2_host_resume(h);
}
uintptr_t HostIp(void* h) {
    return xg2_host_ip(h);
}
#endif

Thread* Pick() {
    Thread* best = nullptr;
    for (auto& [k, t] : gThreads) {
        if (t->st == Thread::Ready && (!best || t->pri > best->pri || (t->pri == best->pri && t->seq < best->seq))) {
            best = t;
        }
    }
    return best;
}

void MakeReady(Thread* t) {
    t->st = Thread::Ready;
    t->seq = ++gSeq;
}

// give the CPU to the best ready thread (or nobody)
void Dispatch() {
    gRunning = Pick();
    if (gRunning) {
        gRunning->st = Thread::Running;
        if (gRunning->suspended) {  // preempted earlier in the middle of game code: let it carry on
            gRunning->suspended = false;
            HostResume(gRunning->host);
        } else {
            gRunning->cv.notify_one();
        }
    }
    if (TestOn()) {
        gLastSwitchNs = NowNs();
        if (!gRunning) gQuietCv.notify_all();
    }
}

// Preemption (called with gM held, from the retrace timer): the N64 switches to a higher-priority thread the
// moment it becomes ready, even if the running one never calls the OS (e.g. a loop waiting for a flag the
// other thread sets). Suspend the running thread, but switch only if it stopped inside game code: game code
// holds no locks of ours or of the C runtime. Otherwise let it run and try again on the next tick.
extern "C" const char* xg2_symbol(void* addr);
extern "C" uintptr_t xg2_game_code_lo(void);  // port/src/gamecode.c
extern "C" uintptr_t xg2_game_code_hi(void);
#ifdef _WIN32
// print the call stack of a suspended host thread (diagnostics, XG2_WATCH)
void PrintStack(void* hostHandle) {
    HANDLE h = (HANDLE)hostHandle;
    CONTEXT full = {};
    full.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(h, &full)) return;
    STACKFRAME64 fr = {};
    fr.AddrPC.Offset = full.XG2_CTX_IP;
    fr.AddrFrame.Offset = full.XG2_CTX_FP;
    fr.AddrStack.Offset = full.XG2_CTX_SP;
    fr.AddrPC.Mode = fr.AddrFrame.Mode = fr.AddrStack.Mode = AddrModeFlat;
    xg2_symbol(nullptr);  // initialises the symbol handler
    for (int i = 0; i < 32 && StackWalk64(XG2_MACHINE, GetCurrentProcess(), h, &fr, &full, nullptr,
                                          SymFunctionTableAccess64, SymGetModuleBase64, nullptr);
         i++)
        std::fprintf(stderr, "    #%02d %08X %s\n", i, (unsigned)fr.AddrPC.Offset,
                     xg2_symbol((void*)(uintptr_t)fr.AddrPC.Offset));
}

// developer aid: XG2_WBREAK="80170898:50000" puts a hardware write breakpoint on that N64 word (a float) in every
// game thread and prints the writer's call stack whenever the value written is beyond +-limit (at most 40 times);
// an optional third field ("addr:limit:seconds") ignores writes in the first that many seconds
void* gWBreakAddr = nullptr;
float gWBreakLimit = 0;
ULONGLONG gWBreakFrom = 0;
LONG CALLBACK WBreakHandler(EXCEPTION_POINTERS* ep) {
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !(ep->ContextRecord->Dr6 & 1)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    ep->ContextRecord->Dr6 = 0;
    float v = *(volatile float*)gWBreakAddr;
    static int sHits = 0;
    static std::set<DWORD> sSeen;  // each writing instruction once
    if (!(v > -gWBreakLimit && v < gWBreakLimit) && sHits < 40 && GetTickCount64() >= gWBreakFrom &&
        sSeen.insert(ep->ContextRecord->XG2_CTX_IP).second) {
        sHits++;
        std::fprintf(stderr, "[xg2] write breakpoint: %g written\n", v);
        CONTEXT c = *ep->ContextRecord;
        STACKFRAME64 fr = {};
        fr.AddrPC.Offset = c.XG2_CTX_IP;
        fr.AddrFrame.Offset = c.XG2_CTX_FP;
        fr.AddrStack.Offset = c.XG2_CTX_SP;
        fr.AddrPC.Mode = fr.AddrFrame.Mode = fr.AddrStack.Mode = AddrModeFlat;
        xg2_symbol(nullptr);
        for (int i = 0; i < 12 && StackWalk64(XG2_MACHINE, GetCurrentProcess(), GetCurrentThread(), &fr, &c,
                                              nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr);
             i++)
        {
            uintptr_t pc = (uintptr_t)fr.AddrPC.Offset, bestPc = 0;
            u32 best = 0;
            for (unsigned k = 0; k < xg2_data_func_count; k++) {  // nearest game function below the address
                uintptr_t f = (uintptr_t)xg2_data_funcs[k].pc;
                if (f <= pc && f > bestPc) {
                    bestPc = f;
                    best = xg2_data_funcs[k].n64;
                }
            }
            if (best && pc - bestPc < 0x4000)
                std::fprintf(stderr, "    #%02d func_%08X+0x%X\n", i, best, (unsigned)(pc - bestPc));
            else
                std::fprintf(stderr, "    #%02d %08X %s\n", i, (unsigned)pc, xg2_symbol((void*)pc));
        }
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}
void ArmWriteBreak(HANDLE target) {
    static const char* spec = std::getenv("XG2_WBREAK");
    if (!spec) return;
    static std::once_flag once;
    std::call_once(once, [] {
        char* e;
        gWBreakAddr = xg2_n64_to_pc((unsigned)std::strtoul(spec, &e, 16));
        gWBreakLimit = (*e == ':') ? std::strtof(e + 1, &e) : 1e9f;
        if (*e == ':') gWBreakFrom = GetTickCount64() + (ULONGLONG)(std::strtod(e + 1, nullptr) * 1000);
        AddVectoredExceptionHandler(1, WBreakHandler);
    });
    if (!gWBreakAddr) return;
    std::thread([target] {  // a thread cannot set its own debug registers reliably: do it from outside
        SuspendThread(target);
        CONTEXT c = {};
        c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        GetThreadContext(target, &c);
        c.Dr0 = (DWORD)(uintptr_t)gWBreakAddr;
        c.Dr7 = (c.Dr7 & ~0xF0003u) | 1u | (1u << 16) | (3u << 18);  // local enable 0, write, 4 bytes
        SetThreadContext(target, &c);
        ResumeThread(target);
    }).join();
}
#else
void PrintStack(void*) {}  // (Windows only: on Linux, gdb -p)
#endif

bool InGameCode(uintptr_t eip) {
#ifdef _WIN32
    return eip > xg2_game_code_lo() && eip < xg2_game_code_hi();
#else
    return eip >= xg2_game_code_lo() && eip < xg2_game_code_hi();
#endif
}
// While the running thread is held outside game code, this thread must call nothing that takes a C runtime lock:
// the held thread may own it (12-12, Deck freeze mid-load: on Windows getenv takes the environment lock, and the
// loading thread calls getenv per track block). So the developer switches are read once, here, before any hold.
static const bool sPreemptWatch = std::getenv("XG2_WATCH") != nullptr;
static const bool sPreemptStacks = std::getenv("XG2_STACKS") != nullptr;
void TryPreempt() {
    Thread* cur = gRunning;
    Thread* best = Pick();
    if (!cur || !best || best->pri <= cur->pri || !cur->host) return;
    void* h = cur->host;
    if (!HostSuspend(h)) return;
    const uintptr_t ip = HostIp(h);
    if (InGameCode(ip)) {
        static int sTaken = 0;
        if (sPreemptWatch && sTaken++ % 60 == 0) {
            u32 best = 0;
            uintptr_t bestPc = 0;
            for (unsigned i = 0; i < xg2_data_func_count; i++) {  // nearest game function below the address
                uintptr_t pc = (uintptr_t)xg2_data_funcs[i].pc;
                if (pc <= ip && pc > bestPc) {
                    bestPc = pc;
                    best = xg2_data_funcs[i].n64;
                }
            }
            std::fprintf(stderr, "[xg2] preempted thread %d in func_%08X+0x%X\n", cur->n64 ? cur->n64->id : -1, best,
                         (unsigned)(ip - bestPc));
        }
        cur->suspended = true;
        MakeReady(cur);
        Dispatch();
    } else {
        static int sRefused = 0;
        if (sPreemptStacks && sRefused % 600 == 0) PrintStack(h);  // where it is stuck (can deadlock if h holds a C runtime lock: opt-in)
        HostResume(h);
        if (sPreemptWatch && sRefused++ % 60 == 0) {
            std::fprintf(stderr, "[xg2] preempt refused: thread %d at %p (%s); game code %p-%p\n",
                         cur->n64 ? cur->n64->id : -1, (void*)ip, xg2_symbol((void*)ip),
                         (void*)xg2_game_code_lo(), (void*)xg2_game_code_hi());
        }
    }
}

void WaitTurn(std::unique_lock<std::mutex>& lk, Thread* self) {
    self->cv.wait(lk, [&] { return gRunning == self; });
    xg2_test_scrub();  // (test mode: the wait left the system's own values on this thread's stack)
}

// the running thread gives way if a higher-priority thread is ready (called at every library call)
void MaybeYield(std::unique_lock<std::mutex>& lk) {
    Thread* self = tSelf;
    if (self == nullptr) {  // not a game thread (timer, main): just make sure somebody runs
        if (gRunning == nullptr || gRunning->st != Thread::Running) Dispatch();
        return;
    }
    Thread* best = Pick();
    if (best && best->pri > self->pri) {
        MakeReady(self);
        Dispatch();
        WaitTurn(lk, self);
    }
}

void Block(std::unique_lock<std::mutex>& lk, Thread::State why) {
    Thread* self = tSelf;
    self->st = why;
    Dispatch();
    WaitTurn(lk, self);
}

void WakeOne(std::deque<Thread*>& q) {
    while (!q.empty()) {
        Thread* t = q.front();
        q.pop_front();
        if (t->st == Thread::Waiting) {
            MakeReady(t);
            return;
        }
    }
}

s32 SendLocked(std::unique_lock<std::mutex>& lk, OSMesgQueue* mq, OSMesg msg, s32 block) {
    while (mq->validCount >= mq->msgCount) {
        if (!block || tSelf == nullptr) return -1;
        gSendWait[mq].push_back(tSelf);
        Block(lk, Thread::Waiting);
    }
    mq->msg[(mq->first + mq->validCount) % mq->msgCount] = msg;
    mq->validCount++;
    WakeOne(gRecvWait[mq]);
    MaybeYield(lk);
    return 0;
}

void PostEvent(int ev) {
    std::unique_lock<std::mutex> lk(gM);
    if (gEvents[ev].mq) SendLocked(lk, gEvents[ev].mq, gEvents[ev].msg, 0);
}

#ifndef _WIN32
thread_local uintptr_t tStackLo = 0, tStackHi = 0;  // the fixed stack this thread runs on (RunOnFixedStack)
#endif
void HostThreadMain(Thread* t) {
    tSelf = t;
#ifdef _WIN32
    if (TestOn()) {  // test mode: game memory holds pointers into these stacks, so they must not move (testmode.cpp)
        ULONG_PTR lo = 0, hi = 0;
        GetCurrentThreadStackLimits(&lo, &hi);
        std::fprintf(stderr, "[xg2] test mode: game thread %d on host stack %08X-%08X\n", t->n64 ? t->n64->id : -1,
                     (unsigned)lo, (unsigned)hi);
    }
    ULONG guarantee = 64 * 1024;  // stack kept for the crash report if this thread overflows its stack
    SetThreadStackGuarantee(&guarantee);
    HANDLE self = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self,
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, 0);
    t->host = self;
    if (std::getenv("XG2_WBREAK")) {
        HANDLE full = nullptr;
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &full, THREAD_ALL_ACCESS, FALSE, 0);
        ArmWriteBreak(full);
        CloseHandle(full);
    }
#else
    if (TestOn()) {
        std::fprintf(stderr, "[xg2] test mode: game thread %d on host stack %08X-%08X\n", t->n64 ? t->n64->id : -1,
                     xg2_p32_encode((const void*)tStackLo), xg2_p32_encode((const void*)tStackHi));
    }
    t->host = xg2_host_self();
#endif
    {
        std::unique_lock<std::mutex> lk(gM);
        WaitTurn(lk, t);
    }
    t->entry(t->arg);
    // a thread function that returns is finished
    std::unique_lock<std::mutex> lk(gM);
    t->st = Thread::Parked;
#ifdef __aarch64__
    t->host = nullptr;
    if (t == gRunning) Dispatch();
#else
    Dispatch();
#endif
}

// The game keeps pointers into its stack in its globals (800AE674: D_8018F310 = a local array; arrays of them at
// 8016E2A0), in 4-byte slots (P32, docs/PORT_64BIT.md), so its stacks must lie below 4 GB, and for the test mode at
// the same addresses on every run. Windows places thread stacks high and differently every time, so each game
// thread runs on a stack of our own at a fixed address (0xA0000000 up, claimed at start-up by port/src/lowmem.cpp).
// The game threads are handed host threads from a pool in the order the game starts them (StartHost).
extern "C" void* xg2_low_reserve(int which);              // port/src/lowmem.cpp
#ifdef __aarch64__
extern "C" void* xg2_low_reserve_extra(size_t size);      // port/src/lowmem.cpp
#endif
const int kPool = 16;
const uint32_t kFixedStackSize = 0x100000u, kFixedStackGap = 0x10000u;  // (lowmem.cpp reserves kPool of these)
uint8_t* FixedStackBase() {
    return (uint8_t*)xg2_low_reserve(2);
}
Thread* gPoolJob[kPool] = {};
#ifdef __aarch64__
bool gPoolIdle[kPool] = {};
#endif
int gPoolNext = 0;
std::mutex gPoolM;
std::condition_variable gPoolCv;

#ifdef _WIN32
extern "C" LONG xg2_crash_filter(EXCEPTION_POINTERS* ep);  // port/src/crash.cpp
extern "C" void xg2_call_on_stack(void* arg, void(__stdcall* fn)(Thread*), void* sp);
void __stdcall FixedStackEntry(Thread* t) {
    __try {  // the thread's own top-level handler (with the crash report) is on the stack left behind
        HostThreadMain(t);
    } __except (xg2_crash_filter(GetExceptionInformation())) {
        TerminateProcess(GetCurrentProcess(), 3);
    }
    for (;;) Sleep(INFINITE);
}

void RunOnFixedStack(int k, Thread* t) {
    // (the gap below each stack stays reserved with no access: an overflow crashes instead of running into the next)
    uint8_t* base = FixedStackBase() + (size_t)k * (kFixedStackSize + kFixedStackGap);
    if (!VirtualAlloc(base + kFixedStackGap, kFixedStackSize, MEM_COMMIT, PAGE_READWRITE)) {
        std::fprintf(stderr, "[xg2] out of memory for game thread %d's stack (error %lu)\n", k, GetLastError());
        std::abort();
    }
    uint8_t* top = base + kFixedStackGap + kFixedStackSize;
    NT_TIB* tib = (NT_TIB*)NtCurrentTeb();
    // x64 exception dispatch uses unwind tables, not a chain on the stack: it only needs the stack bounds
    *(void**)((uint8_t*)tib + 0x1478) = base;  // TEB64 DeallocationStack
    tib->StackLimit = base + kFixedStackGap;
    tib->StackBase = top;
    xg2_call_on_stack(t, FixedStackEntry, top - 64);  // port/src/stack64.asm; does not return
}
#else
extern "C" void xg2_call_on_stack(void* arg, void (*fn)(Thread*), void* sp);
#ifdef __aarch64__
// On AArch64 a default pthread stack can lie outside the 4 GB g_xg2_ptr_base arena, where 4-byte stack pointers
// cannot encode it. Both self-destroying worker entrypoints (func_800BA414, func_800BE068) end with osDestroyThread(0),
// so returning there lets finished pool slots take the next job on the same fixed stack once all kPool slots were used.
void FixedStackEntry(Thread* t) {  // (a crash on this stack: posix.cpp's signal handler, on its own stack)
    const int k = t->poolSlot;
    for (;;) {
        HostThreadMain(t);
        if (k < 0) for (;;) pause();
        std::unique_lock<std::mutex> lk(gPoolM);
        gPoolJob[k] = nullptr;
        gPoolIdle[k] = true;
        gPoolCv.wait(lk, [k] { return gPoolJob[k] != nullptr; });
        gPoolIdle[k] = false;
        t = gPoolJob[k];
    }
}
#else
void FixedStackEntry(Thread* t) {  // (a crash on this stack: posix.cpp's signal handler, on its own stack)
    HostThreadMain(t);
    for (;;) pause();
}
#endif

void RunOnStackAt(uint8_t* base, int id, Thread* t) {
    // (the gap below each stack stays reserved with no access: an overflow crashes instead of running into the next)
    if (mprotect(base + kFixedStackGap, kFixedStackSize, PROT_READ | PROT_WRITE) != 0) {
        std::fprintf(stderr, "[xg2] out of memory for game thread %d's stack (error %d)\n", id, errno);
        std::abort();
    }
    uint8_t* top = base + kFixedStackGap + kFixedStackSize;
    tStackLo = (uintptr_t)(base + kFixedStackGap);
    tStackHi = (uintptr_t)top;
    xg2_crash_stack_for_thread();
    xg2_call_on_stack(t, FixedStackEntry, top - 64);  // port/src/stack64.S; does not return
}

void RunOnFixedStack(int k, Thread* t) {
    RunOnStackAt(FixedStackBase() + (size_t)k * (kFixedStackSize + kFixedStackGap), k, t);
}
#endif

void PoolMain(int k) {
    Thread* t;
    {
        std::unique_lock<std::mutex> lk(gPoolM);
        gPoolCv.wait(lk, [k] { return gPoolJob[k] != nullptr; });
        t = gPoolJob[k];
    }
    RunOnFixedStack(k, t);
}
void StartHost(Thread* th) {
    {
        std::lock_guard<std::mutex> lk(gPoolM);
        if (gPoolNext < kPool) {
            const int k = gPoolNext++;
#ifdef __aarch64__
            th->poolSlot = k;
#endif
            gPoolJob[k] = th;
            gPoolCv.notify_all();
            return;
        }
#ifdef __aarch64__
        for (int k = 0; k < kPool; k++) {
            if (gPoolIdle[k]) {
                gPoolIdle[k] = false;
                th->poolSlot = k;
                gPoolJob[k] = th;
                gPoolCv.notify_all();
                return;
            }
        }
#endif
    }
#ifdef __aarch64__
    if (void* extra = xg2_low_reserve_extra(kFixedStackSize + kFixedStackGap)) {
        std::thread([extra, th] { RunOnStackAt((uint8_t*)extra, kPool, th); }).detach();
        return;
    }
#endif
    std::fprintf(stderr, "[xg2] more than %d game threads: this one runs on a system stack, which may lie above 4 GB\n",
                 kPool);
    std::thread(HostThreadMain, th).detach();
}

// ---------------------------------------------------------------- video retrace (60 Hz)
struct ViEvent {
    OSMesgQueue* mq = nullptr;
    OSMesg msg = nullptr;
    u32 every = 1;
} gViEvent;
std::atomic<bool> gViRunning{ false };
std::atomic<u32> gRetraces{ 0 };

// developer aid: XG2_WATCH="800E1F78:f,800E4A9C:i,..." prints those N64 globals once a second
// (types: i = s32, u = u32 hex, f = f32, h = s16, b = u8); "800E46B0>4:i" reads the s32 4 bytes into what the
// pointer at 800E46B0 points to
std::atomic<u32> gGfxTasks{ 0 }, gAudioTasks{ 0 };
extern "C" unsigned int xg2_pc_to_n64(const void* p);

void WatchPrint() {
    static const char* spec = std::getenv("XG2_WATCH");
    if (!spec) return;
    std::string out = " frames=" + std::to_string(gGfxTasks.load()) + " audio=" + std::to_string(gAudioTasks.load());
    const char* s = spec;
    while (*s) {
        char* end;
        unsigned long a = std::strtoul(s, &end, 16);
        const u8* p = (const u8*)xg2_n64_to_pc((unsigned)a);
        while (*end == '>' && p) {  // "addr>off": follow the pointer stored there, then add off (hex)
            const u8* q = *(const u8* P32 const*)p;  // (a 4-byte slot, as the game keeps it: P32)
            // the pointer may not be set up yet (or hold another overlay's data)
#ifdef _WIN32
            MEMORY_BASIC_INFORMATION mi;
            if (q && (!VirtualQuery(q, &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))) q = nullptr;
#else
            if (q && !xg2_readable(q, 4)) q = nullptr;
#endif
            p = q ? q + std::strtoul(end + 1, &end, 16) : nullptr;
            if (!q) std::strtoul(end + 1, &end, 16);
        }
        char t = (*end == ':') ? end[1] : 'u';
        char buf[64];
        if (!p) std::snprintf(buf, sizeof buf, " %08lX=?", a);
        else if (t == 'f') std::snprintf(buf, sizeof buf, " %08lX=%g", a, *(const f32*)p);
        else if (t == 'i') std::snprintf(buf, sizeof buf, " %08lX=%d", a, *(const s32*)p);
        else if (t == 'h') std::snprintf(buf, sizeof buf, " %08lX=%d", a, *(const s16*)p);
        else if (t == 'b') std::snprintf(buf, sizeof buf, " %08lX=%u", a, *p);
        else std::snprintf(buf, sizeof buf, " %08lX=%08X", a, *(const u32*)p);
        out += buf;
        s = std::strchr(end, ',');
        if (!s) break;
        s++;
    }
    std::fprintf(stderr, "[xg2] watch:%s\n", out.c_str());
    // threads: id, priority, state, and the queue a waiting thread waits on (N64 address)
    std::unique_lock<std::mutex> lk(gM);
    std::string th;
    static const char* kSt = "SRrWP";  // Stopped, Ready, running, Waiting, Parked
    for (auto& [key, t] : gThreads) {
        u32 q = 0;
        for (auto& [mq, list] : gRecvWait) {
            for (Thread* w : list) if (w == t && t->st == Thread::Waiting) q = xg2_pc_to_n64(mq);
        }
        for (auto& [mq, list] : gSendWait) {
            for (Thread* w : list) if (w == t && t->st == Thread::Waiting) q = xg2_pc_to_n64(mq) | 1;
        }
        char buf[96];
        std::snprintf(buf, sizeof buf, " [%d p%d %c%s%08X @%p]", t->n64 ? t->n64->id : -1, t->pri, kSt[t->st],
                      q ? " q" : "", q, t->recvFrom);
        th += buf;
    }
    std::fprintf(stderr, "[xg2] threads:%s\n", th.c_str());
    // the queues threads wait on (messages held / capacity), and where the retrace and RSP/RDP events go
    std::string qs;
    for (auto& [mq, list] : gRecvWait) {
        if (list.empty()) continue;
        char buf[64];
        std::snprintf(buf, sizeof buf, " %08X %d/%d", xg2_pc_to_n64(mq), mq->validCount, mq->msgCount);
        qs += buf;
    }
    std::fprintf(stderr, "[xg2] queues:%s; vi %08X every %d, VI ev %08X, SP ev %08X, DP ev %08X\n", qs.c_str(),
                 xg2_pc_to_n64(gViEvent.mq), (int)gViEvent.every, xg2_pc_to_n64(gEvents[OS_EVENT_VI].mq),
                 xg2_pc_to_n64(gEvents[OS_EVENT_SP].mq), xg2_pc_to_n64(gEvents[OS_EVENT_DP].mq));
    // the running thread, every 5 seconds: where it is
    static int sTick = 0;
    if (std::getenv("XG2_STACKS") && gRunning && gRunning->host && !gRunning->suspended && ++sTick % 5 == 0) {
        void* h = gRunning->host;
        if (HostSuspend(h)) {
            std::fprintf(stderr, "[xg2] running thread %d:\n", gRunning->n64 ? gRunning->n64->id : -1);
            PrintStack(h);
            HostResume(h);
        }
    }
}

// the retrace timer's schedule: retrace n is due at gViStartNs + n * kViPeriodNs (steady_clock nanoseconds)
static const long long kViPeriodNs = 1000000000LL * 1001 / 60000;  // NTSC 59.94 Hz
static std::atomic<long long> gViStartNs{ 0 };
extern "C" long long xg2_retrace_time_ns(unsigned n) {  // high frame rate (port/src/main.cpp): a frame's game time
    return gViStartNs.load() + (long long)n * kViPeriodNs;
}

// Test mode (port/src/testmode.cpp): the retrace comes once every game thread waits, as if the CPU were infinitely
// fast, so the game does the same work between two retraces on every run. A thread may also run on without ever
// waiting: in a loop polling a flag another thread sets (see TryPreempt). That shows as a thread in game code that
// leaves the game's memory unchanged for XG2_TEST_SPIN_MS (30 ms): then the retrace comes anyway ("forced"), and as
// the loop only reads, where it is stopped makes no difference. Host work inside a library call (setting up the
// controllers, loading a file) is not game code, and a long computation changes memory: neither is a loop. Should a
// thread run for 2 s without either, the retrace is forced anyway and the log says so (such a run may not repeat).
// Recording (and XG2_TEST_PACED) also waits for each retrace's real time.
std::string WhereIs(uintptr_t eip) {  // game function + offset, else the host symbol (call with the thread running)
    u32 best = 0;
    uintptr_t bestPc = 0;
    for (unsigned i = 0; i < xg2_data_func_count; i++) {
        uintptr_t pc = (uintptr_t)xg2_data_funcs[i].pc;
        if (pc <= eip && pc > bestPc) {
            bestPc = pc;
            best = xg2_data_funcs[i].n64;
        }
    }
    char where[160];
    if (InGameCode(eip) && best)
        std::snprintf(where, sizeof where, "func_%08X+0x%X", best, (unsigned)(eip - bestPc));
    else
        std::snprintf(where, sizeof where, "%s (%p)", xg2_symbol((void*)eip), (void*)eip);
    return where;
}
extern "C" uint64_t xg2_test_ram_hash(void);

bool SampleGameSpin(Thread* t, uintptr_t* outEip, uint64_t* outHash) {
    *outEip = 0;
    *outHash = 0;
    if (!t || !t->host || t->suspended) return false;
    if (!HostSuspend(t->host)) return false;
    const uintptr_t ip = HostIp(t->host);
    *outEip = ip;
    const bool inGame = InGameCode(ip);
    if (inGame) *outHash = xg2_test_ram_hash();
    HostResume(t->host);
    return inGame;
}

void TestTimer() {
    timeBeginPeriod(1);
    const bool paced = xg2_test_mode() == 2;
    const char* s = std::getenv("XG2_TEST_SPIN_MS");
    const long long spinNs = (s ? std::atol(s) : 30) * 1000000LL, hardNs = 2000000000LL;
    long long next = NowNs();
    gViStartNs = next;
    for (;;) {
        next += kViPeriodNs;
        bool forced = false, hard = false;
        uintptr_t eip = 0;
        u32 n;
        {
            std::unique_lock<std::mutex> lk(gM);
            long long checkFrom = -1, sameSince = 0;  // the loop check: since when the memory has stayed unchanged
            uint64_t sameHash = 0;
            for (;;) {
                const long long now = NowNs();
                if (!paced || now >= next) {
                    if (gRunning == nullptr) break;
                    const long long since = (std::max)(gLastSwitchNs.load(), paced ? next : 0LL);
                    if (since != checkFrom) {  // the CPU changed hands (or a frame was drawn): start again
                        checkFrom = since;
                        sameSince = 0;
                    }
                    if (!gTestGfxWait && now - since > spinNs) {
                        uint64_t h = 0;
                        if (SampleGameSpin(gRunning, &eip, &h)) {
                            if (!sameSince || h != sameHash) {
                                sameHash = h;
                                sameSince = now;
                            } else if (now - sameSince > spinNs) {
                                forced = true;
                                break;
                            }
                        }
                        if (now - since > hardNs) {
                            forced = hard = true;
                            break;
                        }
                    }
                }
                gQuietCv.wait_for(lk, std::chrono::milliseconds(1));
            }
            n = ++gRetraces;
            static int sLogged = 0;
            if (forced && gRunning && (hard || sLogged++ < 20)) {
                std::fprintf(stderr, "[xg2] test mode: retrace %u forced%s: thread %d (priority %d) in %s\n", n,
                             hard ? " after 2 s (this run may not repeat)" : "", gRunning->n64 ? gRunning->n64->id : -1,
                             gRunning->pri, WhereIs(eip).c_str());
            }
            // the audio "played" during a retrace: 22050 Hz / 59.94 Hz stereo frames (before any thread wakes)
            long long q = gAiQueued.load();
            while (!gAiQueued.compare_exchange_weak(q, q > 367868 ? q - 367868 : 0)) {
            }
            xg2_test_retrace(n, forced);
            if (gViEvent.mq && gViEvent.every && n % gViEvent.every == 0) SendLocked(lk, gViEvent.mq, gViEvent.msg, 0);
            if (gEvents[OS_EVENT_VI].mq) SendLocked(lk, gEvents[OS_EVENT_VI].mq, gEvents[OS_EVENT_VI].msg, 0);
            if (forced) TryPreempt();
            gLastSwitchNs = NowNs();
        }
        if (n % 60 == 0) WatchPrint();
    }
}

// Freeze report (12-11: a run on the user's other PC stopped mid-load with nothing in the log). Once a second:
// has the game made a new frame, and has the window's thread (port/src/main.cpp) gone round its loop? Either one
// standing still for 10 s writes a FREEZE section to the log: what each game thread waits on and where the
// running one (and, on Windows, the window's thread) is; and a line when it moves again. Not in test mode, which
// has its own checks. (A minimized window may stop frames too: the "moving again" line then tells the two apart.)
extern "C" volatile unsigned xg2_main_beats;  // port/src/main.cpp: one per pass of the window's loop
extern "C" void* xg2_main_thread;             // ... its thread (Windows; null elsewhere)
#ifdef _WIN32
extern "C" volatile unsigned gXg2WndMsg, gXg2WndParam;  // our libultraship patch (gfx_dxgi.cpp): the message in hand
#endif
// The report's lines go straight to the log's file, not through stderr's FILE: a frozen thread may hold that
// FILE's lock (12-12: a game thread paused mid-print on the Deck, and the report could not write a word). No
// allocation either, for the same reason (the memory allocator's locks).
void RawLog(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n >= (int)sizeof buf) n = (int)sizeof buf - 1;
#ifdef _WIN32
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), buf, (DWORD)n, &written, nullptr);
#else
    const ssize_t written = write(STDERR_FILENO, buf, (size_t)n);
    (void)written;
#endif
}
void FreezeReport(const char* what, bool mainStuck) {
    RawLog("\n[xg2] FREEZE: %s (frames %u, audio %u, retraces %u)\n", what, gGfxTasks.load(), gAudioTasks.load(),
           gRetraces.load());
    // the scheduler's lock: a thread stuck holding it is itself the answer
    std::unique_lock<std::mutex> lk(gM, std::defer_lock);
    for (int i = 0; i < 100 && !lk.try_lock(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (!lk.owns_lock()) {
        RawLog("[xg2] the game's thread lock is held (not let go for 1 s)\n");
    } else {
        static const char* kSt = "SRrWP";  // Stopped, Ready, running, Waiting, Parked
        char th[512];
        size_t at = 0;
        th[0] = 0;
        for (auto& [key, t] : gThreads) {
            if (at + 32 >= sizeof th) break;
            at += (size_t)std::snprintf(th + at, sizeof th - at, " [%d p%d %c]", t->n64 ? t->n64->id : -1, t->pri,
                                        kSt[t->st]);
        }
        RawLog("[xg2] game threads (id, priority, Stopped/Ready/running/Waiting/Parked):%s\n", th);
    }
    Thread* r = gRunning;
    if (r && r->host && !r->suspended && HostSuspend(r->host)) {
        const uintptr_t ip = HostIp(r->host);
        HostResume(r->host);  // (let go before naming the place: that may take locks the thread holds)
        RawLog("[xg2] running: game thread %d at %p\n", r->n64 ? r->n64->id : -1, (void*)ip);
        RawLog("[xg2]   which is %s\n", WhereIs(ip).c_str());
#ifdef _WIN32
        if (!r->suspended && HostSuspend(r->host)) {  // its call stack (last: the stack walk itself takes locks)
            PrintStack(r->host);
            HostResume(r->host);
        }
#endif
    } else {
        RawLog("[xg2] no game thread is running (all wait)\n");
    }
    if (lk.owns_lock()) lk.unlock();
#ifdef _WIN32
    if (mainStuck && xg2_main_thread && SuspendThread((HANDLE)xg2_main_thread) != (DWORD)-1) {
        // (the message: 0x112 WM_SYSCOMMAND with 0xF010 move / 0xF000 size is the window being dragged or
        // resized, 0xA1 a click on its frame: Windows holds the thread for those)
        RawLog("[xg2] the window's thread (last window message 0x%X, parameter 0x%X):\n", gXg2WndMsg, gXg2WndParam);
        PrintStack(xg2_main_thread);
        ResumeThread((HANDLE)xg2_main_thread);
    }
#else
    (void)mainStuck;
#endif
}
void FreezeWatch() {
    const int kSeconds = 10;
    u32 lastFrames = gGfxTasks.load();
    unsigned lastBeats = xg2_main_beats;
    int still = 0, mainStill = 0;
    bool told = false, mainTold = false;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const u32 frames = gGfxTasks.load();
        const unsigned beats = xg2_main_beats;
        // (no frame yet at all: start-up, not watched)
        still = frames != lastFrames || frames == 0 ? 0 : still + 1;
        mainStill = beats != lastBeats ? 0 : mainStill + 1;
        lastFrames = frames;
        lastBeats = beats;
        if (still == 0 && told) {
            RawLog("[xg2] the game makes frames again\n");
            told = false;
        }
        if (mainStill == 0 && mainTold) {
            RawLog("[xg2] the window's thread runs again\n");
            mainTold = false;
        }
        if (still >= kSeconds && !told) {
            told = true;
            FreezeReport("no new frame from the game for 10 s", mainStill >= kSeconds);
            if (mainStill >= kSeconds) mainTold = true;
        } else if (mainStill >= kSeconds && !mainTold) {
            mainTold = true;
            FreezeReport("the window's thread has not gone round its loop for 10 s", true);
        }
    }
}

void ViTimer() {
    if (TestOn()) {
        TestTimer();
        return;
    }
    std::thread(FreezeWatch).detach();
    // Windows sleeps and timers default to a 15.6 ms resolution, too coarse for a 16.7 ms retrace and for the
    // presenter's frame pacing (which uses a waitable timer): at 60 fps both round up to two periods, and the game
    // ran at half speed. 1 ms for the whole process.
    timeBeginPeriod(1);
    auto next = std::chrono::steady_clock::now();
    gViStartNs = std::chrono::duration_cast<std::chrono::nanoseconds>(next.time_since_epoch()).count();
    const auto frame = std::chrono::nanoseconds(kViPeriodNs);
    for (;;) {
        next += frame;
        std::this_thread::sleep_until(next);
        u32 n = ++gRetraces;
        if (n % 60 == 0) WatchPrint();
        std::unique_lock<std::mutex> lk(gM);
        if (gViEvent.mq && gViEvent.every && n % gViEvent.every == 0) SendLocked(lk, gViEvent.mq, gViEvent.msg, 0);
        if (gEvents[OS_EVENT_VI].mq) SendLocked(lk, gEvents[OS_EVENT_VI].mq, gEvents[OS_EVENT_VI].msg, 0);
        TryPreempt();
    }
}

auto gStart = std::chrono::steady_clock::now();

// ---------------------------------------------------------------- matrices (libultra gu, Mtx = s32[16])
typedef f32 MtxF[4][4];
typedef f32 MtxRow[4];  // a matrix parameter the game passes: MtxRow* P32 (4 bytes, docs/PORT_64BIT.md rule 2)
const f32 kDegToRad = 3.14159265358979323846f / 180.0f;

// libultra's sinf and cosf, as the N64 runs them (func_8007B5A8, func_80079DB8: an odd polynomial in double
// precision after reducing by pi, with the same constants and the same order of operations). The C runtimes' own
// differ from these, and from each other (32- and 64-bit Windows, Linux), in the last bit: with these, every
// build computes what the N64 did, bit for bit (replays, and later netplay, between builds depend on it)
constexpr double kSinP1 = -0x1.55554bc83656dp-3, kSinP2 = 0x1.110ed3804c2a0p-7, kSinP3 = -0x1.9f6ffeea56814p-13,
                 kSinP4 = 0x1.5dbdf0e314bfep-19;
constexpr double kRecipPi = 0x1.45f306dc9c883p-2, kPiHi = 0x1.921fb5p+1, kPiLo = 0x1.110b4611a6263p-25;
double N64SinPoly(double dx) {
    const double xsq = dx * dx;
    const double poly = ((kSinP4 * xsq + kSinP3) * xsq + kSinP2) * xsq + kSinP1;
    return dx * xsq * poly + dx;
}
int N64TrigClass(f32 x) {  // the exponent and the mantissa's top bit
    uint32_t b;
    std::memcpy(&b, &x, 4);
    return (int)(b >> 22) & 0x1FF;
}
f32 N64TrigOut(f32 x) {  // out of range: 0, or libultra's NaN (__libm_qnan_f) for a NaN
    const uint32_t nan = 0x7F810000u;
    f32 f = 0.0f;
    if (x != x) std::memcpy(&f, &nan, 4);
    return f;
}
f32 N64SinF(f32 x) {
    const int c = N64TrigClass(x);
    if (c < 255) {  // |x| < 1.5
        return c < 230 ? x : (f32)N64SinPoly(x);  // (|x| < 2^-12: x itself)
    }
    if (c >= 310) return N64TrigOut(x);
    double dx = x, dn = dx * kRecipPi;
    const s32 n = (s32)(dn >= 0.0 ? dn + 0.5 : dn - 0.5);
    dn = n;
    dx -= dn * kPiHi;
    dx -= dn * kPiLo;
    const f32 r = (f32)N64SinPoly(dx);
    return (n & 1) ? -r : r;
}
f32 N64CosF(f32 x) {
    if (N64TrigClass(x) >= 310) return N64TrigOut(x);
    double dx = 0.0f < x ? x : -x, dn = dx * kRecipPi + 0.5;
    const s32 n = (s32)(dn >= 0.0 ? dn + 0.5 : dn - 0.5);
    dn = n - 0.5;
    dx -= dn * kPiHi;
    dx -= dn * kPiLo;
    const f32 r = (f32)N64SinPoly(dx);
    return (n & 1) ? -r : r;
}

void MtxF2L(const MtxF mf, s32* m) {
    s32* ai = m;
    s32* af = m + 8;
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j += 2) {
            s32 e1 = (s32)(mf[i][j] * 65536.0f);
            s32 e2 = (s32)(mf[i][j + 1] * 65536.0f);
            *ai++ = (s32)(((u32)e1 & 0xFFFF0000u) | (((u32)e2 >> 16) & 0xFFFF));
            *af++ = (s32)(((u32)e1 << 16) | ((u32)e2 & 0xFFFF));
        }
    }
}

void MtxL2F(MtxF mf, const s32* m) {
    const s32* ai = m;
    const s32* af = m + 8;
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j += 2) {
            u32 ih = (u32)*ai++, fh = (u32)*af++;
            mf[i][j] = (s32)((ih & 0xFFFF0000u) | (fh >> 16)) / 65536.0f;
            mf[i][j + 1] = (s32)((ih << 16) | (fh & 0xFFFF)) / 65536.0f;
        }
    }
}

void MtxIdentF(MtxF mf) {
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) mf[i][j] = i == j ? 1.0f : 0.0f;
}

void Normalize(f32* x, f32* y, f32* z) {
    f32 m = 1.0f / sqrtf(*x * *x + *y * *y + *z * *z);
    *x *= m;
    *y *= m;
    *z *= m;
}

void LookAtF(MtxF mf, f32 xe, f32 ye, f32 ze, f32 xa, f32 ya, f32 za, f32 xu, f32 yu, f32 zu, f32* right, f32* up) {
    f32 xl = xa - xe, yl = ya - ye, zl = za - ze;
    f32 len = -1.0f / sqrtf(xl * xl + yl * yl + zl * zl);
    xl *= len;
    yl *= len;
    zl *= len;
    f32 xr = yu * zl - zu * yl, yr = zu * xl - xu * zl, zr = xu * yl - yu * xl;
    len = 1.0f / sqrtf(xr * xr + yr * yr + zr * zr);
    xr *= len;
    yr *= len;
    zr *= len;
    xu = yl * zr - zl * yr;
    yu = zl * xr - xl * zr;
    zu = xl * yr - yl * xr;
    len = 1.0f / sqrtf(xu * xu + yu * yu + zu * zu);
    xu *= len;
    yu *= len;
    zu *= len;
    mf[0][0] = xr; mf[1][0] = yr; mf[2][0] = zr; mf[3][0] = -(xe * xr + ye * yr + ze * zr);
    mf[0][1] = xu; mf[1][1] = yu; mf[2][1] = zu; mf[3][1] = -(xe * xu + ye * yu + ze * zu);
    mf[0][2] = xl; mf[1][2] = yl; mf[2][2] = zl; mf[3][2] = -(xe * xl + ye * yl + ze * zl);
    mf[0][3] = mf[1][3] = mf[2][3] = 0.0f;
    mf[3][3] = 1.0f;
    if (right) { right[0] = xr; right[1] = yr; right[2] = zr; }
    if (up) { up[0] = xu; up[1] = yu; up[2] = zu; }
}

void RotateF(MtxF mf, f32 a, f32 x, f32 y, f32 z) {
    Normalize(&x, &y, &z);
    a *= kDegToRad;
    f32 s = N64SinF(a), c = N64CosF(a);
    f32 ab = x * y * (1 - c), bc = y * z * (1 - c), ca = z * x * (1 - c);
    MtxIdentF(mf);
    mf[0][0] = x * x + c * (1 - x * x);
    mf[1][1] = y * y + c * (1 - y * y);
    mf[2][2] = z * z + c * (1 - z * z);
    mf[2][1] = bc - x * s; mf[1][2] = bc + x * s;
    mf[0][2] = ca - y * s; mf[2][0] = ca + y * s;
    mf[1][0] = ab - z * s; mf[0][1] = ab + z * s;
}

void RpyF(MtxF mf, f32 r, f32 p, f32 h, f32 s) {
    r *= kDegToRad;
    p *= kDegToRad;
    h *= kDegToRad;
    f32 sr = N64SinF(r), cr = N64CosF(r), sp = N64SinF(p), cp = N64CosF(p), sh = N64SinF(h), ch = N64CosF(h);
    mf[0][0] = cp * ch * s; mf[0][1] = cp * sh * s; mf[0][2] = -sp * s; mf[0][3] = 0;
    mf[1][0] = (sr * sp * ch - cr * sh) * s; mf[1][1] = (sr * sp * sh + cr * ch) * s; mf[1][2] = sr * cp * s; mf[1][3] = 0;
    mf[2][0] = (cr * sp * ch + sr * sh) * s; mf[2][1] = (cr * sp * sh - sr * ch) * s; mf[2][2] = cr * cp * s; mf[2][3] = 0;
    mf[3][0] = mf[3][1] = mf[3][2] = 0;
    mf[3][3] = 1;
}

s16 SinTable(u32 i) {  // libultra's 1024-entry quarter-wave table, read from the player's ROM
    const u8* p = xg2_image(0x80094A60 + i * 2, 2);
    return p ? (s16)(p[0] << 8 | p[1]) : 0;
}

} // namespace

extern "C" void xg2_convert_dma(u32 dev, void* dst, u32 n);
extern "C" void xg2_assets_init(void);

extern "C" {

// test mode: the game's host threads, created first thing at start-up (see StartHost)
void xg2_test_prestart(void) {
    for (int k = 0; k < kPool; k++) std::thread(PoolMain, k).detach();
}

// test mode: the addresses of those stacks (the fingerprint leaves out pointers into them: testmode.cpp)
void xg2_test_stack_range(unsigned* lo, unsigned* hi) {
    *lo = xg2_p32_encode(FixedStackBase());
    *hi = *lo + kPool * (kFixedStackSize + kFixedStackGap);
}

// ================================================================ threads and messages
void func_8007BD08(OSThreadHead* P32 t, s32 id, void (* P32 entry)(void*), void* P32 arg, void* P32 sp, s32 pri) {  // osCreateThread
    std::unique_lock<std::mutex> lk(gM);
    Thread*& th = gThreads[t];
    // a struct used again after osDestroyThread: its old host thread stays parked for good, so the new N64
    // thread needs a Thread (and host thread) of its own
    if (th && th->hostStarted) {
        th->st = Thread::Parked;
        if (th == gRunning) gRunning = nullptr;
        th = nullptr;
    }
    if (!th) th = new Thread();
    th->n64 = t;
    th->entry = entry;
    th->arg = arg;
    th->pri = pri;
    th->st = Thread::Stopped;
    std::memset(t, 0, sizeof(*t));
    t->id = id;
    t->priority = pri;
    t->state = 1;  // OS_STATE_STOPPED
}

void func_8007D0E8(OSThreadHead* P32 t) {  // osStartThread
    std::unique_lock<std::mutex> lk(gM);
    Thread* th = gThreads[t];
    if (!th || th->st != Thread::Stopped) return;
    MakeReady(th);
    t->state = 2;  // OS_STATE_RUNNABLE
    if (!th->hostStarted) {
        th->hostStarted = true;
        StartHost(th);
    }
    MaybeYield(lk);
}

void func_8007C848(OSThreadHead* P32 t) {  // osDestroyThread
    std::unique_lock<std::mutex> lk(gM);
    Thread* th = t ? gThreads[t] : tSelf;
    if (!th) return;
    th->st = Thread::Parked;
    for (auto* waits : {&gRecvWait, &gSendWait})
        for (auto& [q, d] : *waits) d.erase(std::remove(d.begin(), d.end(), th), d.end());
    if (th == tSelf) {
        Dispatch();
#ifdef __aarch64__
        return;
#else
        for (;;) th->cv.wait(lk);
#endif
    }
    if (th == gRunning) Dispatch();
}

void func_8007D008(OSThreadHead* P32 t, s32 pri) {  // osSetThreadPri
    std::unique_lock<std::mutex> lk(gM);
    Thread* th = t ? gThreads[t] : tSelf;
    if (!th) return;
    th->pri = pri;
    if (th->n64) th->n64->priority = pri;
    if (th == tSelf && pri == 0) {  // the boot thread becoming the idle loop: park it instead of spinning
        th->st = Thread::Parked;
        Dispatch();
        for (;;) th->cv.wait(lk);
    }
    MaybeYield(lk);
}

void func_8007BCD8(OSMesgQueue* P32 mq, OSMesg* P32 buf, s32 count) {  // osCreateMesgQueue
    std::unique_lock<std::mutex> lk(gM);
    mq->mtqueue = mq->fullqueue = nullptr;
    mq->validCount = 0;
    mq->first = 0;
    mq->msgCount = count;
    mq->msg = buf;
    gRecvWait[mq].clear();
    gSendWait[mq].clear();
}

s32 func_8007CE48(OSMesgQueue* P32 mq, OSMesg msg, s32 flag) {  // osSendMesg
    std::unique_lock<std::mutex> lk(gM);
    return SendLocked(lk, mq, msg, flag);
}

s32 func_8007CD08(OSMesgQueue* P32 mq, OSMesg* P32 msg, s32 flag) {  // osRecvMesg
    if (tSelf) tSelf->recvFrom = _ReturnAddress();
    std::unique_lock<std::mutex> lk(gM);
    while (mq->validCount == 0) {
        if (!flag || tSelf == nullptr) return -1;
        gRecvWait[mq].push_back(tSelf);
        Block(lk, Thread::Waiting);
    }
    if (msg) *msg = mq->msg[mq->first];
    mq->first = (mq->first + 1) % mq->msgCount;
    mq->validCount--;
    WakeOne(gSendWait[mq]);
    MaybeYield(lk);
    return 0;
}

void func_8007CF98(s32 ev, OSMesgQueue* P32 mq, OSMesg msg) {  // osSetEventMesg
    std::unique_lock<std::mutex> lk(gM);
    if (ev >= 0 && ev < OS_NUM_EVENTS) gEvents[ev] = { mq, msg };
}

u64 func_8007C948(void) {  // osGetTime: 46.875 MHz count
    if (TestOn()) {  // test mode: the retraces so far, plus a little per call (a loop timing itself still moves on)
        static std::atomic<u32> sAt{ 0 }, sCalls{ 0 };
        const u32 r = gRetraces.load();
        if (sAt.exchange(r) != r) sCalls = 0;
        const u32 c = (std::min)(++sCalls, 40000u);
        return (u64)r * 46875000ull * 1001 / 60000 + (u64)c * 16;
    }
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - gStart).count();
    return (u64)(ns * 46875 / 1000000);
}

extern u32 D_80000300;      // osTvType (low RAM, set by the boot ROM on hardware)
void func_8007C9E8(void) {  // osInitialize
    D_80000300 = 1;         // OS_TV_NTSC
}

// ================================================================ caches and addresses (nothing to do on PC)
void func_8007BA98(void* P32 p, s32 n) {}  // osInvalDCache
void func_8007BB48(void* P32 p, s32 n) {}  // osInvalICache
void func_8007BC28(void* P32 p, s32 n) {}  // osWritebackDCache
void func_8007BCA8(void) {}            // osWritebackDCacheAll
u32 func_8007D688(void* P32 p) {           // osVirtualToPhysical: addresses stay host addresses
    return xg2_p32_encode(p);
}

// ================================================================ video
void func_80086DD8(s32 pri) {  // osCreateViManager
    bool expected = false;
    if (gViRunning.compare_exchange_strong(expected, true)) std::thread(ViTimer).detach();
}
void func_800872A8(OSMesgQueue* P32 mq, OSMesg msg, u32 every) {  // osViSetEvent
    std::unique_lock<std::mutex> lk(gM);
    gViEvent = { mq, msg, every };
}
void func_80087318(void* P32 mode) {}         // osViSetMode
void func_80087388(u32 features) {}       // osViSetSpecialFeatures
void func_80087548(f32 x) {}              // osViSetXScale
void func_80087678(f32 y) {}              // osViSetYScale
void func_800876D8(void* P32 fb) {}           // osViSwapBuffer (the renderer presents frames itself)
void func_80087A88(s32 black) {}          // osViBlack (s32, not u8: see PakCompany)

// ================================================================ RSP tasks
// A graphics task's display list is drawn by libultraship on the main thread (the window's thread); the
// game thread waits for it, as the N64 waits for the RSP/RDP, then gets its SP and DP "done" events.
// Audio tasks complete at once (silent for now).
static std::mutex gGfxM;
static std::condition_variable gGfxCv;
static void* gGfxDl = nullptr;
static bool gGfxDone = false;
static u32* P32 gGfxTask = nullptr;     // the graphics task being drawn (the game's: as the game passes it)
static bool gGfxYielded = false;        // ... "yielded" to an audio task (it keeps drawing)
static bool gGfxPendingDone = false;    // ... finished while yielded
void xg2_interp_submit(void);  // port/src/interp.cpp (this is inside extern "C")
static u32 gGfxStamp = 0;      // the retrace count when the graphics task being drawn was submitted
u32 xg2_gfx_stamp(void) {      // high frame rate (port/src/main.cpp): the frame's game time, in retraces
    std::lock_guard<std::mutex> lk(gGfxM);
    return gGfxStamp;
}

void func_80086A44(void* P32 task) {}  // osSpTaskLoad
void func_80086BD4(u32* P32 task) {    // osSpTaskStartGo: OSTask {type, ..., data_ptr at word 12, ...}
    if (task && task[0] == 2) {  // M_AUDTASK: run its command list now (data_ptr, data_size in bytes)
        gAudioTasks++;
        extern void xg2_audio_run_task(const void* list, s32 count);
        if (task[12]) xg2_audio_run_task(xg2_p32_decode(task[12]), (s32)(task[13] / 8));
    }
    if (task && task[0] == 1 && task[12] != 0) {  // M_GFXTASK
        gGfxTasks++;
        // developer aid: XG2_STALE=1 reports display-list calls into the other frame's sub-list buffer (a pointer
        // kept from an earlier frame, whose memory is being rebuilt), with the commands before each call
        static const bool sCheckStale = std::getenv("XG2_STALE") != nullptr;
        if (sCheckStale) {
            u32 S = xg2_pc_to_n64(*(void* P32*)xg2_n64_to_pc(0x80173C10));  // next frame's sub-list start
            static int sReports = 0;
            std::function<void(const u32*, int)> walk = [&](const u32* c, int depth) {
                for (int n = 0; n < 20000 && sReports < 30; n++, c += 2) {
                    u32 op = c[0] >> 24;
                    if (op == 0xDF) return;
                    if (op != 0xDE) continue;
                    u32 t = xg2_pc_to_n64(xg2_p32_decode(c[1]));
                    // by now the game has set up the next frame (S, E): its sub-list area is the other buffer's
                    if (t >= S && t < S + 0x1F540 - 0x10DE0) {
                        std::fprintf(stderr, "[xg2] stale call: frame %u, DE at %08X -> %08X (next frame's sub-lists from %08X):\n",
                                     gGfxTasks.load(), xg2_pc_to_n64(c), t, S);
                        for (int i = -8; i <= 0; i++) std::fprintf(stderr, "    %08X %08X\n", c[i * 2], c[i * 2 + 1]);
                        sReports++;
                    } else if (depth < 6 && t >= 0x80000000 && t < 0x80400000 && xg2_n64_to_pc(t)) {
                        walk((const u32*)xg2_n64_to_pc(t), depth + 1);
                    }
                    if ((c[0] >> 16) & 1) return;  // branch
                }
            };
            walk((const u32*)xg2_p32_decode(task[12]), 0);
        }
        // developer aid: XG2_DL_LOG=1 writes one line per frame to dl_log.txt: every display-list call target
        // (as the game wrote it, segment or N64 address), to find models that drop out or pop in for a frame
        static FILE* sDlLog = std::getenv("XG2_DL_LOG") ? std::fopen("dl_log.txt", "w") : nullptr;
        if (sDlLog) {
            std::fprintf(sDlLog, "%u:", gGfxTasks.load());
            std::function<void(const u32*, int)> walk = [&](const u32* c, int depth) {
                for (int n = 0; n < 40000; n++, c += 2) {
                    u32 op = c[0] >> 24;
                    if (op == 0xDF) return;
                    if (op != 0xDE) continue;
                    u32 t = xg2_pc_to_n64(xg2_p32_decode(c[1]));
                    std::fprintf(sDlLog, " %08X", t ? t : c[1]);
                    if (depth < 8 && t >= 0x80000000 && t < 0x80800000 && xg2_n64_to_pc(t))
                        walk((const u32*)xg2_n64_to_pc(t), depth + 1);
                    if ((c[0] >> 16) & 1) return;  // branch
                }
            };
            walk((const u32*)xg2_p32_decode(task[12]), 0);
            std::fprintf(sDlLog, "\n");
            std::fflush(sDlLog);
        }
        if (TestOn()) {  // test mode: the frame is drawn before this thread carries on, then "done" (TestTimer)
            {
                std::unique_lock<std::mutex> lk(gGfxM);
                gGfxTask = task;
                xg2_interp_submit();
                gGfxStamp = gRetraces.load();
                gGfxYielded = gGfxPendingDone = false;
                gGfxDl = xg2_p32_decode(task[12]);
                gGfxDone = false;
                gTestGfxWait = true;
                gGfxCv.notify_all();
                gGfxCv.wait(lk, [] { return gGfxDone; });
                gGfxTask = nullptr;
            }
            gLastSwitchNs = NowNs();
            gTestGfxWait = false;
            PostEvent(OS_EVENT_SP);
            PostEvent(OS_EVENT_DP);
            xg2_test_scrub();
            return;
        }
        // As on the N64 the task runs while the game carries on: the main thread draws it, and its SP and DP
        // "done" events come when the frame is drawn (xg2_gfx_done). The game's scheduler meanwhile keeps
        // serving the retrace: it yields the graphics task to run audio, then "restarts" it (no-op here).
        std::unique_lock<std::mutex> lk(gGfxM);
        if (task == gGfxTask && gGfxYielded) {  // resuming after a yield: it never stopped drawing
            gGfxYielded = false;
            if (gGfxPendingDone) {  // finished while yielded: report it now
                gGfxPendingDone = false;
                gGfxTask = nullptr;
                lk.unlock();
                PostEvent(OS_EVENT_SP);
                PostEvent(OS_EVENT_DP);
            }
            return;
        }
        gGfxCv.wait(lk, [] { return gGfxTask == nullptr; });  // one frame on the "RSP" at a time
        gGfxTask = task;
        xg2_interp_submit();  // the matrix tags written so far belong to this frame (port/src/interp.cpp)
        gGfxStamp = gRetraces.load();  // ... and its game time: the retraces so far
        gGfxYielded = gGfxPendingDone = false;
        gGfxDl = xg2_p32_decode(task[12]);
        gGfxDone = false;
        gGfxCv.notify_all();
        return;
    }
    PostEvent(OS_EVENT_SP);
    if (task && task[0] == 1) PostEvent(OS_EVENT_DP);
}

// main thread: the display list waiting to be drawn (waits up to timeoutMs), or nullptr
void* xg2_take_gfx(u32 timeoutMs) {
    std::unique_lock<std::mutex> lk(gGfxM);
    gGfxCv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [] { return gGfxDl != nullptr && !gGfxDone; });
    return gGfxDone ? nullptr : gGfxDl;
}
void xg2_gfx_done(void) {
    bool post = false;
    {
        std::lock_guard<std::mutex> lk(gGfxM);
        gGfxDone = true;
        gGfxDl = nullptr;
        if (TestOn()) {
            // test mode: the game thread waiting in osSpTaskStartGo sends the events itself
        } else if (gGfxYielded) {
            gGfxPendingDone = true;  // the scheduler restarts it first, then expects its end
        } else {
            gGfxTask = nullptr;
            post = true;
        }
        gGfxCv.notify_all();
    }
    if (post) {
        PostEvent(OS_EVENT_SP);
        PostEvent(OS_EVENT_DP);  // M_GFXTASK ends with a full sync
    }
}
void func_80086D28(void) {  // osSpTaskYield: a frame still being drawn "yields" at once (SP event)
    bool post = false;
    {
        std::lock_guard<std::mutex> lk(gGfxM);
        if (gGfxTask && !gGfxDone && !gGfxYielded) {
            gGfxYielded = true;
            post = true;
        }
    }
    if (post) PostEvent(OS_EVENT_SP);
}
u32 func_80086D48(void* P32 task) {  // osSpTaskYielded
    std::lock_guard<std::mutex> lk(gGfxM);
    return task != nullptr && task == gGfxTask && gGfxYielded;
}

// ================================================================ cartridge (PI): reads come from the player's ROM
void func_8008CF18(s32 pri, OSMesgQueue* P32 cmdQ, OSMesg* P32 cmdBuf, s32 n) {}  // osCreatePiManager
s32 func_8008E518(void* P32 mb, s32 pri, s32 dir, u32 devAddr, void* P32 vAddr, u32 n, OSMesgQueue* P32 mq) {  // osPiStartDma
    unsigned size = 0;
    const u8* rom = xg2_rom(&size);
    u32 off = devAddr & 0x0FFFFFFF;
    if (dir == 0 && rom && off < size) {
        u32 len = off + n <= size ? n : size - off;
        std::memcpy(vAddr, rom + off, len);
        xg2_convert_dma(off, vAddr, len);  // files the game reads raw, into PC byte order (assets.cpp)
    }
    std::unique_lock<std::mutex> lk(gM);
    if (mq) SendLocked(lk, mq, mb, 0);
    return 0;
}

// ================================================================ controllers (input not connected yet: nothing pressed)
extern "C" void xg2_input_init(void);
extern "C" void xg2_input_read(u8* pads);
extern "C" int xg2_input_ports(void);
static void ContInit(u8* bits, u8* status) {
    xg2_input_init();
    int ports = xg2_input_ports();
    *bits = (u8)((1 << ports) - 1);
    for (int i = 0; i < 4; i++) {
        bool on = i < ports;
        status[i * 4 + 0] = on ? 0x05 : 0;      // type CONT_TYPE_NORMAL (u16, stored little-endian on PC)
        status[i * 4 + 1] = 0;
        status[i * 4 + 2] = i == 0 ? 1 : 0;     // status: CONT_CARD_ON (the emulated Controller Pak) in port 1
        status[i * 4 + 3] = on ? 0 : 8;         // errno: CONT_NO_RESPONSE_ERROR for absent ports
    }
}
s32 func_80088048(OSMesgQueue* P32 mq, u8* P32 bits, u8* P32 status) {  // osContInit
    ContInit(bits, status);
    xg2_test_scrub();  // (test mode: SDL's set-up left its own values on this thread's stack)
    return 0;
}
s32 func_80087DE8(OSMesgQueue* P32 mq) {  // osContStartReadData: the SI completion event follows
    PostEvent(OS_EVENT_SI);
    return 0;
}
void func_80087EAC(u8* P32 pads) {  // osContGetReadData: OSContPad {u16 button; s8 x, y; u8 errno} x4
    xg2_input_read(pads);
    xg2_test_scrub();
}
s32 func_80087BC8(OSMesgQueue* P32 mq) {  // osContStartQuery
    PostEvent(OS_EVENT_SI);
    return 0;
}
void func_80087C4C(u8* P32 status) {  // osContGetQuery
    u8 bits;
    ContInit(&bits, status);
    xg2_test_scrub();
}

// ================================================================ Controller Pak: one emulated pak in port 1
// The libultra file API (osPfs*) over a 16-entry directory and 123 pages of 256 bytes, like a real pak. Kept in
// saves/xg2.mpk in the standard Controller Pak image format (32 KB, as emulators use), so saves move to and from
// emulators and real paks. The game's save is the N64's bytes on PC too (800DD418, 800DDC5C, 80072AD4,
// 800727EC). Each start copies the pak to saves/backups (last 5 kept). No rumble pak.
// The options menu (Saves tab) lists, deletes, imports and exports through Xg2Pak* at the end of this file.
enum { PFS_ERR_NOPACK = 1, PFS_ERR_INVALID = 5, PFS_DATA_FULL = 7, PFS_DIR_FULL = 8, PFS_ERR_EXIST = 9 };
struct PakFile {
    bool used = false;
    u16 company = 0;
    u32 game = 0;
    u8 name[16] = {};
    u8 ext[4] = {};
    std::vector<u8> data;
};
PakFile gPak[16];
bool gPakLoaded = false;
std::recursive_mutex gPakMutex;  // the game thread (osPfs*) and the options menu
// (XG2_PAK: another pak image, for tests: port/src/testmode.cpp)
const char* kPakPath = std::getenv("XG2_PAK") ? std::getenv("XG2_PAK") : "saves/xg2.mpk";
const char* kOldPakPath = "xg2_controller_pak.sav";  // before 0.1.0: our own format, PC byte order
const u32 kPakPages = 123, kPakPage = 256, kPakSize = 128 * 256;

u16 Be16At(const u8* p) { return (u16)(p[0] << 8 | p[1]); }
u32 Be32At(const u8* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

// a Controller Pak image -> files; false if it is not one. Takes the 32 KB image, a 4-pak image (Mupen64Plus,
// RMG: the first pak) or a DexDrive file (.n64: a 0x1040-byte header first).
bool PakParse(std::vector<u8> img, PakFile* out, std::string* err) {
    if (img.size() == 0x1040 + kPakSize && std::memcmp(img.data(), "123-456-STD", 11) == 0) img.erase(img.begin(), img.begin() + 0x1040);
    if (img.size() < kPakSize) {
        if (err) *err = "not a Controller Pak file (too small)";
        return false;
    }
    const u8* inode = img.data() + 1 * kPakPage;
    const u8* notes = img.data() + 3 * kPakPage;
    for (int i = 0; i < 16; i++) out[i] = PakFile();
    for (int i = 0; i < 16; i++) {
        const u8* n = notes + i * 32;
        u32 game = Be32At(n);
        u16 company = Be16At(n + 4);
        u32 page = n[7];
        if (game == 0 && company == 0) continue;
        PakFile& f = out[i];
        std::vector<bool> seen(128, false);
        while (page >= 5 && page < 128 && !seen[page]) {
            seen[page] = true;
            f.data.insert(f.data.end(), img.begin() + page * kPakPage, img.begin() + (page + 1) * kPakPage);
            u16 next = Be16At(inode + page * 2);
            if (next == 1) break;  // end of the file
            page = next & 0xFF;
        }
        if (f.data.empty()) {
            if (err) *err = "a damaged Controller Pak file (a save points nowhere)";
            return false;
        }
        f.used = true;
        f.game = game;
        f.company = company;
        std::memcpy(f.ext, n + 12, 4);
        std::memcpy(f.name, n + 16, 16);
    }
    return true;
}

// files -> a 32 KB Controller Pak image, with the ID block and table checksums libultra checks
std::vector<u8> PakImage(const PakFile* files) {
    std::vector<u8> img(kPakSize, 0);
    u8 id[32] = {};
    for (int i = 0; i < 24; i++) id[i] = (u8)(0x58 + i * 7);  // a fixed "serial number"
    id[0x19] = 0x01;                                         // device id 0x0001
    id[0x1A] = 0x01;                                         // one bank
    u16 sum = 0, inv = 0;
    for (int i = 0; i < 28; i += 2) {
        u16 w = Be16At(id + i);
        sum += w;
        inv += (u16)~w;
    }
    id[0x1C] = sum >> 8, id[0x1D] = (u8)sum, id[0x1E] = inv >> 8, id[0x1F] = (u8)inv;
    for (u32 at : { 0x20u, 0x60u, 0x80u, 0xC0u }) std::memcpy(img.data() + at, id, 32);
    u8 inode[256];
    for (int p = 0; p < 128; p++) inode[p * 2] = 0, inode[p * 2 + 1] = p < 5 ? 0 : 3;  // 3: a free page
    u8* notes = img.data() + 3 * kPakPage;
    u32 next = 5;
    for (int i = 0; i < 16; i++) {
        const PakFile& f = files[i];
        if (!f.used) continue;
        u32 pages = (u32)(f.data.size() + kPakPage - 1) / kPakPage;
        if (pages == 0 || next + pages > 128) continue;
        u8* n = notes + i * 32;
        n[0] = f.game >> 24, n[1] = f.game >> 16, n[2] = f.game >> 8, n[3] = (u8)f.game;
        n[4] = f.company >> 8, n[5] = (u8)f.company;
        n[6] = 0, n[7] = (u8)next;
        n[8] = 0x02;  // occupied
        std::memcpy(n + 12, f.ext, 4);
        std::memcpy(n + 16, f.name, 16);
        std::memcpy(img.data() + next * kPakPage, f.data.data(), f.data.size());
        for (u32 k = 0; k < pages; k++) {
            u32 page = next + k;
            u16 link = k + 1 < pages ? (u16)(page + 1) : 1;  // 1: the last page
            inode[page * 2] = link >> 8, inode[page * 2 + 1] = (u8)link;
        }
        next += pages;
    }
    u32 isum = 0;
    for (int b = 10; b < 256; b++) isum += inode[b];
    inode[1] = (u8)isum;
    std::memcpy(img.data() + 1 * kPakPage, inode, 256);
    std::memcpy(img.data() + 2 * kPakPage, inode, 256);  // the backup copy
    return img;  // (the 16 notes, 32 bytes each, fill pages 3 and 4)
}

bool ReadAll(const std::string& path, std::vector<u8>* out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    out->resize(n > 0 ? (size_t)n : 0);
    bool ok = n <= 0 || std::fread(out->data(), (size_t)n, 1, f) == 1;
    std::fclose(f);
    return ok;
}
// a file moved over another one (replacing it in one step), a folder made if missing
#ifdef _WIN32
bool MoveOver(const char* from, const char* to) {
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) != 0;
}
void MakeDir(const char* dir) {
    CreateDirectoryA(dir, nullptr);
}
#else
bool MoveOver(const char* from, const char* to) {
    return std::rename(from, to) == 0;
}
void MakeDir(const char* dir) {
    mkdir(dir, 0755);
}
#endif
bool WriteAll(const std::string& path, const std::vector<u8>& data) {  // through a temporary file
    std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(data.data(), data.size(), 1, f) == 1;
    ok = std::fclose(f) == 0 && ok;
    if (ok) ok = MoveOver(tmp.c_str(), path.c_str());
    return ok;
}

void PakSave() {
    std::lock_guard<std::recursive_mutex> lock(gPakMutex);
    MakeDir("saves");
    if (!WriteAll(kPakPath, PakImage(gPak))) std::fprintf(stderr, "[xg2] could not write %s\n", kPakPath);
}

// copy the pak to saves/backups/xg2-<date>-<time>.mpk, keeping the newest 5
#ifndef _WIN32
void PakBackup() {
    std::vector<u8> img;
    if (!ReadAll(kPakPath, &img)) return;
    MakeDir("saves");
    MakeDir("saves/backups");
    const std::time_t now = std::time(nullptr);
    std::tm t = {};
    localtime_r(&now, &t);
    char name[96];
    std::snprintf(name, sizeof name, "saves/backups/xg2-%04d%02d%02d-%02d%02d%02d.mpk", t.tm_year + 1900, t.tm_mon + 1,
                  t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
    WriteAll(name, img);
    std::vector<std::string> all;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator("saves/backups", ec)) {
        std::string n;
        try {
            n = e.path().filename().string();
        } catch (const std::system_error&) {  // Windows: a name the code page cannot hold (not a backup of ours)
            continue;
        }
        if (n.rfind("xg2-", 0) == 0 && n.size() > 4 && n.compare(n.size() - 4, 4, ".mpk") == 0) all.push_back(n);
    }
    std::sort(all.begin(), all.end());  // the names sort by date
    for (size_t i = 0; i + 5 < all.size(); i++) std::remove(("saves/backups/" + all[i]).c_str());
}
#else
void PakBackup() {
    std::vector<u8> img;
    if (!ReadAll(kPakPath, &img)) return;
    CreateDirectoryA("saves", nullptr);
    CreateDirectoryA("saves\\backups", nullptr);
    SYSTEMTIME t;
    GetLocalTime(&t);
    char name[96];
    std::snprintf(name, sizeof name, "saves/backups/xg2-%04u%02u%02u-%02u%02u%02u.mpk", t.wYear, t.wMonth, t.wDay, t.wHour,
                  t.wMinute, t.wSecond);
    WriteAll(name, img);
    std::vector<std::string> all;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA("saves\\backups\\xg2-*.mpk", &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do all.push_back(fd.cFileName);
        while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    std::sort(all.begin(), all.end());  // the names sort by date
    for (size_t i = 0; i + 5 < all.size(); i++) DeleteFileA(("saves\\backups\\" + all[i]).c_str());
}
#endif

// the save of this game in a pre-0.1.0 pak: PC byte order in three places -> the N64's bytes
extern u16 D_80093EC0;  // the game's company code, game code and file extension (80072AD4)
extern s32 D_80093EC4;
s32 func_800DD418(s32);                // the save writer: with no buffer, its length
s32 func_80070560(u8* p, u32 n);       // the save checksum
void xg2_save_ghost(u8* data, u32 size, s32 to_n64);
// func_80070560's sum, here for bytes outside game memory (it takes a 32-bit pointer: a pak file's bytes are on
// this program's heap, which can be above 4 GB)
u32 SaveSum(const u8* p, u32 n) {
    u32 sum = 31, sh = 0, r = 0;  // (unsigned: the N64's sums wrap; bits 9-16 of r are the same either way)
    while (n--) {
        sum += (u32)(*p++ ^ ((r >> 9) & 0xFF)) << sh;
        r += 5;
        r *= 13;
        if (++sh >= 17) sh = 0;
    }
    return sum;
}
void PakMigrateGame(PakFile& f) {
    u32 size = (u32)f.data.size(), len = (u32)func_800DD418(0);
    if (len < 0x16A8 || len + 4 > size) return;
    u8* d = f.data.data();
    xg2_save_ghost(d + len - 0x16A8, 0x16A8, 1);  // the saved lap, last in the data
    for (u32 o = len; o < size - 4; o++) d[o] = (u8)(0xDEADBEEFu >> (24 - 8 * (o & 3)));  // padding words
    u32 c = SaveSum(d, size - 4);
    d[size - 4] = c >> 24, d[size - 3] = c >> 16, d[size - 2] = c >> 8, d[size - 1] = (u8)c;
}
bool PakLoadOld() {
    FILE* f = std::fopen(kOldPakPath, "rb");
    if (!f) return false;
    char magic[8] = {};
    bool ok = std::fread(magic, 1, 8, f) == 8 && std::memcmp(magic, "XG2PAK1", 8) == 0;
    for (PakFile& p : gPak) {
        if (!ok) break;
        u8 used = 0;
        u32 size = 0;
        if (std::fread(&used, 1, 1, f) != 1 || std::fread(&p.company, 2, 1, f) != 1 || std::fread(&p.game, 4, 1, f) != 1 ||
            std::fread(p.name, 16, 1, f) != 1 || std::fread(p.ext, 4, 1, f) != 1 || std::fread(&size, 4, 1, f) != 1 ||
            size > kPakPages * kPakPage)
            break;
        p.used = used != 0;
        p.data.resize(size);
        if (size && std::fread(p.data.data(), size, 1, f) != 1) break;
        if (p.used && p.company == D_80093EC0 && p.game == (u32)D_80093EC4) PakMigrateGame(p);
    }
    std::fclose(f);
    return ok;
}

void PakLoad() {
    std::lock_guard<std::recursive_mutex> lock(gPakMutex);
    if (gPakLoaded) return;
    gPakLoaded = true;
    std::vector<u8> img;
    std::string err;
    if (ReadAll(kPakPath, &img)) {
        if (!PakParse(img, gPak, &err)) std::fprintf(stderr, "[xg2] %s: %s; starting with an empty pak\n", kPakPath, err.c_str());
        PakBackup();
    } else if (PakLoadOld()) {  // the old save file: convert it once, keep the original beside it
        PakSave();
        MoveOver(kOldPakPath, "saves/xg2_controller_pak.sav.old");
        std::fprintf(stderr, "[xg2] converted %s to %s\n", kOldPakPath, kPakPath);
    }
}
bool PakHere(void* pfs) {  // OSPfs {s32 status; OSMesgQueue* queue; s32 channel; ...}: only port 1 has a pak
    PakLoad();
    return pfs && ((s32*)pfs)[2] == 0;
}
u32 PakUsedPages() {
    u32 n = 0;
    for (PakFile& p : gPak)
        if (p.used) n += (u32)p.data.size() / kPakPage;
    return n;
}
int PakFind(u16 company, u32 game, const u8* name, const u8* ext) {
    for (int i = 0; i < 16; i++)
        if (gPak[i].used && gPak[i].company == company && gPak[i].game == game && std::memcmp(gPak[i].name, name, 16) == 0 &&
            std::memcmp(gPak[i].ext, ext, 4) == 0)
            return i;
    return -1;
}

// A small parameter (u8, s16, u16) of a function the game calls is taken as 32 bits here and cut to its type inside.
// The game's files each declare these functions themselves, some with an s32 where libultra has a u16: the N64
// function cut the value to its own type whatever the caller passed; a Linux build trusts the caller to have
// done it and would use the 32 bits whole (tools/argwidth.py lists such calls: arg-port).
inline u16 PakCompany(s32 company) {
    return (u16)company;
}

s32 func_8008B858(void* P32 mq, s32* P32 pfs, s32 ch) {  // osPfsInitPak
    std::lock_guard<std::recursive_mutex> lock(gPakMutex);
    if (ch != 0) return PFS_ERR_NOPACK;
    std::memset(pfs, 0, 0x68);
    pfs[0] = 1;  // PFS_INITIALIZED
    pfs[1] = (s32)(uintptr_t)mq;
    pfs[2] = ch;
    PakLoad();
    return 0;
}
s32 func_8008B248(void* P32 mq, u8* P32 pattern) {  // osPfsIsPlug
    *pattern = 1;
    return 0;
}
s32 func_800884E8(void* P32 pfs, s32 company32, u32 game, const u8* P32 name, const u8* P32 ext, s32 size, s32* P32 file) {  // osPfsAllocateFile
    const u16 company = PakCompany(company32);
    std::lock_guard<std::recursive_mutex> lock(gPakMutex);
    if (!PakHere(pfs)) return PFS_ERR_NOPACK;
    if (size <= 0) return PFS_ERR_INVALID;
    int i = PakFind(company, game, name, ext);
    if (i >= 0) {
        *file = i;
        return PFS_ERR_EXIST;
    }
    u32 pages = ((u32)size + kPakPage - 1) / kPakPage;
    if (PakUsedPages() + pages > kPakPages) return PFS_DATA_FULL;
    for (i = 0; i < 16 && gPak[i].used; i++) {}
    if (i == 16) return PFS_DIR_FULL;
    PakFile& p = gPak[i];
    p.used = true;
    p.company = company;
    p.game = game;
    std::memcpy(p.name, name, 16);
    std::memcpy(p.ext, ext, 4);
    p.data.assign(pages * kPakPage, 0);
    *file = i;
    PakSave();
    return 0;
}
s32 func_8008A288(void* P32 pfs, s32 company32, u32 game, const u8* P32 name, const u8* P32 ext) {  // osPfsDeleteFile
    const u16 company = PakCompany(company32);
    std::lock_guard<std::recursive_mutex> lock(gPakMutex);
    if (!PakHere(pfs)) return PFS_ERR_NOPACK;
    int i = PakFind(company, game, name, ext);
    if (i < 0) return PFS_ERR_INVALID;
    gPak[i] = PakFile();
    PakSave();
    return 0;
}
s32 func_8008A994(void* P32 pfs, s32 file, s32 flag, s32 offset, s32 size, u8* P32 buf) {  // osPfsReadWriteFile
    std::lock_guard<std::recursive_mutex> lock(gPakMutex);
    if (!PakHere(pfs)) return PFS_ERR_NOPACK;
    if (file < 0 || file >= 16 || !gPak[file].used || offset < 0 || size < 0 || (offset | size) & 31 ||
        (u32)(offset + size) > gPak[file].data.size())
        return PFS_ERR_INVALID;
    if (flag == 0) {
        std::memcpy(buf, gPak[file].data.data() + offset, size);
    } else {
        std::memcpy(gPak[file].data.data() + offset, buf, size);
        PakSave();
    }
    return 0;
}
s32 func_8008AD98(void* P32 pfs, s32 file, u8* P32 st) {  // osPfsFileState: {u32 size, game; u16 company; char ext[4], name[16]}
    std::lock_guard<std::recursive_mutex> lock(gPakMutex);
    if (!PakHere(pfs)) return PFS_ERR_NOPACK;
    if (file < 0 || file >= 16 || !gPak[file].used) return PFS_ERR_INVALID;
    u32 size = (u32)gPak[file].data.size();
    std::memcpy(st, &size, 4);
    std::memcpy(st + 4, &gPak[file].game, 4);
    std::memcpy(st + 8, &gPak[file].company, 2);
    std::memcpy(st + 10, gPak[file].ext, 4);
    std::memcpy(st + 14, gPak[file].name, 16);
    return 0;
}
s32 func_8008B088(void* P32 pfs, s32 company32, u32 game, const u8* P32 name, const u8* P32 ext, s32* P32 file) {  // osPfsFindFile
    const u16 company = PakCompany(company32);
    std::lock_guard<std::recursive_mutex> lock(gPakMutex);
    if (!PakHere(pfs)) return PFS_ERR_NOPACK;
    int i = PakFind(company, game, name, ext);
    if (i < 0) return PFS_ERR_INVALID;
    *file = i;
    return 0;
}
s32 func_8008B5B8(void* P32 pfs, s32* P32 bytes) {  // osPfsFreeBlocks
    std::lock_guard<std::recursive_mutex> lock(gPakMutex);
    if (!PakHere(pfs)) return PFS_ERR_NOPACK;
    *bytes = (s32)((kPakPages - PakUsedPages()) * kPakPage);
    return 0;
}
s32 func_8008B708(void* P32 pfs, s32* P32 max_files, s32* P32 used) {  // osPfsNumFiles
    std::lock_guard<std::recursive_mutex> lock(gPakMutex);
    if (!PakHere(pfs)) return PFS_ERR_NOPACK;
    *max_files = 16;
    *used = 0;
    for (PakFile& p : gPak) *used += p.used;
    return 0;
}
s32 func_8008CCE8(void) { return PFS_ERR_NOPACK; }  // osMotorInit: no rumble pak (rumble: xg2_rumble_frame)
s32 func_8008CA00(void* P32 pfs) { return 0; }          // osMotorStart
s32 func_8008C898(void* P32 pfs) { return 0; }          // osMotorStop

// ================================================================ rumble
// On the N64 a controller held a Controller Pak or a Rumble Pak, not both. The port keeps the Controller Pak in
// and runs the game's rumble itself, once per frame next to the game's own pak poll (800602A0 -> 80072E00).
// The game asks for rumble per controller in D_801887D0 (800732D8: frames left, pulse period, fade start); on
// a Rumble Pak 80072E00 pulses the motor at random with that chance per frame. Here the chance is the strength
// (a pad motor can run at part power), times the player's setting.
extern u8 D_801887D0[];
extern s32 D_8017C940;  // set while the game holds rumble (80072E00)
extern "C" void xg2_rumble(int player, float amount);
extern "C" void xg2_rumble_frame(s32 stop) {
    s32* st = (s32*)(D_801887D0 + 0x31C);  // pak state per controller (5 = Rumble Pak)
    s32* left = (s32*)(D_801887D0 + 0x35C);
    s32* period = (s32*)(D_801887D0 + 0x36C);
    s32* fade = (s32*)(D_801887D0 + 0x37C);
    for (int ch = 0; ch < 4; ch++) {
        float amount = 0;
        if (st[ch] != 5 && left[ch] > 0 && !stop && D_8017C940 == 0) {
            if (period[ch] > 0) amount = 1.0f / period[ch];
            else if (left[ch] < fade[ch]) amount = 1.0f / (fade[ch] - left[ch]);
            else amount = 1.0f;
            left[ch]--;
        }
        if (xg2_test_mode() != 1) xg2_rumble(ch, amount);  // (not while a replay runs unattended)
    }
    xg2_test_scrub();
}

// ================================================================ audio
// libaudio is functional C in port/src/audio_*.c (the game's calls arrive through audio_glue.c); the audio
// tasks it builds run in audio_rsp.c, and the finished buffers go to libultraship's audio player (main.cpp).
struct ALHeap {
    u8* P32 base;
    u8* P32 cur;
    s32 len;
    s32 count;
};
void func_8007DAD8(ALHeap* P32 hp, u8* P32 base, s32 len) {  // alHeapInit
    hp->base = hp->cur = base;
    hp->len = len;
    hp->count = 0;
}
// alBnkfNew (8007D8CC) is in assets.cpp: it converts the bank files
void xg2_audio_run_task(const void* list, s32 count);  // audio_rsp.c
s32 xg2_audio_buffered(void);                          // main.cpp: stereo frames queued for the device
void xg2_audio_play(const void* buf, u32 len);         // main.cpp
// hardware registers the game reads directly (N64_IO_READ32 in include/common.h)
u32 xg2_io_read32(u32 addr) {
    switch (addr) {
        case 0xA4500004: {  // AI_LEN: bytes of audio not yet played
            // The game sizes each audio frame from this (more when it is low, less when high): report what
            // is queued beyond a small cushion, so the device queue settles at about that cushion.
            const s32 kCushion = 1024;  // stereo frames (~46 ms at 22050 Hz)
            // (test mode: the queue as it would be, counted in retraces: TestTimer)
            s32 extra = (TestOn() ? (s32)(gAiQueued.load() / 1000) : xg2_audio_buffered()) - kCushion;            return extra > 0 ? (u32)extra * 4 : 0;
        }
        default:
            return 0;
    }
}
s32 func_800866E8(u32 freq) { return (s32)freq; }  // osAiSetFrequency
s32 func_80086848(void* P32 buf, u32 len) {             // osAiSetNextBuffer
    if (TestOn()) {
        gAiQueued += (long long)(len / 4) * 1000;
        if (xg2_test_mode() == 2) xg2_audio_play(buf, len);  // (a replay runs faster than real time: not played)
        xg2_test_scrub();
        return 0;
    }
    xg2_audio_play(buf, len);
    return 0;
}

// ================================================================ maths
f32 func_8007B5A8(f32 x) { return N64SinF(x); }  // __sinf
f32 func_80079DB8(f32 x) { return N64CosF(x); }  // __cosf
s16 func_8007B768(s32 angle) {                 // sins (s32, not u16: see PakCompany)
    u16 x = (u16)angle;
    x >>= 4;
    s16 v = (x & 0x400) ? SinTable(0x3FF - (x & 0x3FF)) : SinTable(x & 0x3FF);
    return (x & 0x800) ? (s16)-v : v;
}
s16 func_80079F28(s32 x) { return func_8007B768((u16)(x + 0x4000)); }  // coss

// high frame rate: tag every matrix written here with the code that called (port/src/interp.cpp)
#ifdef _WIN32
void* _ReturnAddress(void);
#pragma intrinsic(_ReturnAddress)
#endif
void xg2_mtx_tag(void* m, void* caller);
void xg2_lookat_tag(void* l, void* caller);
#define XG2_TAG(m) xg2_mtx_tag((m), _ReturnAddress())
void func_8007A758(MtxRow* P32 mf, s32* P32 m) { MtxF2L(mf, m); XG2_TAG(m); }  // guMtxF2L
void func_8007A910(MtxRow* P32 mf, s32* P32 m) { MtxL2F(mf, m); }  // guMtxL2F(mf, m): float out first, as in libultra
void func_8007A8E0(s32* P32 m) {                           // guMtxIdent
    MtxF mf;
    MtxIdentF(mf);
    MtxF2L(mf, m);
    XG2_TAG(m);
}
void func_8007AC98(f32* P32 x, f32* P32 y, f32* P32 z) { Normalize(x, y, z); }  // guNormalize

// (the port's own calls use the inner routines with full pointers: the game-facing func_s take 4-byte ones)
static void MtxXfmF(const MtxRow* mf, f32 x, f32 y, f32 z, f32* ox, f32* oy, f32* oz) {
    *ox = mf[0][0] * x + mf[1][0] * y + mf[2][0] * z + mf[3][0];
    *oy = mf[0][1] * x + mf[1][1] * y + mf[2][1] * z + mf[3][1];
    *oz = mf[0][2] * x + mf[1][2] * y + mf[2][2] * z + mf[3][2];
}
void func_8007A9C8(MtxRow* P32 mf, f32 x, f32 y, f32 z, f32* P32 ox, f32* P32 oy, f32* P32 oz) {  // guMtxXFMF
    MtxXfmF(mf, x, y, z, ox, oy, oz);
}
void func_8007ABD8(s32* P32 m, f32 x, f32 y, f32 z, f32* P32 ox, f32* P32 oy, f32* P32 oz) {  // guMtxXFML
    MtxF mf;
    MtxL2F(mf, m);
    MtxXfmF(mf, x, y, z, ox, oy, oz);
}
void func_8007AC38(s32* P32 a, s32* P32 b, s32* P32 res) {  // guMtxCatL: res = a * b
    MtxF fa, fb, fr;
    MtxL2F(fa, a);
    MtxL2F(fb, b);
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) fr[i][j] = fa[i][0] * fb[0][j] + fa[i][1] * fb[1][j] + fa[i][2] * fb[2][j] + fa[i][3] * fb[3][j];
    MtxF2L(fr, res);
    XG2_TAG(res);
}

void func_8007AE7C(s32* P32 m, f32 l, f32 r, f32 b, f32 t, f32 n, f32 f, f32 scale) {  // guOrtho
    MtxF mf;
    MtxIdentF(mf);
    mf[0][0] = 2 / (r - l);
    mf[1][1] = 2 / (t - b);
    mf[2][2] = -2 / (f - n);
    mf[3][0] = -(r + l) / (r - l);
    mf[3][1] = -(t + b) / (t - b);
    mf[3][2] = -(f + n) / (f - n);
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) mf[i][j] *= scale;
    MtxF2L(mf, m);
    XG2_TAG(m);
}

extern "C++" {  // (this part of the file is extern "C")
namespace Fast {
extern bool gXg2WidePerspective;  // our libultraship patch (interpreter.cpp)
extern float gXg2ScreenAspect;
}
}
// how much wider than 4:3 the game picture is (1 at 4:3); the sky backdrop (800AA3C8) widens by it
f32 xg2_wide_factor(void) {
    if (!Fast::gXg2WidePerspective || Fast::gXg2ScreenAspect <= 4.0f / 3.0f) return 1.0f;
    return Fast::gXg2ScreenAspect / (4.0f / 3.0f);
}
// Graphics > HUD at the screen edges: how far the race HUD's side items move out (8010A2BC), in 320-wide units
extern int xg2_hud_edges_on;  // port/src/main.cpp, from the option
s32 xg2_hud_edge(void) {
    f32 k = xg2_wide_factor();
    return (xg2_hud_edges_on && k > 1.001f) ? (s32)(160.0f * (k - 1.0f)) : 0;
}
// Graphics > Draw distance: the view's draw distance from what the track asks for (800F1D3C).
// 0 = original, 1-5 = 1.5x-5x, 6 = Max: a fixed 200000 units, beyond any track, so nothing pops in.
int CVarGetInteger(const char* name, int defaultValue);  // libultraship's consolevariablebridge.h (C linkage)
s32 xg2_draw_far(s32 dist) {
    switch (CVarGetInteger("gXg2.DrawDistance", 0)) {
        case 1: return (s32)(dist * 1.5f);
        case 2: return dist * 2;
        case 3: return dist * 3;
        case 4: return dist * 4;
        case 5: return dist * 5;
        case 6: return dist > 200000 ? dist : 200000;
        default: return dist;
    }
}
// split-screen HUDs (8010A5CC, 8010A858): their layout box {x0, x1, y0, y1} hangs inside one view
// {x, y, w, h} (320x240 units); widen it on the sides where that view reaches the screen's edge
void xg2_hud_box_to_edges(void* view, s32* box) {
    const s32* v = (const s32*)view;
    s32 e = xg2_hud_edge();
    if (e == 0) return;
    if (v[0] <= 8) box[0] -= e;
    if (v[0] + v[2] >= 312) box[1] += e;
}
void func_8007B118(s32* P32 m, u16* P32 perspNorm, f32 fovy, f32 aspect, f32 n, f32 f, f32 scale) {  // guPerspective
    // widescreen: the game asks for 4:3 (aspect 1.33); widen it to the picture's shape so the game itself draws
    // and keeps what is at the sides (the renderer then leaves 3D unsquashed, see GfxSpVertex)
    if (Fast::gXg2WidePerspective) {
        aspect *= Fast::gXg2ScreenAspect / (4.0f / 3.0f);
    }
    MtxF mf;
    MtxIdentF(mf);
    fovy *= kDegToRad;
    f32 cot = N64CosF(fovy / 2) / N64SinF(fovy / 2);
    mf[0][0] = cot / aspect;
    mf[1][1] = cot;
    mf[2][2] = (n + f) / (n - f);
    mf[2][3] = -1;
    mf[3][2] = (2 * n * f) / (n - f);
    mf[3][3] = 0;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) mf[i][j] *= scale;
    if (perspNorm) {
        if (n + f <= 2.0f) {
            *perspNorm = 65535;
        } else {
            *perspNorm = (u16)(131072.0f / (n + f));
            if (*perspNorm == 0) *perspNorm = 1;
        }
    }
    MtxF2L(mf, m);
    XG2_TAG(m);
}

void func_8007A210(s32* P32 m, f32 xe, f32 ye, f32 ze, f32 xa, f32 ya, f32 za, f32 xu, f32 yu, f32 zu) {  // guLookAt
    MtxF mf;
    LookAtF(mf, xe, ye, ze, xa, ya, za, xu, yu, zu, nullptr, nullptr);
    MtxF2L(mf, m);
    XG2_TAG(m);
}

void func_8007A6D8(s32* P32 m, u8* P32 l, f32 xe, f32 ye, f32 ze, f32 xa, f32 ya, f32 za, f32 xu, f32 yu,
                   f32 zu) {  // guLookAtReflect: matrix plus the two LookAt "lights" (16 bytes each)
    MtxF mf;
    f32 right[3], up[3];
    LookAtF(mf, xe, ye, ze, xa, ya, za, xu, yu, zu, right, up);
    std::memset(l, 0, 32);
    l[16 + 1] = l[16 + 5] = 0x80;  // second light's col/colc green, as libultra sets them
    for (int i = 0; i < 3; i++) {
        l[8 + i] = (u8)(s8)(right[i] * 120.0f);
        l[16 + 8 + i] = (u8)(s8)(up[i] * 120.0f);
    }
    MtxF2L(mf, m);
    XG2_TAG(m);
    xg2_lookat_tag(l, _ReturnAddress());  // high frame rate: the reflection directions are blended too
}

void func_8007B178(MtxRow* P32 mf, f32 a, f32 x, f32 y, f32 z) { RotateF(mf, a, x, y, z); }  // guRotateF
void func_8007B30C(s32* P32 m, f32 a, f32 x, f32 y, f32 z) {                               // guRotate
    MtxF mf;
    RotateF(mf, a, x, y, z);
    MtxF2L(mf, m);
    XG2_TAG(m);
}
void func_8007B4B4(s32* P32 m, f32 r, f32 p, f32 h) {  // guRotateRPY
    MtxF mf;
    RpyF(mf, r, p, h, 1.0f);
    MtxF2L(mf, m);
    XG2_TAG(m);
}
void func_8007B55C(s32* P32 m, f32 x, f32 y, f32 z) {  // guScale
    MtxF mf;
    MtxIdentF(mf);
    mf[0][0] = x;
    mf[1][1] = y;
    mf[2][2] = z;
    MtxF2L(mf, m);
    XG2_TAG(m);
}
void func_8007B820(s32* P32 m, f32 x, f32 y, f32 z) {  // guTranslate
    MtxF mf;
    MtxIdentF(mf);
    mf[3][0] = x;
    mf[3][1] = y;
    mf[3][2] = z;
    MtxF2L(mf, m);
    XG2_TAG(m);
}
static void PositionF(MtxRow* mf, f32 r, f32 p, f32 h, f32 s, f32 x, f32 y, f32 z) {
    RpyF(mf, r, p, h, s);
    mf[3][0] = x;
    mf[3][1] = y;
    mf[3][2] = z;
}
void func_8007B878(MtxRow* P32 mf, f32 r, f32 p, f32 h, f32 s, f32 x, f32 y, f32 z) {  // guPositionF
    PositionF(mf, r, p, h, s, x, y, z);
}
void func_8007BA28(s32* P32 m, f32 r, f32 p, f32 h, f32 s, f32 x, f32 y, f32 z) {  // guPosition
    MtxF mf;
    PositionF(mf, r, p, h, s, x, y, z);
    MtxF2L(mf, m);
    XG2_TAG(m);
}

// ================================================================ start the game
// Run the game's boot function (it starts the main thread, then becomes the idle thread) on its own thread.
void func_8004E0F8(void);
void xg2_start_game(void) {
    xg2_assets_init();
    auto* boot = new Thread();
    boot->entry = [](void*) { func_8004E0F8(); };
    boot->pri = 0x7F;  // boot runs before anything else, as on the N64
    std::unique_lock<std::mutex> lk(gM);
    gThreads[boot] = boot;
    MakeReady(boot);
    boot->hostStarted = true;
    StartHost(boot);
    if (gRunning == nullptr) Dispatch();
}

} // extern "C"
// ================================================================ the options menu's Saves tab (port/src/menu.cpp)
#include "menu.h"

namespace {
// a pak file name in the N64's pak character set
std::string PakName(const u8* name, const u8* ext) {
    auto ch = [](u8 c) -> char {
        if (c == 0x0F) return ' ';
        if (c >= 0x10 && c <= 0x19) return (char)('0' + c - 0x10);
        if (c >= 0x1A && c <= 0x33) return (char)('A' + c - 0x1A);
        static const char kPunct[] = "!\"#'*+,-./:=?@";
        if (c >= 0x34 && c <= 0x41) return kPunct[c - 0x34];
        return '?';
    };
    std::string s;
    for (int i = 0; i < 16 && name[i]; i++) s += ch(name[i]);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    if (ext[0]) {
        s += '.';
        for (int i = 0; i < 4 && ext[i]; i++) s += ch(ext[i]);
    }
    return s.empty() ? "(no name)" : s;
}
}  // namespace

std::vector<Xg2PakEntry> Xg2PakList(int* freePages) {
    std::lock_guard<std::recursive_mutex> lock(gPakMutex);
    PakLoad();
    std::vector<Xg2PakEntry> out;
    for (int i = 0; i < 16; i++)
        if (gPak[i].used) out.push_back({ i, PakName(gPak[i].name, gPak[i].ext), (int)(gPak[i].data.size() / kPakPage) });
    if (freePages) *freePages = (int)(kPakPages - PakUsedPages());
    return out;
}

bool Xg2PakDelete(int slot) {
    std::lock_guard<std::recursive_mutex> lock(gPakMutex);
    PakLoad();
    if (slot < 0 || slot >= 16 || !gPak[slot].used) return false;
    PakBackup();
    gPak[slot] = PakFile();
    PakSave();
    return true;
}

bool Xg2PakExport(const std::string& path, std::string* err) {
    std::lock_guard<std::recursive_mutex> lock(gPakMutex);
    PakLoad();
    if (!WriteAll(path, PakImage(gPak))) {
        if (err) *err = "could not write " + path;
        return false;
    }
    return true;
}

bool Xg2PakImport(const std::string& path, std::string* err) {
    std::vector<u8> img;
    if (!ReadAll(path, &img)) {
        if (err) *err = "could not read " + path;
        return false;
    }
    PakFile files[16];
    if (!PakParse(img, files, err)) return false;
    u32 pages = 0;
    for (PakFile& f : files) pages += (u32)f.data.size() / kPakPage;
    if (pages > kPakPages) {
        if (err) *err = "not a Controller Pak file (more data than a pak holds)";
        return false;
    }
    std::lock_guard<std::recursive_mutex> lock(gPakMutex);
    PakLoad();
    PakBackup();
    for (int i = 0; i < 16; i++) gPak[i] = files[i];
    PakSave();
    std::fprintf(stderr, "[xg2] imported a Controller Pak from %s\n", path.c_str());
    return true;
}

const char* Xg2PakPath() {
    return kPakPath;
}

// The game writes its volumes to the pak only when it next saves, so a change in our menu was lost if the program
// closed first (12-14). Here they go into the game's save at once: func_800DD418 writes "XG" "01", a word, the
// 13 x 6 records (27 bytes each), then music, sound effects and speech as big-endian words (bytes 2114, 2118,
// 2122); then the save's checksum again (PakMigrateGame). Only a save that checks out as whole is changed (not
// one the game is writing piece by piece just now); with no save yet, the game's first save carries them.
bool Xg2PakSaveVolumes(int sfx, int music, int speech) {
    std::lock_guard<std::recursive_mutex> lock(gPakMutex);
    PakLoad();
    for (PakFile& f : gPak) {
        if (!f.used || f.company != D_80093EC0 || f.game != (u32)D_80093EC4) continue;
        // XG01 occupies 36 whole pak pages including the checksum. Don't call the game's save writer
        // to measure it here: it passes pointers to locals through P32, outside the arena on the UI stack.
        const u32 size = (u32)f.data.size();
        u8* d = f.data.data();
        if (size < 36 * kPakPage || std::memcmp(d, "XG01", 4) != 0) continue;
        u32 c = SaveSum(d, size - 4);
        if (d[size - 4] != (u8)(c >> 24) || d[size - 3] != (u8)(c >> 16) || d[size - 2] != (u8)(c >> 8) ||
            d[size - 1] != (u8)c)
            continue;
        const u32 v[3] = { (u32)music, (u32)sfx, (u32)speech };
        for (int i = 0; i < 3; i++)
            for (int b = 0; b < 4; b++) d[2114 + 4 * i + b] = (u8)(v[i] >> (24 - 8 * b));
        c = SaveSum(d, size - 4);
        d[size - 4] = c >> 24, d[size - 3] = c >> 16, d[size - 2] = c >> 8, d[size - 1] = (u8)c;
        PakSave();
        return true;
    }
    return false;
}
