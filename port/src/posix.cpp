// port/src/posix.cpp (Linux and macOS builds): what the Windows build gets from Windows itself.
//   - pausing a game thread where it is and reading where it stopped (ultra.cpp's preemption and test timer;
//     Windows: SuspendThread / GetThreadContext; macOS: Mach thread_suspend / thread_get_state; Linux: signals)
//   - the crash report (signal handlers, in place of crash.cpp's exception filter), the log file, the system report
//   - the command line's --rom and the launcher's data folder (launcher.cpp), starting a fresh copy of the game
#include "posix.h"

#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <unistd.h>
#ifdef __APPLE__
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/sysctl.h>
#include <sys/ucontext.h>
#else
#include <semaphore.h>
#include <sys/sysinfo.h>
#include <ucontext.h>
#endif

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "p32.h"
#include "version.h"

extern "C" const char* xg2_low_note(void);  // port/src/lowmem.cpp

// ---------------------------------------------------------------- pausing a thread
#ifdef __APPLE__
// macOS has no unnamed POSIX semaphores (sem_init fails with ENOSYS), and Mach gives kernel thread suspension and
// register reads directly (as SuspendThread / GetThreadContext do on Windows), without running a signal handler on
// the game thread.
namespace {
struct Host {
    pthread_t th = nullptr;
    mach_port_t mach_th = MACH_PORT_NULL;
    std::atomic<uintptr_t> ip{ 0 };
};
thread_local Host* tHost = nullptr;
}  // namespace

void* xg2_host_self(void) {
    if (!tHost) {
        tHost = new Host;
        tHost->th = pthread_self();
        tHost->mach_th = pthread_mach_thread_np(tHost->th);
    }
    return tHost;
}

bool xg2_host_suspend(void* host) {
    Host* h = (Host*)host;
    if (!h || h == tHost || h->mach_th == MACH_PORT_NULL) return false;
    if (thread_suspend(h->mach_th) != KERN_SUCCESS) return false;
    arm_thread_state64_t state = {};
    mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
    if (thread_get_state(h->mach_th, ARM_THREAD_STATE64, (thread_state_t)&state, &count) == KERN_SUCCESS) {
        h->ip.store((uintptr_t)__darwin_arm_thread_state64_get_pc(state), std::memory_order_relaxed);
    } else {
        h->ip.store(0, std::memory_order_relaxed);
    }
    return true;
}

uintptr_t xg2_host_ip(void* host) {
    return host ? ((Host*)host)->ip.load(std::memory_order_relaxed) : 0;
}

void xg2_host_resume(void* host) {
    Host* h = (Host*)host;
    if (!h || h->mach_th == MACH_PORT_NULL) return;
    if (thread_resume(h->mach_th) != KERN_SUCCESS) std::abort();
}

bool xg2_readable(const void* p, size_t n) {
    if (!p) return false;
    if (n == 0) n = 1;
    char buf[64];
    if (n > sizeof buf) n = sizeof buf;
    mach_vm_size_t out = 0;
    return mach_vm_read_overwrite(mach_task_self(), (mach_vm_address_t)p, (mach_vm_size_t)n, (mach_vm_address_t)buf,
                                  &out) == KERN_SUCCESS &&
           out == (mach_vm_size_t)n;
}
#else
// A request (SIGUSR1) makes the thread note where it was and wait inside the signal handler until told to go on
// (SIGUSR2). SIGUSR2 is blocked while the handler runs and let through only by sigsuspend, so a "go on" sent before
// the thread reaches sigsuspend stays pending instead of being lost. A thread paused in game code holds no locks
// (ultra.cpp pauses one for longer only there); anywhere else it is let go at once.
namespace {
struct Host {
    pthread_t th;
    sem_t stopped;                   // posted by the handler once the thread is held
    std::atomic<bool> go{ false };   // set before SIGUSR2: carry on
    std::atomic<uintptr_t> ip{ 0 };  // where it was when it stopped
};
thread_local Host* tHost = nullptr;

void OnStop(int, siginfo_t*, void* uc) {
    Host* h = tHost;
    if (!h) return;
    const int saved = errno;
    h->ip = (uintptr_t)((ucontext_t*)uc)->uc_mcontext.gregs[REG_RIP];
    sem_post(&h->stopped);
    sigset_t wait;
    pthread_sigmask(SIG_SETMASK, nullptr, &wait);
    sigdelset(&wait, SIGUSR2);
    while (!h->go.exchange(false)) sigsuspend(&wait);
    errno = saved;
}
void OnGo(int) {}

void InstallPauseSignals() {
    static std::atomic<bool> done{ false };
    if (done.exchange(true)) return;
    struct sigaction sa = {};
    sa.sa_sigaction = OnStop;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaddset(&sa.sa_mask, SIGUSR2);
    sigaction(SIGUSR1, &sa, nullptr);
    struct sigaction go = {};
    go.sa_handler = OnGo;
    go.sa_flags = SA_RESTART;
    sigemptyset(&go.sa_mask);
    sigaction(SIGUSR2, &go, nullptr);
}
}  // namespace

void* xg2_host_self(void) {
    InstallPauseSignals();
    if (!tHost) {
        tHost = new Host;
        tHost->th = pthread_self();
        sem_init(&tHost->stopped, 0, 0);
    }
    return tHost;
}

bool xg2_host_suspend(void* host) {
    Host* h = (Host*)host;
    if (!h || h == tHost) return false;
    // The last "go on" must have been taken first. Clearing it here (as before 12-12) could wipe one the thread had
    // not yet woken up to take, when the next pause came within a tick (a busy Deck while a race loads): the
    // thread then waited in the handler for a "go on" already spent, and this new request waited for it to stop:
    // both forever, with gM held (the whole game frozen) and, as it was paused mid-print, the log's lock too
    // (not even the freeze report could write).
    while (h->go.load()) sched_yield();
    if (pthread_kill(h->th, SIGUSR1) != 0) return false;
    while (sem_wait(&h->stopped) != 0 && errno == EINTR) {
    }
    return true;
}

uintptr_t xg2_host_ip(void* host) {
    return host ? ((Host*)host)->ip.load() : 0;
}

void xg2_host_resume(void* host) {
    Host* h = (Host*)host;
    if (!h) return;
    h->go = true;
    pthread_kill(h->th, SIGUSR2);
}

// whether n bytes at p can be read: the kernel copies them for us, and refuses (EFAULT) where we may not read
bool xg2_readable(const void* p, size_t n) {
    char buf[64];
    if (n > sizeof buf) n = sizeof buf;
    struct iovec local = { buf, n }, remote = { const_cast<void*>(p), n };
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)n;
}
#endif

// ---------------------------------------------------------------- crash report
// game globals worth seeing in a crash report (as crash.cpp's): the memory allocator, the text, the task list
extern "C" int D_80090CF8, D_80090D00, D_80090D04, D_80090D08, D_80090D0C, D_80192880;
extern "C" unsigned short D_80092B78;  // handle of the loaded text
extern "C" unsigned int D_80092B74;    // language code
extern "C" unsigned int D_80092CB8;    // task count
extern "C" struct { void* P32 desc; unsigned flags; int count; } D_80182348[];  // task list (func_800625C0)
extern "C" unsigned int xg2_pc_to_n64(const void* p);
extern "C" void* g_xg2_last_cmd;  // libultraship interpreter (port/patches/libultraship.patch)
extern "C" void xg2_print_gfx_stack(void);

namespace {
const char* SignalName(int sig) {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV (bad memory access)";
        case SIGBUS: return "SIGBUS (bad memory access)";
        case SIGILL: return "SIGILL (illegal instruction)";
        case SIGFPE: return "SIGFPE (arithmetic error)";
        case SIGABRT: return "SIGABRT (abort)";
        case SIGTRAP: return "SIGTRAP (break)";
        default: return "signal";
    }
}

void PrintFrames(void* const* frames, int n) {
    for (int i = 0; i < n; i++) std::fprintf(stderr, "  #%02d %s (%p)\n", i, xg2_symbol(frames[i]), frames[i]);
}

void OnCrash(int sig, siginfo_t* si, void* uc) {
    static std::atomic<int> once{ 0 };
    if (once++) _exit(3);  // a crash inside the report, or on a second thread
#ifdef __APPLE__
    const uintptr_t ip = uc ? (uintptr_t)__darwin_arm_thread_state64_get_pc(((ucontext_t*)uc)->uc_mcontext->__ss) : 0;
#else
    const uintptr_t ip = (uintptr_t)((ucontext_t*)uc)->uc_mcontext.gregs[REG_RIP];
#endif
    std::fprintf(stderr, "[xg2] heap: next %08X  pool %08X size %08X  pool2 %08X size %08X  last header %08X\n",
                 D_80090CF8, D_80090D00, D_80090D04, D_80090D08, D_80090D0C, D_80192880);
    std::fprintf(stderr, "[xg2] text handle %u language %08X\n", D_80092B78, D_80092B74);
    if (g_xg2_last_cmd) {  // display-list command being drawn, with the 16 before it, and the calls leading there
        const unsigned* c = (const unsigned*)g_xg2_last_cmd;
        std::fprintf(stderr, "[xg2] last gfx command at %p (N64 %08X):\n", (void*)c, xg2_pc_to_n64(c));
        for (int i = -16; i <= 0; i++) std::fprintf(stderr, "    %08X %08X\n", c[i * 2], c[i * 2 + 1]);
        xg2_print_gfx_stack();
    }
    for (unsigned i = 0; i < D_80092CB8 && i < 32; i++) {
        void* P32* d = (void* P32*)D_80182348[i].desc;
        std::fprintf(stderr, "[xg2] task %u: desc N64 %08X flags %X  callbacks %p %p %p %p\n", i, xg2_pc_to_n64(d),
                     D_80182348[i].flags, d ? (void*)d[0] : nullptr, d ? (void*)d[1] : nullptr,
                     d ? (void*)d[2] : nullptr, d ? (void*)d[3] : nullptr);
    }
    std::fprintf(stderr, "\n[xg2] CRASH: %s at %p (%s)\n", SignalName(sig), (void*)ip, xg2_symbol((void*)ip));
    if (sig == SIGSEGV || sig == SIGBUS) std::fprintf(stderr, "[xg2] address %p\n", si->si_addr);
    void* frames[48];
    PrintFrames(frames, backtrace(frames, 48));
    std::fflush(stderr);
    _exit(3);
}

void OnTerminate() {
    const char* what = "std::terminate (an uncaught C++ exception)";
    char buf[512];
    if (auto e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::exception& ex) {
            std::snprintf(buf, sizeof buf, "uncaught C++ exception: %s", ex.what());
            what = buf;
        } catch (...) {
        }
    }
    std::fprintf(stderr, "\n[xg2] CRASH: %s\n", what);
    void* frames[48];
    PrintFrames(frames, backtrace(frames, 48));
    std::fflush(stderr);
    std::_Exit(3);
}
}  // namespace

void xg2_crash_stack_for_thread(void) {
    const size_t size = 256 * 1024;
    stack_t ss = {};
    ss.ss_sp = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ss.ss_sp == MAP_FAILED) return;
    ss.ss_size = size;
    sigaltstack(&ss, nullptr);
}

// the freeze report's window-thread stack is Windows-only (ultra.cpp's PrintStack): nothing to note here
extern "C" void xg2_note_main_thread(void) {
}

extern "C" void xg2_install_crash_handler(void) {
    void* warm[2];
    backtrace(warm, 2);  // (its first call loads libgcc: not something to do inside a crash)
    struct sigaction sa = {};
    sa.sa_sigaction = OnCrash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int sig : { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP }) sigaction(sig, &sa, nullptr);
    std::set_terminate(OnTerminate);
    xg2_crash_stack_for_thread();
}

// name of the function containing a code address (diagnostics), or "?". The program exports its symbols
// (-rdynamic, port/CMakeLists.txt), so dladdr can name them.
extern "C" const char* xg2_symbol(void* addr) {
    static thread_local char buf[256];
    Dl_info info = {};
    if (addr && dladdr(addr, &info) && info.dli_sname) {
        std::snprintf(buf, sizeof buf, "%s+0x%lx", info.dli_sname,
                      (unsigned long)((uintptr_t)addr - (uintptr_t)info.dli_saddr));
        return buf;
    }
    if (addr && info.dli_fname) {
        const char* f = std::strrchr(info.dli_fname, '/');
        std::snprintf(buf, sizeof buf, "%s+0x%lx", f ? f + 1 : info.dli_fname,
                      (unsigned long)((uintptr_t)addr - (uintptr_t)info.dli_fbase));
        return buf;
    }
    return "?";
}

// ---------------------------------------------------------------- log and system report
// As on Windows: everything the port prints goes to logs/xg2.log (the run before kept as logs/xg2-previous.log),
// unless stderr already goes to a file or a pipe (development, the test scripts).
extern "C" void xg2_open_log(const char* logDir) {
    struct stat st = {};
    if (fstat(STDERR_FILENO, &st) == 0 && (S_ISREG(st.st_mode) || S_ISFIFO(st.st_mode))) return;
    const std::string dir = logDir;
    mkdir(dir.c_str(), 0755);
    const std::string log = dir + "/xg2.log", prev = dir + "/xg2-previous.log";
    std::rename(log.c_str(), prev.c_str());
    const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;
    if (dup2(fd, STDERR_FILENO) >= 0) setvbuf(stderr, nullptr, _IONBF, 0);  // unbuffered: a crash loses nothing
    close(fd);
}

// The system, for bug reports: port version, distribution and kernel, CPU, memory (the graphics driver is in
// libultraship's log)
extern "C" void xg2_log_system_info(void) {
    std::fprintf(stderr, "[xg2] " XG2_NAME " %s (built %s)\n", XG2_VERSION, __DATE__);
#ifdef __APPLE__
    struct utsname u = {};
    uname(&u);
    char ver[64] = "?";
    size_t len = sizeof ver - 1;
    sysctlbyname("kern.osproductversion", ver, &len, nullptr, 0);
    std::fprintf(stderr, "[xg2] macOS %s, Darwin %s (%s)\n", ver, u.release, u.machine);
    char cpu[128] = "Apple Silicon";
    len = sizeof cpu - 1;
    sysctlbyname("machdep.cpu.brand_string", cpu, &len, nullptr, 0);
    uint64_t mem = 0;
    len = sizeof mem;
    sysctlbyname("hw.memsize", &mem, &len, nullptr, 0);
    std::fprintf(stderr, "[xg2] CPU %s, %ld threads; %llu MB RAM\n", cpu, sysconf(_SC_NPROCESSORS_ONLN),
                 (unsigned long long)(mem >> 20));
#else
    std::string os = "Linux";
    std::ifstream rel("/etc/os-release");
    for (std::string line; std::getline(rel, line);) {
        if (line.rfind("PRETTY_NAME=", 0) == 0) {
            os = line.substr(12);
            if (os.size() >= 2 && os.front() == '"') os = os.substr(1, os.size() - 2);
        }
    }
    struct utsname u = {};
    uname(&u);
    std::fprintf(stderr, "[xg2] %s, kernel %s\n", os.c_str(), u.release);
    std::string cpu = "?";
    std::ifstream ci("/proc/cpuinfo");
    for (std::string line; std::getline(ci, line);) {
        if (line.rfind("model name", 0) == 0) {
            const size_t c = line.find(':');
            if (c != std::string::npos && c + 2 <= line.size()) cpu = line.substr(c + 2);
            break;
        }
    }
    struct sysinfo si = {};
    sysinfo(&si);
    std::fprintf(stderr, "[xg2] CPU %s, %ld threads; %llu MB RAM\n", cpu.c_str(), sysconf(_SC_NPROCESSORS_ONLN),
                 ((unsigned long long)si.totalram * si.mem_unit) >> 20);
    if (std::getenv("SteamDeck")) std::fprintf(stderr, "[xg2] Steam Deck (game mode)\n");
#endif
    std::fputs(xg2_low_note(), stderr);  // the address ranges start-up couldn't have where planned (lowmem.cpp)
}

// ---------------------------------------------------------------- command line, launcher, restart
namespace {
std::vector<std::string> Args() {  // this process's command line
    std::vector<std::string> out;
#ifdef __APPLE__
    const int* argc = _NSGetArgc();
    char*** argv = _NSGetArgv();
    if (argc && argv && *argv) {
        for (int i = 0; i < *argc; i++) {
            if ((*argv)[i]) out.emplace_back((*argv)[i]);
        }
    }
#else
    std::ifstream f("/proc/self/cmdline", std::ios::binary);
    const std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    for (size_t at = 0; at < all.size();) {
        const size_t end = all.find('\0', at);
        out.push_back(all.substr(at, end == std::string::npos ? std::string::npos : end - at));
        if (end == std::string::npos) break;
        at = end + 1;
    }
#endif
    return out;
}
}  // namespace

// --rom PATH or --rom=PATH on the command line
std::string Xg2CommandLineRom() {
    const auto a = Args();
    std::string rom;
    for (size_t i = 1; i < a.size(); i++) {
        if (a[i] == "--rom" && i + 1 < a.size()) rom = a[++i];
        else if (a[i].rfind("--rom=", 0) == 0) rom = a[i].substr(6);
    }
    return rom;
}

// RECOMPLAUNCHER_DATA, or "" when not started by the launcher
std::string Xg2LauncherDataDir() {
    const char* d = std::getenv("RECOMPLAUNCHER_DATA");
    return d ? d : "";
}

// start a fresh copy of the game (same program, folder and command line); the caller then closes this one
extern "C" int xg2_start_new_instance(void) {
    const auto a = Args();
    if (a.empty()) return 0;
#ifdef __APPLE__
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buf(size + 1, '\0');
    if (size == 0 || _NSGetExecutablePath(buf.data(), &size) != 0) return 0;
    char resolved[4096] = {};
    const char* exe = realpath(buf.data(), resolved) ? resolved : buf.data();
#else
    const char* exe = "/proc/self/exe";
#endif
    std::vector<char*> argv;  // (made before fork: the child may only exec)
    for (const auto& s : a) argv.push_back(const_cast<char*>(s.c_str()));
    argv.push_back(nullptr);
    const pid_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        execv(exe, argv.data());
        _exit(127);
    }
    return 1;
}

// developer aid, Windows only (port/src/profiler.cpp): on Linux, perf does the same
void Xg2ProfilerStart() {
#ifdef __APPLE__
    if (std::getenv("XG2_PROFILE")) std::fprintf(stderr, "[xg2] XG2_PROFILE is Windows only (on macOS: sample / Instruments)\n");
#else
    if (std::getenv("XG2_PROFILE")) std::fprintf(stderr, "[xg2] XG2_PROFILE is Windows only (on Linux: perf record)\n");
#endif
}
