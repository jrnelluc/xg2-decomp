"""replay_test.py: replay tests for the PC port (docs/PLAN.md, "Nightly builds").

The port has a test mode (port/src/testmode.cpp) in which the game does exactly the same work on every run: a
recording of controller input replays the same way every time, and after every controller read the game's memory
is hashed (a "fingerprint"). Two builds that behave the same give the same fingerprints, read for read. So a
change to the port, a pin or a matched function that changes how the game plays shows up as the first read
where the fingerprints part.

  py tools/replay_test.py record NAME [--pak FILE] [--press SPEC --retraces N] [--pads N] [--check]
        play, recording from power-on to tests/replays/NAME.xg2r; close the window to stop. Starts from an empty
        Controller Pak, or a copy of FILE (kept as tests/replays/NAME.mpk). The recording's own fingerprints
        become the reference (tests/replays/NAME.fp). Check that it repeats later with --compare NAME (a replay
        opens a game window), or at once with --check (scripted recordings always check at once).
        --press/--retraces: a scripted recording (XG2_PRESS buttons, port/src/input.cpp; stops by itself)
  py tools/replay_test.py --compare [--jobs N] [NAME ...]
        replay each recording (all, and the attract-mode run, by default) and compare with its reference.
        Fails on a crash, a hang, or a fingerprint that differs (tools/nightly.py runs this).
        --jobs N: N replays at a time, each in a folder of its own (tests/replays/out/run1 ..): its settings, its
        Controller Pak, its log. A replay doesn't run on real time (the game's clock ticks when every game thread
        waits), so a busy PC changes nothing, with one exception: a thread the system leaves parked for 30 ms in
        the middle of its work looks like one idling in a loop and gets its tick early ("forced",
        port/src/ultra.cpp TestTimer). Every run counts those, and none of the recordings has any when run alone.
        So a run beside others that counts one is not trusted, whether it passed or failed: it is thrown away and
        run again alone, and only that result counts. A crash or a hang is never rerun: it is reported
  py tools/replay_test.py --accept [NAME ...]
        make the last --compare run's fingerprints the references: only after finding out why they changed
        (a matched function that fixed a pin's bug, say), and say so in the commit
  py tools/replay_test.py --twice NAME [--dump READ]
        run NAME twice and check both runs agree (the test mode is repeatable); --dump also writes the game's
        memory at that read in both runs and lists the addresses that differ
  py tools/replay_test.py --cross --with BUILD [NAME ...]
        run each replay in port/BUILD's exe and in the build's own (port/build64): the two must give the same
        fingerprints, read for read (a check build: the game C from another compiler, docs/PORT_64BIT.md). At
        the first read that differs, both are run again to dump the game's memory there, and the addresses that
        differ are listed.
  --smooth RATE (with --compare or --twice)
        run with smooth frame pacing at RATE frames a second (XG2_TEST_SMOOTH; tests otherwise draw each game frame
        as it is): the game must come out the same, as the frames drawn in between change nothing in it

"attract" is built in: no input for 21600 retraces (6 minutes of game time: the intro, the demo races and the
end credits). So are "demo_0" .. "demo_11": the attract demo race (4 AI bikes) on each race track. Runs happen
in tests/replays/out/ (not in git), with their own settings, an empty or given Controller Pak, and the ROM from port/build64/Release/xg2.cfg.json.

On Linux (python3 tools/replay_test.py ...) the build tested is port/build-linux/xg2, or the one --exe names,
against the same references; its runs go to tests/replays/out-linux/. The ROM is the one in that build's own
xg2.cfg.json, else the Windows build's (a WSL path to it), else --rom.
"""
import argparse, json, os, queue, shutil, struct, subprocess, sys, threading, time
from concurrent.futures import ThreadPoolExecutor

LINUX = sys.platform.startswith("linux")
MACOS = sys.platform == "darwin"
POSIX = LINUX or MACOS
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REL = os.path.join(ROOT, "port", "build64", "Release")
EXE = MAIN = (os.path.join(ROOT, "port", "build-macos", "xg2") if MACOS
              else os.path.join(ROOT, "port", "build-linux", "xg2") if LINUX
              else os.path.join(REL, "xg2.exe"))
OTHER = None      # --cross: the check build's exe
ROM = None        # --rom
SMOOTH = None     # --smooth: smooth frame pacing at this rate
SHOW = None       # --window: a ShowWindow value for the game's window (Windows)
DESKTOP = None    # --window hidden: the name of a desktop of their own for the game's windows (Windows)
OFFSCREEN = False # --window hidden on Linux: SDL's offscreen video driver (no window anywhere)
MACOS_HIDDEN = False # --window hidden on macOS: hidden Metal window (XG2_WINDOW_HIDDEN=1)
REPLAYS = os.path.join(ROOT, "tests", "replays")
OUT = os.path.join(REPLAYS, "out-macos" if MACOS else "out-linux" if LINUX else "out")
RUN = os.path.join(OUT, "run")
ATTRACT = ("attract", "idle:21600")
# the attract demo (4 AI bikes: D_80091968 = 4) on each of the 12 race tracks: XG2_DEMO_TRACK (src/overlay_1/800DE4B0.c,
# port/src/testmode.cpp). The demo starts at read ~3470 and runs 2 minutes: at least one full lap on every track.
DEMOS = [("demo_%d" % t, "demo:%d" % t) for t in range(12)]
DEMO_READS = 10800
KEEP_EVERY = 10   # the references keep every 10th read's fingerprint (and the end)
TIMEOUT = 1800
STALL = 120       # seconds without new fingerprints: the run is stuck


def say(msg):
    print("replay_test: " + msg, flush=True)


def cfg_rom(folder):
    """the ROM in the settings of the build in folder, or None"""
    cfg = os.path.join(folder, "xg2.cfg.json")
    rom = None
    if os.path.exists(cfg):
        rom = json.load(open(cfg, encoding="utf-8")).get("Game", {}).get("ROM")
    if rom and LINUX and len(rom) > 2 and rom[1] == ":":  # a Windows path, seen from WSL
        rom = "/mnt/%s/%s" % (rom[0].lower(), rom[3:].replace("\\", "/"))
    if rom and not os.path.isabs(rom):
        rom = os.path.join(folder, rom)
    return rom if rom and os.path.exists(rom) else None


def rom_path():
    rom = ROM or (cfg_rom(os.path.dirname(EXE)) if POSIX else None) or cfg_rom(REL)
    if not rom and MACOS:
        app_data = os.path.expanduser("~/Library/Application Support/SkylineDrop")
        base = os.path.join(ROOT, "baserom.us.z64")
        rom = cfg_rom(app_data) or (base if os.path.exists(base) else None)
    if not rom or not os.path.exists(rom):
        sys.exit("replay_test: no ROM: start port/build64/Release/xg2.exe once and choose it (Linux/macOS: or --rom)")
    return rom


def setup_run(pak=None, config=None, run=None):
    """a clean run folder: settings (ROM, defaults), the shader cache, and the Controller Pak to start from"""
    RUN = run or globals()["RUN"]
    os.makedirs(os.path.join(RUN, "saves"), exist_ok=True)
    cfgp = os.path.join(RUN, "xg2.cfg.json")
    first = os.path.join(globals()["RUN"], "xg2.cfg.json")
    cfg = {}
    if config and os.path.exists(config):  # recording: the player's own settings (controls)
        cfg = json.load(open(config, encoding="utf-8"))
    elif os.path.exists(cfgp):
        cfg = json.load(open(cfgp, encoding="utf-8"))
    elif os.path.exists(first):  # a new folder for runs side by side (--jobs): the settings of the usual one
        cfg = json.load(open(first, encoding="utf-8"))
    cfg.setdefault("Game", {})["ROM"] = rom_path()
    # the picture's shape reaches game memory (the port widens guPerspective to it, port/src/ultra.cpp), so tests
    # always draw 4:3 at 240 lines: exactly 320x240, the N64's own shape, whatever the player's settings
    cv = cfg.setdefault("CVars", {})
    cv["gInternalResolution"] = 1.0
    cv["gAdvancedResolution"] = {"Enabled": 1, "VerticalResolutionToggle": 1, "VerticalPixelCount": 240,
                                 "AspectRatioX": 4.0, "AspectRatioY": 3.0, "PixelPerfectMode": 0,
                                 "IgnoreAspectCorrection": 0}
    # the port's options that reach game memory, fixed too: Graphics > Draw distance (800F1D3C: the view's far
    # distance, fog and culling) and the HUD at the screen's edges. These are the values every reference so far was
    # made with: the run folder had kept them from a recording (found 2026-12-09, when a fresh Linux run folder had
    # the defaults and differed from read 1521 of "menus")
    # Music: the N64's; XG2_TEST_PCMUSIC=1 runs with the PC version's soundtrack instead (Options > Audio). The
    # game goes the same, but the fingerprints differ from the first PC track on: the tune's voices are left out
    # of the mix, and the mixed sound is in the game's memory (docs/TOOLS.md, checked 12-10)
    cv.setdefault("gXg2", {}).update({"DrawDistance": 6, "HudEdges": 1, "FrameRate": 0,
                                       "Music": int(os.environ.get("XG2_TEST_PCMUSIC", "0"))})
    json.dump(cfg, open(cfgp, "w", encoding="utf-8"), indent=4)
    # (DirectX shaders: the game keeps them in cache/, beside the settings before 12-12)
    caches = [c for c in (os.path.join(REL, "cache", "shader_cache.bin"), os.path.join(REL, "shader_cache.bin"))
              if os.path.exists(c)]
    if caches and not POSIX:
        os.makedirs(os.path.join(RUN, "cache"), exist_ok=True)
        shutil.copy2(caches[0], os.path.join(RUN, "cache", "shader_cache.bin"))
    p = os.path.join(RUN, "saves", "test.mpk")
    if os.path.exists(p):
        os.remove(p)
    if pak:
        shutil.copy2(pak, p)
    for f in os.listdir(RUN):
        if f.startswith("fp_dump_"):
            os.remove(os.path.join(RUN, f))
    return p


_LIBC = None


def linux_libc():
    global _LIBC
    if _LIBC is None:
        import ctypes
        _LIBC = ctypes.CDLL(None)
    return _LIBC


_DESK = None
_DESK_LOCK = threading.Lock()


def hidden_desktop():
    """--window hidden: a second desktop in this Windows session, which is never shown, for the game's windows.
    The game runs and draws as usual (the same window, the same Direct3D device and draw calls); nothing of it
    reaches the screen the user works on, and it can't take the keyboard or the mouse, which belong to the desktop
    on show. The desktop is an object of this session, not a setting: it goes when the last program on it ends."""
    global _DESK
    with _DESK_LOCK:
        if _DESK is None:
            import ctypes
            from ctypes import wintypes as W
            u32 = ctypes.WinDLL("user32", use_last_error=True)
            u32.CreateDesktopW.restype = W.HANDLE
            u32.CreateDesktopW.argtypes = [W.LPCWSTR, W.LPCWSTR, ctypes.c_void_p, W.DWORD, W.DWORD, ctypes.c_void_p]
            h = u32.CreateDesktopW(DESKTOP, None, None, 0, 0x10000000, None)  # GENERIC_ALL; opened if it exists
            if not h:
                raise OSError(ctypes.get_last_error(), "CreateDesktopW")
            _DESK = h   # (kept open while this tool runs)
    return "WinSta0\\" + DESKTOP


def popen_fixed(cmd, cwd, env):
    """start the game with Windows' bottom-up address randomisation off for it (a per-process launch option), so its
    thread stacks sit at the same addresses on every run: the game keeps pointers into its stack in its globals
    (port/src/testmode.cpp). Returns (process handle, pid).
    Linux: address randomisation off for it (personality ADDR_NO_RANDOMIZE, as setarch -R); macOS: posix_spawn with
    _POSIX_SPAWN_DISABLE_ASLR; no output, so the game writes its log (logs/xg2.log), as on Windows."""
    if MACOS:
        import ctypes
        libc = ctypes.CDLL("/usr/lib/libSystem.B.dylib", use_errno=True)
        libc.posix_spawn_file_actions_addchdir_np.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        attr = ctypes.create_string_buffer(64)
        if libc.posix_spawnattr_init(attr) != 0:
            raise OSError("posix_spawnattr_init")
        libc.posix_spawnattr_setflags(attr, ctypes.c_short(0x0100))  # _POSIX_SPAWN_DISABLE_ASLR
        fa = ctypes.create_string_buffer(64)
        if libc.posix_spawn_file_actions_init(fa) != 0:
            libc.posix_spawnattr_destroy(attr)
            raise OSError("posix_spawn_file_actions_init")
        libc.posix_spawn_file_actions_addchdir_np(fa, os.fsencode(cwd))
        for fd, flg in ((0, os.O_RDONLY), (1, os.O_WRONLY), (2, os.O_WRONLY)):
            libc.posix_spawn_file_actions_addopen(fa, fd, b"/dev/null", flg, 0)
        argv_b = [os.fsencode(x) for x in cmd] + [None]
        env_b = [os.fsencode("%s=%s" % kv) for kv in env.items()] + [None]
        argv_p = (ctypes.c_char_p * len(argv_b))(*argv_b)
        env_p = (ctypes.c_char_p * len(env_b))(*env_b)
        pid = ctypes.c_int(0)
        rc = libc.posix_spawn(ctypes.byref(pid), argv_b[0], fa, attr, argv_p, env_p)
        libc.posix_spawn_file_actions_destroy(fa)
        libc.posix_spawnattr_destroy(attr)
        if rc != 0:
            raise OSError(rc, os.strerror(rc), cmd[0])

        class _MacProc:
            def __init__(self, p):
                self.pid = p
                self.returncode = None

            def wait(self, timeout=None):
                if self.returncode is not None:
                    return self.returncode
                end = None if timeout is None else time.time() + timeout
                while True:
                    wpid, st = os.waitpid(self.pid, os.WNOHANG if end is not None else 0)
                    if wpid == self.pid:
                        self.returncode = os.waitstatus_to_exitcode(st)
                        return self.returncode
                    if end is not None and time.time() >= end:
                        raise subprocess.TimeoutExpired(cmd, timeout)
                    time.sleep(0.05)

            def kill(self):
                if self.returncode is None:
                    try:
                        os.kill(self.pid, 9)
                    except ProcessLookupError:
                        pass

        return _MacProc(pid.value)
    if LINUX:
        libc = linux_libc()

        def no_aslr():  # (in the new process: nothing here but the one call; the library was loaded before)
            libc.personality(0x0040000)
        return subprocess.Popen(cmd, cwd=cwd, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                stderr=subprocess.DEVNULL, preexec_fn=no_aslr)
    import ctypes
    from ctypes import wintypes as W
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)

    class SI(ctypes.Structure):
        _fields_ = [("cb", W.DWORD), ("lpReserved", W.LPWSTR), ("lpDesktop", W.LPWSTR), ("lpTitle", W.LPWSTR),
                    ("dwX", W.DWORD), ("dwY", W.DWORD), ("dwXSize", W.DWORD), ("dwYSize", W.DWORD),
                    ("dwXCountChars", W.DWORD), ("dwYCountChars", W.DWORD), ("dwFillAttribute", W.DWORD),
                    ("dwFlags", W.DWORD), ("wShowWindow", W.WORD), ("cbReserved2", W.WORD),
                    ("lpReserved2", ctypes.c_void_p), ("hStdInput", W.HANDLE), ("hStdOutput", W.HANDLE),
                    ("hStdError", W.HANDLE)]

    class SIX(ctypes.Structure):
        _fields_ = [("StartupInfo", SI), ("lpAttributeList", ctypes.c_void_p)]

    class PI(ctypes.Structure):
        _fields_ = [("hProcess", W.HANDLE), ("hThread", W.HANDLE), ("dwProcessId", W.DWORD), ("dwThreadId", W.DWORD)]

    size = ctypes.c_size_t(0)
    k32.InitializeProcThreadAttributeList(None, 1, 0, ctypes.byref(size))
    attrs = ctypes.create_string_buffer(size.value)
    if not k32.InitializeProcThreadAttributeList(attrs, 1, 0, ctypes.byref(size)):
        raise OSError(ctypes.get_last_error())
    PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY = 0x20007
    BOTTOM_UP_ASLR_ALWAYS_OFF = 0x2 << 16
    policy = ctypes.c_uint64(BOTTOM_UP_ASLR_ALWAYS_OFF)
    k32.UpdateProcThreadAttribute.argtypes = [ctypes.c_void_p, W.DWORD, ctypes.c_size_t, ctypes.c_void_p,
                                              ctypes.c_size_t, ctypes.c_void_p, ctypes.c_void_p]
    if not k32.UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, ctypes.byref(policy),
                                         ctypes.sizeof(policy), None, None):
        raise OSError(ctypes.get_last_error())
    six = SIX()
    six.StartupInfo.cb = ctypes.sizeof(SIX)
    if SHOW is not None:  # how the game's window first shows (STARTF_USESHOWWINDOW): see --window
        six.StartupInfo.dwFlags = 0x1
        six.StartupInfo.wShowWindow = SHOW
    if DESKTOP:
        six.StartupInfo.lpDesktop = hidden_desktop()
    six.lpAttributeList = ctypes.cast(attrs, ctypes.c_void_p)
    block = ctypes.create_unicode_buffer("".join("%s=%s\0" % kv for kv in sorted(env.items(), key=lambda kv: kv[0].upper())) + "\0")
    pi = PI()
    cmdline = ctypes.create_unicode_buffer(subprocess.list2cmdline(cmd))
    EXTENDED_STARTUPINFO_PRESENT, CREATE_UNICODE_ENVIRONMENT = 0x80000, 0x400
    k32.CreateProcessW.argtypes = [W.LPCWSTR, W.LPWSTR, ctypes.c_void_p, ctypes.c_void_p, W.BOOL, W.DWORD,
                                   ctypes.c_void_p, W.LPCWSTR, ctypes.c_void_p, ctypes.c_void_p]
    ok = k32.CreateProcessW(cmd[0], cmdline, None, None, False, EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                            ctypes.cast(block, ctypes.c_void_p), cwd, ctypes.byref(six), ctypes.byref(pi))
    k32.DeleteProcThreadAttributeList(attrs)
    if not ok:
        raise OSError(ctypes.get_last_error(), "CreateProcessW")
    k32.CloseHandle(pi.hThread)
    return pi.hProcess


def wait_fixed(h, timeout, grows=None):
    """wait for a process from popen_fixed: its exit code, or None (then it is killed) after timeout seconds, or
    once the file `grows` (the run's fingerprints, written in 64 KB blocks: every few seconds) has not grown for
    STALL seconds: a stuck run ends in minutes, not at the timeout"""
    if POSIX:
        t0 = last = time.time()
        size = -1
        while True:
            try:
                return h.wait(timeout=5)
            except subprocess.TimeoutExpired:
                pass
            now = time.time()
            if grows:
                s = os.path.getsize(grows) if os.path.exists(grows) else 0
                if s != size:
                    size, last = s, now
            if now - t0 > timeout or (grows and now - last > STALL):
                h.kill()
                h.wait(10)
                return None
    import ctypes
    from ctypes import wintypes as W
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.WaitForSingleObject.argtypes = [W.HANDLE, W.DWORD]
    code = W.DWORD(0)
    t0 = last = time.time()
    size = -1
    while k32.WaitForSingleObject(h, 5000) != 0:
        now = time.time()
        if grows:
            s = os.path.getsize(grows) if os.path.exists(grows) else 0
            if s != size:
                size, last = s, now
        if now - t0 > timeout or (grows and now - last > STALL):
            k32.TerminateProcess(h, 9)
            k32.WaitForSingleObject(h, 10000)
            k32.CloseHandle(h)
            return None
    k32.GetExitCodeProcess(h, ctypes.byref(code))
    k32.CloseHandle(h)
    return code.value


def running():
    if MACOS:
        import ctypes
        lib = ctypes.CDLL("/usr/lib/libSystem.B.dylib")
        buf = ctypes.create_string_buffer(4096)
        root = os.path.realpath(ROOT) + os.sep
        exes = {os.path.realpath(e) for e in (EXE, OTHER) if e}
        for s in subprocess.run(["pgrep", "-x", "xg2"], capture_output=True, text=True).stdout.split():
            if lib.proc_pidpath(int(s), buf, len(buf)) > 0:
                p = os.path.realpath(buf.value.decode("utf-8", "replace"))
                if p in exes or p.startswith(root):
                    return True
        return False
    if LINUX:
        return subprocess.run(["pgrep", "-x", "xg2"], capture_output=True).returncode == 0
    return b"xg2.exe" in subprocess.run(["tasklist", "/FI", "IMAGENAME eq xg2.exe"], capture_output=True).stdout


def run_game(env_extra, fp_out, pak=None, config=None, timeout=TIMEOUT, stall=True, run=None):
    """run the port in the test mode; returns (status, seconds, log tail). status: ok, crash, hang, exit N.
    stall: a run whose fingerprints stop growing is a hang (not while recording: the player may pause).
    run: the folder to run in (default: the usual one)"""
    RUN = run or globals()["RUN"]
    pakp = setup_run(pak, config, RUN)
    env = dict(os.environ)
    for k in ("XG2_RECORD", "XG2_REPLAY", "XG2_TEST_PACED", "XG2_FP_DUMP", "XG2_PRESS", "XG2_PADS", "XG2_DEMO_TRACK",
              "XG2_VARLOG", "XG2_TEST_SMOOTH", "XG2_WINDOW_HIDDEN"):
        env.pop(k, None)
    if SMOOTH:
        env["XG2_TEST_SMOOTH"] = str(SMOOTH)
    if MACOS_HIDDEN:
        env["XG2_WINDOW_HIDDEN"] = "1"
    if OFFSCREEN:
        # Linux: the game draws into a surface no display has (SDL's "offscreen" driver, OpenGL through EGL).
        # Tried 12-11 in WSL: the same graphics driver file is loaded as with a window, the game state is
        # identical, the speed the same. What it leaves out is opening a real window: the nightly's one replay
        # on the newer system keeps doing that
        env["SDL_VIDEODRIVER"] = "offscreen"
    env.update(env_extra)
    env["XG2_PAK"] = pakp
    env["XG2_FINGERPRINT"] = fp_out
    log = os.path.join(RUN, "logs", "xg2.log")
    t0 = time.time()
    if os.path.exists(fp_out):
        os.remove(fp_out)   # (so its growth is this run's)
    code = wait_fixed(popen_fixed([EXE], RUN, env), timeout, fp_out if stall else None)
    secs = time.time() - t0
    text = open(log, encoding="utf-8", errors="replace").read() if os.path.exists(log) else ""
    if "CRASH" in text:
        i = text.index("CRASH")
        return "crash", secs, text[max(0, text.rfind("\n", 0, i - 200)):i + 1500]
    if code is None:
        return "hang", secs, text[-1500:]
    if code != 0:
        return "exit %d" % code, secs, text[-1500:]
    return "ok", secs, ""


def read_fp(path):
    """read -> (retrace, hash); and the end line (reads, retraces, forced)"""
    lines, end = {}, None
    if not os.path.exists(path):
        return lines, end
    for l in open(path, encoding="ascii", errors="replace"):
        p = l.split()
        if p[:1] == ["end"] and len(p) >= 5:
            end = (int(p[1]), int(p[2]), int(p[4]))
        elif len(p) == 3:
            lines[int(p[0])] = (int(p[1]), p[2])
    return lines, end


def write_ref(src, dst):
    lines, end = read_fp(src)
    with open(dst, "w", encoding="ascii", newline="\n") as f:
        f.write("# tools/replay_test.py reference: read retrace fingerprint (every %dth read), then the end\n" % KEEP_EVERY)
        for r in sorted(lines):
            if r % KEEP_EVERY == 0:
                f.write("%d %d %s\n" % (r, lines[r][0], lines[r][1]))
        if end:
            f.write("end %d %d forced %d\n" % end)


def compare(ref_path, fp_path):
    """None if the run matches the reference, else what differs"""
    ref, rend = read_fp(ref_path)
    run, end = read_fp(fp_path)
    for r in sorted(ref):
        if r not in run:
            return "the run ended at read %d; the reference goes on to read %d" % (max(run) if run else 0, max(ref))
        if run[r] != ref[r]:
            prev = [x for x in sorted(ref) if x < r]
            return ("the game state differs from read %d (retrace %d; the same at read %s): fingerprint %s, reference %s"
                    % (r, run[r][0], prev[-1] if prev else "none", run[r][1], ref[r][1]))
    if rend and end and rend[:2] != end[:2]:
        return "ended after %d reads, %d retraces; the reference after %d reads, %d retraces" % (end[0], end[1], rend[0], rend[1])
    if rend and not end:
        return "no end line (the run did not finish)"
    return None


def replays(names):
    have = sorted(f[:-5] for f in os.listdir(REPLAYS) if f.endswith(".xg2r")) if os.path.isdir(REPLAYS) else []
    out = [] if names and ATTRACT[0] not in names else [ATTRACT]
    out += [d for d in DEMOS if not names or d[0] in names]
    for n in have:
        if not names or n in names:
            out.append((n, os.path.join(REPLAYS, n + ".xg2r")))
    for n in names or []:
        if n.startswith("idle:"):  # a shorter attract run, for checks by hand
            out.append(("idle_" + n[5:], n))
        elif n != ATTRACT[0] and n not in have and n not in dict(DEMOS):
            sys.exit("replay_test: no recording %s" % n)
    return out


def env_for(spec):
    if spec.startswith("demo:"):
        return {"XG2_REPLAY": "idle:%d" % DEMO_READS, "XG2_DEMO_TRACK": spec[5:]}
    return {"XG2_REPLAY": spec}


def pak_for(name):
    p = os.path.join(REPLAYS, name + ".mpk")
    return p if os.path.exists(p) else None


def cmd_record(name, pak, press=None, retraces=None, pads=None, check=False):
    os.makedirs(REPLAYS, exist_ok=True)
    rec = os.path.join(REPLAYS, name + ".xg2r")
    if os.path.exists(rec):
        sys.exit("replay_test: %s exists (delete it first to record it again)" % os.path.relpath(rec, ROOT))
    if pak:
        shutil.copy2(pak, os.path.join(REPLAYS, name + ".mpk"))
    fp = os.path.join(OUT, name + ".fp")
    env = {"XG2_RECORD": rec}
    if press:  # a scripted recording: XG2_PRESS buttons (port/src/input.cpp), stopped after --retraces
        env["XG2_PRESS"] = press
    if retraces:
        env["XG2_RECORD_RETRACES"] = str(retraces)
    if pads:  # split screen played alone: that many players, all on player 1's input (port/src/input.cpp)
        env["XG2_PADS"] = str(pads)
        env["XG2_MIRROR"] = "1"
    say("recording %s: %s" % (name, "scripted" if press or retraces else "play from power-on, then close the window"))
    st, secs, tail = run_game(env, fp, pak_for(name), os.path.join(os.path.dirname(EXE), "xg2.cfg.json"), timeout=7200,
                              stall=False)
    if st != "ok":
        say("recording ended badly (%s)\n%s" % (st, tail))
    write_ref(fp, os.path.join(REPLAYS, name + ".fp"))
    n, _ = read_fp(fp)
    if not check:
        # (user, 12-11: the replay window opening right after a recording gets in the way while they are at the PC)
        say("recorded %s: %d controller reads, %ds. Check that it replays the same later: --compare %s"
            % (name, len(n), secs, name))
        return 0
    say("recorded %s: %d controller reads, %ds; checking that it replays the same" % (name, len(n), secs))
    return cmd_compare([name])


def compare_one(name, spec, run=None):
    fp = os.path.join(OUT, name + ".fp")
    st, secs, tail = run_game(env_for(spec), fp, pak_for(name), run=run)
    lines, end = read_fp(fp)
    return st, secs, tail, lines, end


def cmd_compare(names, jobs=1):
    items = replays(names)
    if jobs > 1 and len(items) > 1:
        if LINUX:
            linux_libc()
        slots = queue.Queue()
        for i in range(min(jobs, len(items))):
            slots.put(os.path.join(OUT, "run%d" % (i + 1)))

        def work(item):
            run = slots.get()
            try:
                return compare_one(item[0], item[1], run)
            finally:
                slots.put(run)
        with ThreadPoolExecutor(min(jobs, len(items))) as ex:
            results = list(ex.map(work, items))
    else:
        jobs = 1
        results = [compare_one(name, spec) for name, spec in items]
    fails, again = 0, []
    for (name, spec), (st, secs, tail, lines, end) in zip(items, results):
        note = ""
        if jobs > 1 and st == "ok" and end and end[2] > 0:
            # disturbed (see the top): this result is not used, whatever it was
            again.append("%s (%d)" % (name, end[2]))
            note = "; run again alone after %d forced beside other runs" % end[2]
            st, secs, tail, lines, end = compare_one(name, spec)
        ref = os.path.join(REPLAYS, name + ".fp")
        fp = os.path.join(OUT, name + ".fp")
        info = "%d reads, %d retraces, %d forced, %ds" % (end + (secs,)) if end else "%d reads, %ds" % (len(lines), secs)
        info += note
        if st != "ok":
            fails += 1
            say("%s: FAILED (%s; %s)\n%s" % (name, st, info, tail))
        elif not os.path.exists(ref):
            say("%s: ran (%s); no reference yet: --accept %s" % (name, info, name))
        else:
            why = compare(ref, fp)
            if why:
                fails += 1
                say("%s: BEHAVIOUR CHANGED: %s (%s)" % (name, why, info))
            else:
                say("%s: same (%s)" % (name, info))
    if jobs > 1:
        say("%d at a time; run again alone (forced steps beside other runs): %s" % (jobs, ", ".join(again) or "none"))
    if fails:
        say("%d failed. A changed behaviour can be right (a matched function fixed a pin's bug): find out why, "
            "then --accept" % fails)
    return 1 if fails else 0


def cmd_accept(names):
    for name, spec in replays(names):
        fp = os.path.join(OUT, name + ".fp")
        if not os.path.exists(fp):
            say("%s: no run to accept (--compare first)" % name)
            continue
        write_ref(fp, os.path.join(REPLAYS, name + ".fp"))
        say("%s: reference updated" % name)
    return 0


def cmd_twice(name, dump):
    (name, spec), = [x for x in replays([name])]
    runs = []
    for i in (1, 2):
        fp = os.path.join(OUT, "%s.twice%d.fp" % (name, i))
        env = env_for(spec)
        if dump is not None:
            env["XG2_FP_DUMP"] = str(dump)
        st, secs, tail = run_game(env, fp, pak_for(name))
        if st != "ok":
            say("run %d: %s\n%s" % (i, st, tail))
            return 1
        if dump is not None:
            d = os.path.join(RUN, "fp_dump_%d.bin" % dump)
            if os.path.exists(d):
                shutil.move(d, os.path.join(OUT, "dump%d.bin" % i))
        runs.append(read_fp(fp))
        say("run %d: %d reads, %ds" % (i, len(runs[-1][0]), secs))
    (a, ae), (b, be) = runs
    first = next((r for r in sorted(a) if r in b and a[r] != b[r]), None)
    if first is None and ae[:2] == be[:2]:
        say("%s: both runs agree (%d reads)" % (name, len(a)))
    else:
        say("%s: the runs differ from read %s (ends %s / %s)" % (name, first, ae, be))
    if dump is not None:
        diff_dumps(os.path.join(OUT, "dump1.bin"), os.path.join(OUT, "dump2.bin"))
    return 0 if first is None else 1


def cmd_cross(names):
    global EXE
    fails = 0
    builds = (("other", OTHER), ("main", MAIN))
    for name, spec in replays(names):
        runs = {}
        for which, exe in builds:
            EXE = exe
            fp = os.path.join(OUT, "%s.%s.fp" % (name, which))
            st, secs, tail = run_game(env_for(spec), fp, pak_for(name))
            if st != "ok":
                say("%s: %s: %s\n%s" % (name, os.path.relpath(exe, ROOT), st, tail))
                break
            runs[which] = read_fp(fp)
        if len(runs) < 2:
            fails += 1
            continue
        (a, ae), (b, be) = runs["other"], runs["main"]
        first = next((r for r in sorted(a) if r not in b or a[r] != b[r]), None)
        if first is None and ae and be and ae[:2] == be[:2]:
            say("%s: both builds agree (%d reads)" % (name, len(a)))
            continue
        fails += 1
        say("%s: the builds differ from read %s (ends %s / %s)" % (name, first, ae, be))
        if first is None:
            continue
        dumps = []
        for which, exe in builds:
            EXE = exe
            env = dict(env_for(spec), XG2_FP_DUMP=str(first))
            run_game(env, os.path.join(OUT, "%s.%s.dump.fp" % (name, which)), pak_for(name))
            d = os.path.join(OUT, "cross_%s.bin" % which)
            shutil.move(os.path.join(RUN, "fp_dump_%d.bin" % first), d)
            dumps.append(d)
        diff_dumps(*dumps)
    EXE = MAIN
    return 1 if fails else 0


def diff_dumps(p1, p2):
    def load(p):
        segs, d = [], open(p, "rb").read()
        i = 0
        while i < len(d):
            s, e = struct.unpack_from("<II", d, i)
            segs.append((s, d[i + 8:i + 8 + e - s]))
            i += 8 + e - s
        return segs
    n = 0
    for (s, x), (_, y) in zip(load(p1), load(p2)):
        for o in range(0, len(x), 4):
            if x[o:o + 4] != y[o:o + 4]:
                if n < 200:
                    print("  %08X: %08X %08X" % (s + o, struct.unpack_from("<I", x, o)[0], struct.unpack_from("<I", y, o)[0]))
                n += 1
    say("%d words differ" % n)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", nargs="*")
    ap.add_argument("--compare", action="store_true")
    ap.add_argument("--accept", action="store_true")
    ap.add_argument("--twice", action="store_true")
    ap.add_argument("--cross", action="store_true")
    ap.add_argument("--dump", type=int)
    ap.add_argument("--pak")
    ap.add_argument("--press")
    ap.add_argument("--retraces", type=int)
    ap.add_argument("--check", action="store_true", help="record: replay it at once to check it repeats")
    ap.add_argument("--pads", type=int, metavar="N",
                    help="record: N players, all playing player 1's input (split screen recorded alone)")
    ap.add_argument("--with", dest="other", metavar="BUILD",
                    help="--cross: the check build to compare with port/build64 (port/BUILD/Release/xg2.exe)")
    ap.add_argument("--exe", help="Linux: the build to test (default port/build-linux/xg2)")
    ap.add_argument("--rom", help="the ROM, if the build's settings have none")
    ap.add_argument("--smooth", type=int, metavar="RATE", help="smooth frame pacing at RATE (XG2_TEST_SMOOTH)")
    ap.add_argument("--jobs", type=int, default=1, metavar="N", help="--compare: N replays at a time")
    ap.add_argument("--window", choices=("normal", "back", "min", "hidden"), default="normal",
                    help="how the game's window opens: normal; hidden (Windows: on a desktop of its own that is "
                         "never shown: nothing appears and nothing takes the keyboard. Linux: no window at all, "
                         "SDL's offscreen driver); back, min (Windows: shown without being activated, or "
                         "minimised: tried 12-11, both still took the keyboard)")
    a = ap.parse_args()
    global OTHER, EXE, MAIN, ROM, SMOOTH, SHOW, DESKTOP, OFFSCREEN, MACOS_HIDDEN
    OFFSCREEN = a.window == "hidden" and LINUX
    MACOS_HIDDEN = a.window == "hidden" and MACOS
    SMOOTH = a.smooth
    SHOW = {"back": 4, "min": 7}.get(a.window)  # SW_SHOWNOACTIVATE, SW_SHOWMINNOACTIVE
    DESKTOP = "xg2-replay-tests" if a.window == "hidden" and not POSIX else None
    if a.exe:
        EXE = MAIN = os.path.abspath(a.exe)
    if a.rom:
        ROM = os.path.abspath(a.rom)
    if a.cross and not a.other:
        sys.exit("replay_test: --cross needs --with BUILD (the check build to compare with)")
    if a.other:
        OTHER = (os.path.join(ROOT, "port", a.other, "xg2") if POSIX
                 else os.path.join(ROOT, "port", a.other, "Release", "xg2.exe"))
    if running():
        sys.exit("replay_test: xg2.exe is running; close it first")
    for exe in ((OTHER, MAIN) if a.cross else (EXE,)):
        if not os.path.exists(exe):
            sys.exit("replay_test: no build (port/build.bat): " + exe)
    os.makedirs(OUT, exist_ok=True)
    if a.cmd[:1] == ["record"] and len(a.cmd) == 2:
        # a scripted recording runs unattended, so it checks itself at once as before
        sys.exit(cmd_record(a.cmd[1], a.pak, a.press, a.retraces, a.pads, a.check or bool(a.press or a.retraces)))
    if a.compare:
        sys.exit(cmd_compare(a.cmd, max(1, a.jobs)))
    if a.accept:
        sys.exit(cmd_accept(a.cmd))
    if a.twice and len(a.cmd) == 1:
        sys.exit(cmd_twice(a.cmd[0], a.dump))
    if a.cross:
        sys.exit(cmd_cross(a.cmd))
    print(__doc__)


if __name__ == "__main__":
    main()
