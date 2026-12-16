// port/src/lowmem.cpp: the port's address-space plan. The game keeps addresses as 32-bit values (docs/PORT_64BIT.md),
// so every byte it can point at must lie below 4 GB; and the replay tests need the memory the game points into at
// the same address on every run. So the ranges are claimed here, before anything else in the program runs (library
// initialisation, ahead of the port's own and libultraship's), at fixed addresses:
//   0x80000000  N64 RAM's own range, kept empty: a stray write through a raw N64 address crashes at once
//               (port/src/crash.cpp names it) instead of corrupting something placed there
//   0x90000000  (the program itself: port/CMakeLists.txt)
//   0xA0000000  the game threads' stacks (RunOnFixedStack, ultra.cpp)
//   0xB0000000  the big per-frame buffers (display lists, matrices: xg2_big_buffer, testmode.cpp)
// All above 2 GB: Windows places the system's DLLs at random addresses below that, a new draw at every boot (a
// range at 0x60000000 once found dbghelp.dll inside it), and nothing of its own between 2 and 4 GB. Linux places
// its libraries far above 4 GB (the program itself is linked at a fixed address, not position-independent).
// Only reserved here (no memory used); a user commits its part. If a range is taken anyway, xg2_low_reserve finds
// another free one below 4 GB: the game still runs right, only replay tests may then differ (the log says so).
#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/mman.h>
#else
#include <sys/mman.h>
#include <fstream>
#include <string>
#endif
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "p32.h"

extern "C" uintptr_t g_xg2_ptr_base = 0;

#ifdef __APPLE__
namespace {
const struct mach_header_64* MachExecuteHeader() {
    Dl_info info = {};
    if (dladdr((const void*)&MachExecuteHeader, &info) && info.dli_fbase) {
        return (const struct mach_header_64*)info.dli_fbase;
    }
    for (uint32_t i = 0, c = _dyld_image_count(); i < c; i++) {
        const auto* h = (const struct mach_header_64*)_dyld_get_image_header(i);
        if (h && h->filetype == MH_EXECUTE) return h;
    }
    return nullptr;
}
}  // namespace

extern "C" void xg2_image_range(uint32_t* outLo, uint32_t* outSpan) {
    const struct mach_header_64* mh = MachExecuteHeader();
    *outLo = mh ? xg2_p32_encode(mh) : 0x90000000u;
    uint32_t span = 0;
    if (mh && mh->magic == MH_MAGIC_64) {
        uint64_t textVm = 0, maxEnd = 0;
        bool haveText = false;
        const uint8_t* cmd = (const uint8_t*)(mh + 1);
        for (uint32_t i = 0; i < mh->ncmds; i++) {
            const auto* lc = (const struct load_command*)cmd;
            if (lc->cmd == LC_SEGMENT_64) {
                const auto* seg = (const struct segment_command_64*)cmd;
                if (std::strncmp(seg->segname, "__TEXT", 16) == 0) {
                    textVm = seg->vmaddr;
                    haveText = true;
                }
                if (std::strncmp(seg->segname, "__PAGEZERO", 16) != 0 &&
                    std::strncmp(seg->segname, "__LINKEDIT", 16) != 0 &&
                    std::strncmp(seg->segname, "__XG2ARENA", 16) != 0 && seg->vmsize > 0) {
                    const uint64_t end = seg->vmaddr + seg->vmsize;
                    if (end > maxEnd) maxEnd = end;
                }
            }
            cmd += lc->cmdsize;
        }
        if (haveText && maxEnd > textVm) span = (uint32_t)(maxEnd - textVm);
    }
    *outSpan = span ? span : (32u << 20);
}
#endif

// Called by both ReserveAll() and @xg2_ptr32_global_init constructors (port/clang/xg2_ptr32.cpp) so g_xg2_ptr_base is
// ready regardless of Mach-O static initialiser order.
extern "C" void xg2_init_ptr_base(void) {
#if defined(__APPLE__) && defined(__aarch64__)
    if (g_xg2_ptr_base != 0) return;
    const auto* mh = MachExecuteHeader();
    if (!mh) {
        std::fprintf(stderr, "[xg2] failed to locate Mach-O image header\n");
        std::abort();
    }
    g_xg2_ptr_base = (uintptr_t)mh - (uintptr_t)0x90000000ULL;
#endif
}

#ifdef _WIN32
#pragma warning(disable : 4073)  // "initializers put in library initialization area": that is the point
#pragma init_seg(lib)
#endif

namespace {

struct Region {
    uintptr_t at;
    size_t size;
    const char* what;
    bool needed;  // used by the game: if the planned address is taken, another range below 4 GB will do
    void* got;
};
Region sRegions[] = {
    {0xB0000000u, 18u << 20, "frame buffers", true, nullptr},
    {0x80000000u, 8u << 20, "N64 RAM range (kept empty)", false, nullptr},
    {0xA0000000u, 16u * 0x110000u, "game thread stacks", true, nullptr},
};

// reserve size bytes at exactly `at` (no access yet), or nothing
void* ReserveAt(uintptr_t at, size_t size) {
#ifdef _WIN32
    return VirtualAlloc((void*)at, size, MEM_RESERVE, PAGE_NOACCESS);
#elif defined(__APPLE__)
    // __XG2ARENA (port/src/stack64.S, -Wl,-segprot,__XG2ARENA,---,rw) is reserved by the kernel at execve() with
    // initprot = VM_PROT_NONE and maxprot = VM_PROT_READ | VM_PROT_WRITE, ahead of libSystem's malloc initialiser.
    extern char g_xg2_arena_lo[] __asm("section$start$__XG2ARENA$__reserve");
    extern char g_xg2_arena_hi[] __asm("section$end$__XG2ARENA$__reserve");
    const uintptr_t lo = (uintptr_t)g_xg2_arena_lo, hi = (uintptr_t)g_xg2_arena_hi;
    if (at >= lo && at + size <= hi && at + size >= at) return (void*)at;
    // VM_FLAGS_FIXED without VM_FLAGS_OVERWRITE fails cleanly if anything already occupies the range, and
    // max_protection = VM_PROT_ALL lets mprotect commit pages later.
    mach_vm_address_t addr = (mach_vm_address_t)at;
    kern_return_t kr = mach_vm_map(mach_task_self(), &addr, (mach_vm_size_t)size, 0, VM_FLAGS_FIXED,
                                   MEMORY_OBJECT_NULL, 0, FALSE, VM_PROT_NONE, VM_PROT_ALL, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS || (uintptr_t)addr != at) return nullptr;
    return (void*)(uintptr_t)addr;
#else
    void* p = mmap((void*)at, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) return nullptr;
    if ((uintptr_t)p != at) {  // (a kernel older than 4.17 takes the address as a hint only)
        munmap(p, size);
        return nullptr;
    }
    return p;
#endif
}

void* ReserveBelow4G(size_t size) {  // the lowest free range of that size in the 32-bit addressable window
#ifdef __aarch64__
    const uintptr_t lo = g_xg2_ptr_base + (uintptr_t)0x94000000ULL;
    const uintptr_t hi = g_xg2_ptr_base + (uintptr_t)0xFFE00000ULL;
    for (uintptr_t a = lo; a + size <= hi && a + size > a; a += 0x1000000ULL) {
        if (void* p = ReserveAt(a, size)) return p;
    }
    return nullptr;
#else
    for (uintptr_t a = 0x10000000u; a + size <= 0x100000000ull; a += 0x1000000u) {
        if (void* p = ReserveAt(a, size)) return p;
    }
    return nullptr;
#endif
}

// what start-up found (logging starts later: crash.cpp's system report prints it)
char sNote[1024];

void Note(const char* fmt, ...) {
    size_t n = std::strlen(sNote);
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(sNote + n, sizeof sNote - n, fmt, ap);
    va_end(ap);
}

// what holds the range at target, for the note
#ifdef _WIN32
void Blocker(uintptr_t target, size_t rsize, char* out, size_t n) {
    MEMORY_BASIC_INFORMATION mi = {};
    VirtualQuery((void*)target, &mi, sizeof mi);
    if (mi.State == MEM_FREE && mi.RegionSize < rsize) VirtualQuery((const char*)target + mi.RegionSize, &mi, sizeof mi);
    char owner[MAX_PATH] = "?";
    if (mi.Type == MEM_IMAGE) GetModuleFileNameA((HMODULE)mi.AllocationBase, owner, sizeof owner);
    std::snprintf(out, n, "base %p, %s, %s", mi.AllocationBase,
                  mi.Type == MEM_IMAGE ? "a module" : mi.Type == MEM_MAPPED ? "a mapping" : "memory", owner);
}
#elif defined(__APPLE__)
void Blocker(uintptr_t target, size_t size, char* out, size_t n) {
    std::snprintf(out, n, "?");
    if (target < 0x100000000ULL) {
        std::snprintf(out, n, "__PAGEZERO");
        return;
    }
    mach_vm_address_t raddr = (mach_vm_address_t)target;
    mach_vm_size_t rsize = 0;
    vm_region_basic_info_data_64_t binfo = {};
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj = MACH_PORT_NULL;
    kern_return_t kr = mach_vm_region(mach_task_self(), &raddr, &rsize, VM_REGION_BASIC_INFO_64,
                                      (vm_region_info_t)&binfo, &count, &obj);
    if (kr == KERN_SUCCESS && (uintptr_t)raddr < target + size && (uintptr_t)raddr + (size_t)rsize > target) {
        Dl_info dli = {};
        const char* owner = (dladdr((const void*)(uintptr_t)raddr, &dli) && dli.dli_fname) ? dli.dli_fname : "vm_region";
        std::snprintf(out, n, "0x%llx-0x%llx %s", (unsigned long long)raddr, (unsigned long long)(raddr + rsize), owner);
    }
}
#else
void Blocker(uintptr_t target, size_t size, char* out, size_t n) {
    std::snprintf(out, n, "?");  // the first mapping inside the range (/proc/self/maps: "lo-hi perms offset dev inode path")
    std::ifstream maps("/proc/self/maps");
    for (std::string line; std::getline(maps, line);) {
        unsigned long long lo = 0, hi = 0;
        if (std::sscanf(line.c_str(), "%llx-%llx", &lo, &hi) == 2 && lo < target + size && hi > target) {
            std::snprintf(out, n, "%s", line.c_str());
            break;
        }
    }
}
#endif

// all at start-up, before any thread: afterwards the table is only read
void ReserveAll() {
    static bool sDone = false;
    if (sDone) return;
    sDone = true;
    xg2_init_ptr_base();
    for (Region& r : sRegions) r.got = ReserveAt(g_xg2_ptr_base + r.at, r.size);
    for (Region& r : sRegions) {
        if (r.got) continue;
        const uintptr_t planned = g_xg2_ptr_base + r.at;
#if defined(__APPLE__) && defined(__aarch64__)
        // Planned 0x80000000 (imgBase - 256 MB) normally falls inside __PAGEZERO, which already traps stray accesses.
        if (!r.needed && planned + r.size <= 0x100000000ULL) continue;
#endif
        char blocker[400];
        Blocker(planned, r.size, blocker, sizeof blocker);
        if (r.needed) r.got = ReserveBelow4G(r.size);
        Note("[xg2] %s: %p was taken (%s), %s %p; replay tests may differ\n", r.what, (void*)planned, blocker,
             r.needed ? "using" : "not held:", r.got);
        if (r.needed && !r.got) {
            std::fprintf(stderr, "[xg2] no memory left in 32-bit arena for the %s\n", r.what);
            std::abort();
        }
    }
}

#ifdef _WIN32
const bool sReserved = [] {
    ReserveAll();
    return true;
}();
#else
// (priority 101: before every other initialiser in the program, the libraries' included)
__attribute__((constructor(101))) void ReserveEarly() {
    ReserveAll();
}
#endif

}  // namespace

// start-up's note (empty when every range was where planned), for the log
extern "C" const char* xg2_low_note(void) {
    return sNote;
}

// region `which` (0 frame buffers, 2 stacks): its reserved base, at the planned address if that was free, else
// another range below 4 GB (reported at start-up). Never null: without memory below 4 GB the game can't run.
extern "C" void* xg2_low_reserve(int which) {
    return sRegions[which].got;
}

#ifdef __aarch64__
extern "C" void* xg2_low_reserve_extra(size_t size) {
    return ReserveBelow4G(size);
}
#endif
