#!/usr/bin/env python3
"""B-04, B-05: window service conformance (B8-CORE §4.9.4, ADR-0028 §4.4 and §10).

    window_conformance.py --work DIR [--native COMPILER] [--c BAGC --cc CC]
                          [--eval BAGEVAL] [--report FILE] [--only NAME,...]

1. Static rules (bagc check, the native compiler, bageval --check): T028, T002,
   T003 and an allowed program.
2. Error probes: conformance/sys/wincheck.bag mode e. The expected categories
   are the tables below (a window opens, or no display is reachable).
3. Against a real window, for native and C: on Windows, and on Linux against a
   private Xvfb and (labelled) WSLg's server, read back by tools/io/x11client.py:
   - the client area read back from outside the process (BitBlt from the window's
     device context, which needs no message pump in the target) compared
     pixel by pixel with the frame computed here from the formula in wincheck.bag,
     at four window sizes and after a new frame;
   - events: every Key posted (WM_KEYDOWN, WM_KEYUP, WM_SYSKEYDOWN, WM_SYSKEYUP)
     with the key codes of an independent table here, an auto-repeat (no event),
     an unknown key (Key.NONE), WM_KILLFOCUS, WM_CLOSE (an event, the window
     stays until the program closes it);
   - the title as UTF-16, an empty title;
   - the queue: 300 events posted while the program is blocked: the first 256
     delivered in order, in polls of 5;
   - lifecycle: return, trap and exit 4 with the window open;
   - Windows, #118: inside Windows' own modal move and size loops (entered by a
     posted WM_SYSCOMMAND, seen from outside with GetGUIThreadInfo) the program
     keeps polling and presenting, events arrive, and it can close the window;
     tools/io/window_interactive.py does the same with real mouse input;
   - loaded modules of a window program (native, Windows);
   - Linux: the authority file (a right cookie through XAUTHORITY and HOME, a wrong
     or missing one), a foreign-UID abstract peer that must receive no setup bytes,
     DISPLAY forms, a server that goes away, and on Xvfb the server's real key path
     (XTEST), which goes only to that private server.
4. bageval's headless window host (ADR-0028 §6.3): the frames it writes equal
   the same formula, its event lines equal native's.
5. Image audit: audit_no_c.py static --allow window,clock, and its rejection
   without --allow.

Windows posted to are this harness's own child's; real key presses on a real
desktop (SendInput) are not used, so that a run cannot type into another program.
A focus change caused by the desktop can add FOCUS_LOST lines; they are ignored
except where one was posted.
The modal checks take the foreground for their window, and Windows puts the pointer on
it during a keyboard move or size: a run is visible on the desktop.

Exit status: 0 every result as expected (NOT RUN rows allowed); 1 otherwise.
"""
import argparse, os, pathlib, platform, queue as queuelib, struct, subprocess, sys, threading, time

REPO = pathlib.Path(__file__).resolve().parents[2]
CASES = REPO / "conformance" / "sys"
WIN = os.name == "nt"
HOST_TARGET = "x86_64-windows" if WIN else "x86_64-linux"
ALLOW = "window,clock"
ROWS = []
TIMEOUT = 20.0
DISPLAY_TEST, DISPLAY_AUTH, DISPLAY_LOST, DISPLAY_GUARD = 91, 92, 93, 94  # private X servers


def row(impl, name, result, detail=""):
    ROWS.append((impl, name, result, detail))
    mark = "ok " if result in ("PASS", "NOT RUN") else "BAD"
    print(f"{mark} {impl:7} {name:30} {result:7} {detail}", flush=True)


# ---- the frame formula and key table (independent of the implementation) ----

def frame(w, h, n):
    """0x00RRGGBB per pixel, rows top-down: the formula in wincheck.bag."""
    return [(((x * 8 + n) % 256) << 16) | (((y * 8) % 256) << 8) | ((255 - x - y) % 256)
            for y in range(h) for x in range(w)]


def key_table():
    """(virtual key, Key code in declaration order of lib/sys/window.bag's enum)."""
    t = [(0x41 + k, 1 + k) for k in range(26)] + [(0x30 + k, 27 + k) for k in range(10)]
    t += [(0x20, 37), (0x0D, 38), (0x1B, 39), (0x09, 40), (0x08, 41), (0x25, 42), (0x27, 43), (0x26, 44), (0x28, 45),
          (0x10, 46), (0x11, 47), (0x12, 48)]
    t += [(0x70 + k, 49 + k) for k in range(12)]
    return t


# ---- building ----

def build(impl, src, work, allow, tag):
    kind = impl[0]
    if kind == "eval":
        full = work / f"{tag}-eval.bag"
        data = src.read_bytes()
        if allow:
            sys.path.insert(0, str(REPO / "tools/b9"))
            import bagc_native
            data = bagc_native.with_library(data, bagc_native.parse_allow(allow))
        full.write_bytes(data)
        argv = [sys.executable, impl[1]] + (["--allow", allow] if allow else []) + [str(full)]
        chk = subprocess.run(argv[:-1] + ["--check", str(full)], capture_output=True, text=True)
        return (0 if chk.returncode == 0 else 1), argv, chk.stdout.strip()
    out = work / (f"{tag}-{kind}" + (".exe" if WIN else ""))
    argv = [sys.executable, str(REPO / "tools/b9/bagc_native.py"), "build", str(src), "-o", str(out), "--target", HOST_TARGET]
    argv += ["--allow", allow] if allow else []
    if kind == "native":
        argv += ["--backend", "native", "--compiler", impl[1]]
    else:
        argv += ["--backend", "c", "--bagc", impl[1], "--cc", impl[2], "--cflags", "-Wall -Wextra -Wpedantic -Werror"]
    r = subprocess.run(argv, capture_output=True, text=True)
    return r.returncode, ([str(out)] if r.returncode == 0 else None), (r.stdout + r.stderr).strip()


def diag_of(impl, src, work, allow, tag):
    status, _, text = build(impl, src, work, allow, tag)
    if status == 0:
        return "ok"
    for line in text.splitlines():
        line = line.strip()
        if len(line) > 4 and line[0] in "LPT" and line[1:4].isdigit():
            return line.split()[0] + " " + line.split()[1]
    return "error: " + text[-200:]


STATIC = [
    ("t028-surface", "", "fn main() -> i64 {\n    let t: i64 = window_close() else e { return 1; }\n    return t;\n}\n", "T028 2:18"),
    ("t028-primitive", "", "fn main() -> i64 {\n    return sys_window_close();\n}\n", "T028 2:12"),
    ("t028-other-service", "clock", "fn main() -> i64 {\n    return sys_window_close();\n}\n", "T028 2:12"),
    ("name-free-without-allow", "", "fn sys_window_close() -> i64 { return 0; }\nfn main() -> i64 {\n    return sys_window_close();\n}\n", "ok"),
    ("t002-primitive", "window", "fn sys_window_close() -> i64 { return 1; }\nfn main() -> i64 {\n    return 0;\n}\n", "T002 1:4"),
    ("t003-pixels-not-bytes", "window", 'fn main() -> i64 {\n    return sys_window_present("x");\n}\n', "T003 2:31"),
    ("t005-arity", "window", "fn main() -> i64 {\n    return sys_window_close(1);\n}\n", "T005 2:12"),
    ("t014-unhandled-sys-error", "window", "fn main() -> i64 {\n    return window_close();\n}\n", "T014 2:12"),
    ("allowed-ok", "window", "fn main() -> i64 {\n    let k: EventKind = EventKind.CLOSE_REQUESTED;\n    if k == EventKind.KEY_UP { return 1; }\n    return 0;\n}\n", "ok"),
]


def static_rules(impls, work):
    for impl in impls:
        for name, allow, text, want in STATIC:
            src = work / f"st-{name}.bag"
            src.write_text(text, encoding="ascii", newline="\n")
            got = diag_of(impl, src, work, allow, f"st-{name}")
            row(impl[0], f"static {name}", "PASS" if got == want else "FAIL", f"{got}" + ("" if got == want else f", expected {want}"))


# ---- error probes ----

PROBES_WINDOWS = [("present-closed", -4), ("poll-closed", -4), ("close-closed", -4), ("open-zero", -4), ("open-negative", -4),
                  ("open-too-wide", -5), ("open-nul-title", -4), ("open-bad-utf8", -4), ("open-surrogate", -4), ("open-overlong", -4),
                  ("open-truncated", -4), ("open-above-range", -4), ("open", 0), ("open-again", -5),
                  ("present-short", -4), ("present", 0), ("poll-zero", 0), ("close", 0), ("close-again", -4),
                  ("poll-odd-closed", -4), ("reopen", 0), ("poll-odd", None), ("reclose", 0)]
# No display reachable: the checks of §4.9.4 come first, so only a valid open reports UNSUPPORTED.
PROBES_NO_DISPLAY = [("present-closed", -4), ("poll-closed", -4), ("close-closed", -4), ("open-zero", -4), ("open-negative", -4),
                ("open-too-wide", -5), ("open-nul-title", -4), ("open-bad-utf8", -4), ("open-surrogate", -4), ("open-overlong", -4),
                ("open-truncated", -4), ("open-above-range", -4), ("open", -8), ("open-again", -8),
                ("present-short", -4), ("present", -4), ("poll-zero", -4), ("close", -4), ("close-again", -4),
                ("poll-odd-closed", -4), ("reopen", -8), ("poll-odd", -4), ("reclose", -4)]


def check_probes(impl, label, stdout, table):
    got = [l.split() for l in stdout.decode(errors="replace").splitlines() if l.startswith("P ")]
    names = [g[1] for g in got]
    want = [t[0] for t in table]
    if names != want:
        row(impl, label, "FAIL", f"probes {names}, expected {want}")
        return
    bad = []
    for g, (name, value) in zip(got, table):
        if value is None:
            if int(g[2]) < 0:  # the new window's own focus events may or may not be there
                bad.append(f"{name} {g[2]}")
        elif int(g[2]) != value:
            bad.append(f"{name} {g[2]}, expected {value}")
    row(impl, label, "FAIL" if bad else "PASS", "; ".join(bad) or f"{len(got)} probes as expected")


def probes(impls, work):
    for impl in impls:
        status, argv, text = build(impl, CASES / "wincheck.bag", work, ALLOW, "wincheck")
        if status != 0:
            row(impl[0], "build wincheck", "FAIL", text[-300:])
            continue
        env = dict(os.environ)
        env.pop("DISPLAY", None)
        r = subprocess.run(argv, input=b"e", capture_output=True, timeout=120, env=env)
        check_probes(impl[0], "error probes", r.stdout, PROBES_WINDOWS if WIN and impl[0] != "eval" else PROBES_NO_DISPLAY)
        if impl[0] == "eval":
            d = work / "eval-probes"
            d.mkdir(exist_ok=True)
            r = subprocess.run(argv[:4] + ["--window-headless", str(d)] + argv[4:], input=b"e", capture_output=True, timeout=120)
            check_probes("eval", "error probes, headless", r.stdout, PROBES_WINDOWS)


# ---- a real window (Windows) ----

class Win32:
    def __init__(self):
        import ctypes
        from ctypes import wintypes as wt
        self.ct, self.wt = ctypes, wt
        self.u = ctypes.WinDLL("user32", use_last_error=True)
        self.g = ctypes.WinDLL("gdi32", use_last_error=True)
        self.k = ctypes.WinDLL("kernel32", use_last_error=True)
        self.psapi = ctypes.WinDLL("psapi", use_last_error=True)
        u, g, k, H = self.u, self.g, self.k, wt.HANDLE
        self.enum_proc = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
        u.EnumWindows.argtypes = [self.enum_proc, wt.LPARAM]
        u.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
        u.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
        u.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
        u.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
        u.GetDC.argtypes = [wt.HWND]
        u.GetDC.restype = H
        u.ReleaseDC.argtypes = [wt.HWND, H]
        u.PostMessageW.argtypes = [wt.HWND, wt.UINT, ctypes.c_size_t, ctypes.c_ssize_t]
        u.IsWindow.argtypes = [wt.HWND]
        u.SetForegroundWindow.argtypes = [wt.HWND]
        u.GetForegroundWindow.restype = wt.HWND
        u.GetGUIThreadInfo.argtypes = [wt.DWORD, ctypes.c_void_p]
        g.CreateCompatibleDC.argtypes = [H]
        g.CreateCompatibleDC.restype = H
        g.CreateCompatibleBitmap.argtypes = [H, ctypes.c_int, ctypes.c_int]
        g.CreateCompatibleBitmap.restype = H
        g.SelectObject.argtypes = [H, H]
        g.SelectObject.restype = H
        g.DeleteObject.argtypes = [H]
        g.DeleteDC.argtypes = [H]
        g.GetDIBits.argtypes = [H, H, wt.UINT, wt.UINT, ctypes.c_void_p, ctypes.c_void_p, wt.UINT]
        g.BitBlt.argtypes = [H, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, H, ctypes.c_int, ctypes.c_int, wt.DWORD]
        self.psapi.EnumProcessModulesEx.argtypes = [H, ctypes.c_void_p, wt.DWORD, ctypes.POINTER(wt.DWORD), wt.DWORD]
        self.psapi.GetModuleFileNameExW.argtypes = [H, H, wt.LPWSTR, wt.DWORD]
        k.GetSystemDirectoryW.argtypes = [wt.LPWSTR, wt.UINT]

    label = ""

    def work_area(self):
        """What B-04 W8 fits the client into: the primary monitor's work area less the frame."""
        a, f = self.wt.RECT(), self.wt.RECT(0, 0, 0, 0)
        if not self.u.SystemParametersInfoW(0x30, 0, self.ct.byref(a), 0):  # SPI_GETWORKAREA
            return None
        self.u.AdjustWindowRect(self.ct.byref(f), 0xCF0000, False)
        return (a.right - a.left) - (f.right - f.left), (a.bottom - a.top) - (f.bottom - f.top)

    def scale(self, w, ht):
        """B-04 W8: the largest scale of 1 to 4 with a client at most 1280 wide that the work area holds.
        The runtime decides; this predicts it, and compare() then checks the window's real client size."""
        s = 1280 // w
        room = self.work_area()
        if room is not None:
            s = min(s, int(room[0] / w), int(room[1] / ht))  # C's division: towards zero
        return max(1, min(4, s))

    def key(self, h, code, down):
        vk = next(v for v, c in key_table() if c == code)
        self.post(h, 0x100 if down else 0x101, vk, 1 if down else 0xC0000001)

    def repeat(self, h, code):
        vk = next(v for v, c in key_table() if c == code)
        self.post(h, 0x100, vk, 0x40000001)  # bit 30: an auto-repeat

    def unknown_key(self, h, down):
        self.post(h, 0x100 if down else 0x101, 0xBA, 1 if down else 0xC0000001)

    def focus_lost(self, h):
        self.post(h, 0x8)

    def close_request(self, h):
        self.post(h, 0x10)

    def is_window(self, h):
        return bool(self.u.IsWindow(h))

    def stopped(self, h):
        """The window is gone after its process ended."""
        return not self.is_window(h)

    def find(self, pid, title=None):
        out = []

        def cb(h, _):
            p = self.wt.DWORD()
            self.u.GetWindowThreadProcessId(h, self.ct.byref(p))
            if p.value == pid:
                b = self.ct.create_unicode_buffer(64)
                self.u.GetClassNameW(h, b, 64)
                if b.value == "BagLangWindow":
                    out.append(h)
            return True
        self.u.EnumWindows(self.enum_proc(cb), 0)
        return out[0] if out else None

    def title(self, h):
        b = self.ct.create_unicode_buffer(256)
        self.u.GetWindowTextW(h, b, 256)
        return b.value

    def client_size(self, h):
        r = self.wt.RECT()
        self.u.GetClientRect(h, self.ct.byref(r))
        return r.right, r.bottom

    def read_client(self, h):
        """The client area as a list of 0x00RRGGBB, rows top-down, with its size."""
        w, ht = self.client_size(h)
        dc = self.u.GetDC(h)
        mem = self.g.CreateCompatibleDC(dc)
        bmp = self.g.CreateCompatibleBitmap(dc, w, ht)
        old = self.g.SelectObject(mem, bmp)
        copied = self.g.BitBlt(mem, 0, 0, w, ht, dc, 0, 0, 0xCC0020)  # SRCCOPY
        info = struct.pack("<IiiHHIIiiII", 40, w, -ht, 1, 32, 0, 0, 0, 0, 0, 0)
        buf = self.ct.create_string_buffer(4 * w * ht)
        self.g.SelectObject(mem, old)
        got = self.g.GetDIBits(mem, bmp, 0, ht, buf, info, 0)
        self.g.DeleteObject(bmp)
        self.g.DeleteDC(mem)
        self.u.ReleaseDC(h, dc)
        if not copied or got != ht:
            return w, ht, None
        return w, ht, [v & 0xFFFFFF for v in struct.unpack(f"<{w * ht}I", buf.raw)]

    def post(self, h, msg, wp=0, lp=0):
        return self.u.PostMessageW(h, msg, wp, lp)

    def in_modal(self, h):
        """The window's thread is in a modal move or size loop (GUI_INMOVESIZE)."""
        info = self.ct.create_string_buffer(72)
        struct.pack_into("<I", info, 0, 72)
        tid = self.u.GetWindowThreadProcessId(h, None)
        return bool(self.u.GetGUIThreadInfo(tid, info)) and bool(struct.unpack_from("<I", info, 4)[0] & 2)

    def to_front(self, h, wait=0.5):
        """#186: True only when h really owns the foreground. SetForegroundWindow can be refused (the foreground
        lock: another program holds it, or this process has no right to change it); its result was not checked
        before, so a refusal looked like a loop that would not end."""
        asked = bool(self.u.SetForegroundWindow(h))
        end = time.monotonic() + wait
        while True:
            if self.u.GetForegroundWindow() == h:
                return True
            if not asked or time.monotonic() >= end:
                return False
            time.sleep(0.01)

    def foreground_owner(self):
        """(hwnd, pid, image name) of the foreground window, for a refusal's record."""
        import modal_trace
        fg = self.u.GetForegroundWindow()
        pid = self.wt.DWORD()
        if fg:
            self.u.GetWindowThreadProcessId(fg, self.ct.byref(pid))
        return fg or 0, pid.value, modal_trace.proc_name(fg) if fg else None

    def modules(self, handle):
        arr = (self.wt.HMODULE * 512)()
        need = self.wt.DWORD()
        if not self.psapi.EnumProcessModulesEx(handle, arr, self.ct.sizeof(arr), self.ct.byref(need), 3):
            return None
        out = []
        for m in arr[:need.value // self.ct.sizeof(self.wt.HMODULE)]:
            b = self.ct.create_unicode_buffer(1024)
            self.psapi.GetModuleFileNameExW(handle, m, b, 1024)
            out.append(b.value)
        return out

    def system_dir(self):
        b = self.ct.create_unicode_buffer(512)
        self.k.GetSystemDirectoryW(b, 512)
        return b.value.lower()


class X11Host:
    """The same interface over tools/io/x11client.py. `real_keys` only on a private server."""

    def __init__(self, display, cookie, label, real_keys):
        import x11client
        self.x = x11client.X11(display, cookie)
        self.label, self.real_keys = label, real_keys
        self.XError = x11client.XError

    def scale(self, w, ht):
        return 1  # B-05 decision X3: the frame's own size

    def find(self, pid, title=None):
        want = (title or b"")
        try:
            for w in self.x.tree():
                try:
                    if self.x.prop(w, "WM_PROTOCOLS") is None:
                        continue
                    name = self.x.prop(w, "_NET_WM_NAME")
                    if name is not None and name[1] == want:
                        return w
                    if name is None and not want:
                        return w
                except self.XError:
                    continue
        except self.XError:
            pass
        return None

    def title(self, h):
        p = self.x.prop(h, "_NET_WM_NAME")
        return p[1].decode("utf-8") if p else None

    def client_size(self, h):
        return self.x.geometry(h)

    def read_client(self, h):
        w, ht = self.x.geometry(h)
        try:
            return w, ht, self.x.image(h, w, ht)
        except self.XError:
            return w, ht, None  # not viewable yet

    def code_of(self, code):
        syms = {37: 0x20, 38: 0xFF0D, 39: 0xFF1B, 40: 0xFF09, 41: 0xFF08, 42: 0xFF51, 43: 0xFF53, 44: 0xFF52, 45: 0xFF54,
                46: 0xFFE1, 47: 0xFFE3, 48: 0xFFE9}
        if code <= 26:
            sym = 0x60 + code
        elif code <= 36:
            sym = 0x30 + code - 27
        elif code >= 49:
            sym = 0xFFBE + code - 49
        else:
            sym = syms[code]
        return self.x.keymap()[sym]

    def key(self, h, code, down):
        self.x.key_event(h, 2 if down else 3, self.code_of(code))

    def repeat(self, h, code):
        k = self.code_of(code)
        self.x.key_event(h, 2, k)                # a press of a key already down
        self.x.time += 1
        self.x.key_event(h, 3, k, self.x.time)   # a release and a press with one time stamp
        self.x.key_event(h, 2, k, self.x.time)

    def unknown_key(self, h, down):
        known = self.x.keymap()
        self.x.key_event(h, 2 if down else 3, known[0x2C])  # comma: outside the Key set

    def focus_lost(self, h):
        self.x.focus_out(h)

    def close_request(self, h):
        self.x.close_request(h)

    def is_window(self, h):
        try:
            self.x.geometry(h)
            return True
        except self.XError:
            return False

    def stopped(self, h):
        end = time.monotonic() + 3.0  # the server cleans up asynchronously
        while time.monotonic() < end:
            if not self.is_window(h):
                return True
            time.sleep(0.02)
        return False


class Peer:
    """A running wincheck: its stdout lines arrive on a queue, FOCUS_LOST lines apart."""

    def __init__(self, argv, data):
        self.title = data[13:] if data[:1] == b"w" else None
        self.p = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.lines = queuelib.Queue()
        self.focus = 0
        self.err = []
        threading.Thread(target=self.pump, daemon=True).start()
        threading.Thread(target=lambda: self.err.extend(self.p.stderr.read().decode(errors="replace").splitlines()), daemon=True).start()
        self.p.stdin.write(data)
        self.p.stdin.flush()

    def pump(self):
        for raw in self.p.stdout:
            line = raw.decode(errors="replace").strip()
            if line == "E 3 0":
                self.focus += 1
            else:
                self.lines.put(line)
        self.lines.put(None)

    def expect(self, want, timeout=TIMEOUT):
        """The next lines must be exactly `want`; returns a problem or None."""
        got = []
        end = time.monotonic() + timeout
        while len(got) < len(want):
            try:
                line = self.lines.get(timeout=max(0.01, end - time.monotonic()))
            except queuelib.Empty:
                return f"timeout after {got[-3:]}, expected {want[len(got)]!r}"
            if line is None:
                return f"stdout ended after {got[-3:]}, expected {want[len(got)]!r} (exit {self.p.poll()})"
            got.append(line)
            if line != want[len(got) - 1]:
                return f"line {len(got)}: {line!r}, expected {want[len(got) - 1]!r}"
        return None

    def wait_window(self, api, title=None):
        end = time.monotonic() + TIMEOUT
        title = title if title is not None else self.title
        while time.monotonic() < end:
            h = api.find(self.p.pid, title)
            if h:
                return h
            time.sleep(0.02)
        return None

    def finish(self):
        try:
            self.p.wait(timeout=TIMEOUT)
        except subprocess.TimeoutExpired:
            self.p.kill()
            self.p.wait()
            return None
        time.sleep(0.05)  # the stderr reader
        return self.p.returncode

    def kill(self):
        if self.p.poll() is None:
            self.p.kill()
            self.p.wait()


def stream(w, h, title):
    return b"w" + struct.pack("<III", w, h, len(title)) + title


def compare(api, h, w, ht, n, scale):
    """Waits for the composited client area to show frame n: a problem, or None."""
    want = frame(w, ht, n)
    last = "no read"
    end = time.monotonic() + 3.0
    while time.monotonic() < end:
        cw, ch, px = api.read_client(h)
        if px is None:
            last = "BitBlt or GetDIBits failed"
        elif (cw, ch) != (w * scale, ht * scale):
            return f"client {cw}x{ch}, expected {w * scale}x{ht * scale}"
        else:
            bad = sum(1 for y in range(ch) for x in range(cw) if px[y * cw + x] != want[(y // scale) * w + x // scale])
            if bad == 0:
                return None
            at = next((x, y) for y in range(ch) for x in range(cw) if px[y * cw + x] != want[(y // scale) * w + x // scale])
            last = f"{bad} of {cw * ch} pixels differ, first at {at}: {px[at[1] * cw + at[0]]:06x}, expected {want[(at[1] // scale) * w + at[0] // scale]:06x}"
        time.sleep(0.05)
    return last


def pixels(api, name, argv):
    # 640 x 200 is more than one PutImage holds at the usual 262 140 bytes.
    # 320 x 400: on a work area under about 1640 pixels tall, the height, not the 1280 width, sets the scale (B-04 W8).
    for w, ht in ((64, 16), (320, 200), (320, 400), (640, 200), (640, 8), (1000, 4)):
        scale = api.scale(w, ht)
        peer = Peer(argv, stream(w, ht, b"bag-wincheck-pixels"))
        problems = []
        try:
            p = peer.expect(["F 0"])
            h = peer.wait_window(api) if not p else None
            if p or not h:
                row(name, f"pixels {w}x{ht}", "FAIL", p or "no window")
                continue
            p = compare(api, h, w, ht, 0, scale)
            if p:
                problems.append(f"frame 0: {p}")
            api.key(h, 37, True)
            p = peer.expect(["E 0 37", "F 1"])
            if p:
                problems.append(p)
            else:
                p = compare(api, h, w, ht, 1, scale)
                if p:
                    problems.append(f"frame 1: {p}")
            api.close_request(h)
            p = peer.expect(["E 2 0"])
            if p:
                problems.append(p)
            rc = peer.finish()
            if rc != 1 or not peer.err or peer.err[-1] != "return 1":
                problems.append(f"exit {rc}, stderr {peer.err[-1:]}: expected `return 1`, exit 1")
            if not api.stopped(h):
                problems.append("the window outlived the process")
            row(name, f"pixels {w}x{ht} scale {scale}", "FAIL" if problems else "PASS",
                "; ".join(problems) or f"{w * scale}x{ht * scale} client, frames 0 and 1 equal the formula at every pixel")
        finally:
            peer.kill()


def events(api, name, argv):
    peer = Peer(argv, stream(64, 16, b"bag-wincheck-events"))
    try:
        p = peer.expect(["F 0"])
        h = peer.wait_window(api) if not p else None
        if p or not h:
            row(name, "events", "FAIL", p or "no window")
            return
        want, n = [], 0
        for _, code in key_table():
            api.key(h, code, True)
            want.append(f"E 0 {code}")
            if code == 37:
                n += 1
                want.append(f"F {n}")
            api.key(h, code, False)
            want.append(f"E 1 {code}")
        p = peer.expect(want)
        row(name, "every key: down, up", "FAIL" if p else "PASS", p or f"{len(key_table())} keys, codes from the table here")
        api.key(h, 1, True)
        api.repeat(h, 1)
        api.key(h, 1, False)
        api.unknown_key(h, True)
        api.unknown_key(h, False)
        p = peer.expect(["E 0 1", "E 1 1", "E 0 0", "E 1 0"])
        row(name, "repeat, unknown key", "FAIL" if p else "PASS", p or "no event for a repeat; an unknown key is NONE")
        before = peer.focus
        api.focus_lost(h)
        api.key(h, 2, True)
        p = peer.expect(["E 0 2"])
        if not p and peer.focus <= before:
            p = "no FOCUS_LOST line"
        row(name, "focus lost", "FAIL" if p else "PASS", p or "focus lost gives FOCUS_LOST, in order")
        api.close_request(h)
        p = peer.expect(["E 2 0"])
        row(name, "close request", "FAIL" if p else "PASS", p or "a close request is CLOSE_REQUESTED; the program closed the window")
        rc = peer.finish()
        row(name, "return after close", "PASS" if rc == 1 else "FAIL", f"exit {rc}, stderr {peer.err[-1:]}")
    finally:
        peer.kill()


def real_keys(api, name, argv):
    """XTEST: the server's own key path on a private server, focus set by this client."""
    peer = Peer(argv, stream(64, 16, b"bag-wincheck-xtest"))
    try:
        p = peer.expect(["F 0"])
        h = peer.wait_window(api) if not p else None
        if p or not h:
            row(name, "real key path (XTEST)", "FAIL", p or "no window")
            return
        time.sleep(0.1)  # the map reaches the server's focus rules
        api.x.set_focus(h)
        api.x.sync()
        k = api.code_of(1)
        api.x.fake_key(k, True)
        time.sleep(0.8)      # long enough for the server's own auto-repeat, if it has one
        api.x.fake_key(k, False)
        p = peer.expect(["E 0 1", "E 1 1"])
        api.close_request(h)
        q = peer.expect(["E 2 0"]) if not p else None
        peer.finish()
        row(name, "real key path (XTEST)", "FAIL" if p or q else "PASS", p or q or "held 0.8 s: one press, one release")
    finally:
        peer.kill()


def titles(api, name, argv):
    for label, raw in (("utf-8", "Bäg-Wïn ✓".encode("utf-8")), ("empty", b"")):
        peer = Peer(argv, stream(64, 16, raw))
        try:
            p = peer.expect(["F 0"])
            h = peer.wait_window(api) if not p else None
            got = api.title(h) if h else None
            ok = got == raw.decode("utf-8")
            row(name, f"title {label}", "PASS" if ok else "FAIL", p or ascii(got))
            if h:
                api.close_request(h)
            peer.expect(["E 2 0"])
            peer.finish()
        finally:
            peer.kill()


def queue(api, name, argv):
    peer = Peer(argv, b"q")
    try:
        p = peer.expect(["O"])
        h = peer.wait_window(api, b"bag-wincheck-queue") if not p else None
        if p or not h:
            row(name, "queue", "FAIL", p or "no window")
            return
        table = key_table()
        want = []
        for k in range(150):
            _, code = table[k % len(table)]
            api.key(h, code, True)
            api.key(h, code, False)
            want += [f"E 0 {code}", f"E 1 {code}"]
        if hasattr(api, "x"):
            api.x.sync()
        peer.p.stdin.write(b"g")
        peer.p.stdin.flush()
        # A focus change from the desktop's window manager also takes a place in the queue.
        got = []
        p = None
        while not p and (not got or not got[-1].startswith("N ")):
            try:
                line = peer.lines.get(timeout=TIMEOUT)
            except queuelib.Empty:
                p = f"timeout after {got[-3:]}"
                break
            if line is None:
                p = f"stdout ended after {got[-3:]}"
                break
            got.append(line)
        if not p:
            keys = 256 - peer.focus
            if got != want[:keys] + ["N 256"]:
                p = f"{len(got)} lines, {peer.focus} focus events; first difference at " + \
                    str(next((k for k, (x, y) in enumerate(zip(got, want[:keys] + ['N 256'])) if x != y), "the end"))
        if not p:
            peer.finish()
        row(name, "queue limit and order", "FAIL" if p else "PASS", p or "300 events while blocked: the first 256, in order, in polls of 5")
    finally:
        peer.kill()


def exit4(api, name, argv):
    """Exit 4 needs the read end of stdout closed, so this peer's stdout is a pipe read here, not by a thread."""
    r, w = os.pipe()
    p = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=w, stderr=subprocess.PIPE)
    os.close(w)
    watchdog = threading.Timer(TIMEOUT, p.kill)
    watchdog.start()
    try:
        p.stdin.write(b"x")
        p.stdin.flush()
        seen = os.read(r, 16)
        h = None
        end = time.monotonic() + TIMEOUT
        while not h and time.monotonic() < end:
            h = api.find(p.pid, b"bag-wincheck-lifecycle")
        if seen != b"O\n" or not h:
            row(name, "window open at exit-4", "FAIL", f"saw {seen!r}, window {h}")
            return
        os.close(r)
        r = None
        p.stdin.write(b"g")
        p.stdin.flush()
        err = p.stderr.read().decode(errors="replace")
        rc = p.wait()
        problems = []
        if rc != 4:
            problems.append(f"exit {rc}, expected 4")
        if "cannot write output" not in err:
            problems.append(f"stderr {err[-80:]!r}")
        if not api.stopped(h):
            problems.append("window still there")
        row(name, "window open at exit-4", "FAIL" if problems else "PASS", "; ".join(problems) or "exit 4, 'cannot write output', window gone")
    finally:
        watchdog.cancel()
        if r is not None:
            os.close(r)
        if p.poll() is None:
            p.kill()
            p.wait()


def lifecycle(api, name, argv):
    exit4(api, name, argv)
    for how, want_rc, label, want_err in ((b"r", 1, "return", "return 7"), (b"t", 3, "trap", "trap DIV_ZERO")):
        peer = Peer(argv, how)
        try:
            p = peer.expect(["O"])
            h = peer.wait_window(api, b"bag-wincheck-lifecycle") if not p else None
            if p or not h:
                row(name, f"window open at {label}", "FAIL", p or "no window")
                continue
            peer.p.stdin.write(b"g")
            peer.p.stdin.flush()
            rc = peer.finish()
            problems = []
            if rc != want_rc:
                problems.append(f"exit {rc}, expected {want_rc}")
            if not any(want_err in l for l in peer.err):
                problems.append(f"stderr {peer.err[-2:]}, expected {want_err!r}")
            if not api.stopped(h):
                problems.append("window still there")
            row(name, f"window open at {label}", "FAIL" if problems else "PASS", "; ".join(problems) or f"exit {rc}, {want_err!r}, window gone")
        except OSError as exc:
            row(name, f"window open at {label}", "FAIL", f"harness: {exc}")
        finally:
            peer.kill()


class Timed(Peer):
    """A running wincheck, mode m: the arrival time of every "T n" line, and the other lines on the queue."""

    def __init__(self, argv):
        self.ticks = []
        super().__init__(argv, b"m")

    def pump(self):
        for raw in self.p.stdout:
            line = raw.decode(errors="replace").strip()
            if line.startswith("T "):
                self.ticks.append(time.monotonic())
            elif line == "E 3 0":
                self.focus += 1
            else:
                self.lines.put(line)
        self.lines.put(None)

    def since(self, t0):
        """How many ticks came after t0, and the longest wait between them (from t0 to now)."""
        at = [t0] + [t for t in list(self.ticks) if t > t0] + [time.monotonic()]
        return len(at) - 2, max(b - a for a, b in zip(at, at[1:]))


MODAL_SECONDS = 1.5
MODAL_MIN_TICKS = 30      # one poll per timer tick or better: about 60 per second at 15.6 ms
MODAL_MAX_GAP = 0.25


def enter_modal(api, peer, h, command):
    """Posts the system command, returns True once Windows reports its modal loop."""
    api.to_front(h)
    api.post(h, 0x112, command)
    end = time.monotonic() + 3.0
    while time.monotonic() < end:
        if api.in_modal(h):
            return True
        time.sleep(0.01)
    return False


MODAL_ATTEMPTS = 3


def modal_watch():
    """Q2-04: WinEvents from every process, so that a loop ended by another program can be told from one
    the program ended. tools/io/modal_trace.py holds the hooks and the evidence for why this is needed."""
    import modal_trace
    hooks = modal_trace.Hooks()
    hooks.start()
    hooks.ready.wait(5)
    return hooks


def interrupted_by(api, events, h, pid):
    """The process whose window took the foreground just before the loop of h ended, or None.
    Only another process's window counts: a program that activates a window of its own is not excused."""
    import modal_trace
    ends = [e for e in events if e["ev"] == "MOVESIZEEND" and e["hwnd"] == h]
    if not ends:
        return None
    t = ends[0]["t"]
    for e in events:
        if e["ev"] == "FOREGROUND" and t - 100 <= e["t"] <= t + 5 and e["hwnd"] != h:
            owner = api.wt.DWORD()
            api.u.GetWindowThreadProcessId(e["hwnd"], api.ct.byref(owner))
            if owner.value != pid:
                return e.get("proc") or f"pid {owner.value}"
    # Q2: physical input also ends a keyboard move or size loop (a click, Enter, Escape). This test injects no input
    # (it posts messages), so a mouse button or key the low-level hooks saw without the injected flag is a person's.
    for e in events:
        if e["src"] in ("mouse", "key") and not e.get("injected") and t - 150 <= e["t"] <= t + 5 and e["ev"] != "MOUSEMOVE":
            return f"physical input ({e['src']} {e['ev']}{' vk ' + str(e['vk']) if 'vk' in e else ''})"
    return None


def events_before_end(events, h, n=6):
    """For an unexplained early end: the last events before the loop of h ended, as evidence."""
    ends = [e for e in events if e["ev"] == "MOVESIZEEND" and e["hwnd"] == h]
    t = ends[0]["t"] if ends else (events[-1]["t"] if events else 0)
    near = [e for e in events if e["t"] <= t + 5][-n:]
    return "; ".join(f"{e['src']}:{e['ev']}{'(injected)' if e.get('injected') else ''}@{e['t'] - t:+.0f}ms{':' + str(e['proc']) if e.get('proc') else ''}" for e in near) or "no events"


def steal_foreground(argv):
    """Another program's window, which takes the foreground: the control for interrupted_by."""
    import ctypes
    ctypes.WinDLL("user32").AllowSetForegroundWindow(0xFFFFFFFF)
    other = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    other.stdin.write(b"m")
    other.stdin.flush()
    return other


# #186: the control's handshake. The other program's window must exist and really own the foreground before the
# loop's end is judged. ENVIRONMENT marks a row whose experiment could not be carried out on this desktop; it is a
# FAIL (never a PASS, never a mutant's kill: tools/io/window_mutants.py), with the evidence of why.
ENVIRONMENT = "ENVIRONMENT:"
CONTROL_ATTEMPTS = 3          # a new attempt only after a refusal that Windows itself reported
HELPER_WINDOW_SECONDS = 5.0   # was 0.8 s: for the other process to start and open its window
LOOP_END_SECONDS = 1.0        # once the other window owns the foreground, the loop must end within this


def modal(api, name, argv):
    hooks = modal_watch()
    try:
        for label, command in (("move", 0xF010), ("size", 0xF000)):
            excuses = []
            for attempt in range(MODAL_ATTEMPTS):
                done = modal_once(api, name, argv, label, command, hooks, excuses, last=attempt == MODAL_ATTEMPTS - 1)
                if done:
                    break
        modal_control(api, name, argv, hooks)
    finally:
        hooks.stop()
    modal_close_inside(api, name, argv)


def modal_once(api, name, argv, label, command, hooks, excuses, last):
    """One attempt. Returns False, recording nothing, if another program ended the loop and attempts remain."""
    peer = Timed(argv)
    try:
        problem = peer.expect(["O"])
        h = peer.wait_window(api, "bag-wincheck-modal") if not problem else None
        if problem or not h:
            row(name, f"modal {label}", "FAIL", problem or "no window")
            return True
        hooks.take()
        if not enter_modal(api, peer, h, command):
            row(name, f"modal {label}", "FAIL", "Windows did not report the modal loop")
            return True
        t0 = time.monotonic()
        time.sleep(MODAL_SECONDS)
        count, gap = peer.since(t0)
        still = api.in_modal(h)
        detail = f"{count} polls in {MODAL_SECONDS} s inside the loop, longest wait {gap * 1000:.0f} ms"
        unexplained = ""
        if not still:
            events = hooks.take()
            by = interrupted_by(api, events, h, peer.p.pid)
            if not by:
                unexplained = f"; events before the end: {events_before_end(events, h)}"
            if by:
                excuses.append(by)
                if not last:
                    return False
                row(name, f"modal {label}: program goes on", "FAIL",
                    f"{detail}; every one of {MODAL_ATTEMPTS} attempts was ended from outside the program: {', '.join(excuses)}. "
                    "Rerun on a desktop nobody else uses")
                return True
        good = still and count >= MODAL_MIN_TICKS and gap <= MODAL_MAX_GAP
        note = f"; {len(excuses)} earlier attempt(s) ended from outside the program ({', '.join(excuses)}), not counted" if excuses else ""
        row(name, f"modal {label}: program goes on", "PASS" if good else "FAIL",
            detail + ("" if still else ", the loop ended early, with no foreground change or physical input to explain it") + unexplained + note)
        focus = peer.focus
        api.focus_lost(h)
        end = time.monotonic() + 2.0
        while peer.focus == focus and time.monotonic() < end:
            time.sleep(0.01)
        row(name, f"modal {label}: focus event", "PASS" if peer.focus > focus else "FAIL", "FOCUS_LOST arrived inside the loop" if peer.focus > focus else "no FOCUS_LOST in 2 s")
        if api.in_modal(h):
            api.post(h, 0x100, 0x1B, 1)   # Escape ends the loop, and the window is back where it was. Not after: it would be a key
        end = time.monotonic() + 2.0
        while api.in_modal(h) and time.monotonic() < end:
            time.sleep(0.01)
        left = not api.in_modal(h)
        api.key(h, 37, True)
        problem = peer.expect(["E 0 37"], timeout=2.0)
        row(name, f"modal {label}: after the loop", "PASS" if left and not problem else "FAIL",
            "the loop ended, then a key arrived" if left and not problem else f"left {left}: {problem}")
        api.close_request(h)
        problem = peer.expect(["E 2 0", "C"], timeout=5.0)
        status = peer.finish()
        row(name, f"modal {label}: close", "PASS" if not problem and status == 0 else "FAIL", f"exit {status}" if not problem else problem)
        return True
    finally:
        peer.kill()


def modal_control(api, name, argv, hooks):
    """The control: another program's window takes the foreground inside the loop. The loop must end,
    the program must still have polled, and interrupted_by must name the other program, or the
    excuse above could not be trusted.

    #186: an attempt ends in one of: PASS; Windows refusing this harness the foreground, which it observes
    (the experiment was not made: a new attempt, up to CONTROL_ATTEMPTS, then an ENVIRONMENT FAIL); physical
    input during the attempt (an ENVIRONMENT FAIL); or a functional FAIL: the other window owned the foreground
    and the loop did not end, the loop ended and nothing was attributed, or the program stopped polling."""
    refusals = []
    for _ in range(CONTROL_ATTEMPTS):
        refused = modal_control_once(api, name, argv, hooks)
        if refused is None:
            return
        refusals.append(refused)
    row(name, "modal: an interruption is recognised", "FAIL",
        f"{ENVIRONMENT} the experiment could not be made in {CONTROL_ATTEMPTS} attempts: {'; '.join(refusals)}. "
        "Rerun on a desktop nobody else uses, with the harness started from the program in the foreground")


def modal_control_once(api, name, argv, hooks):
    """One attempt. Records a row and returns None, or returns why Windows did not let the attempt be made."""
    label = "modal: an interruption is recognised"
    peer = Timed(argv)
    other = None
    try:
        problem = peer.expect(["O"])
        h = peer.wait_window(api, "bag-wincheck-modal") if not problem else None
        if problem or not h:
            row(name, label, "FAIL", problem or "no window")
            return None
        hooks.take()
        if not enter_modal(api, peer, h, 0xF010):
            row(name, label, "FAIL", "Windows did not report the modal loop")
            return None
        t0 = time.monotonic()
        time.sleep(0.5)
        other = steal_foreground(argv)
        oh, end = None, time.monotonic() + HELPER_WINDOW_SECONDS
        while not oh and time.monotonic() < end:
            oh = api.find(other.pid)
            if not oh:
                time.sleep(0.02)
        if not oh:
            row(name, label, "FAIL", f"the other program opened no window in {HELPER_WINDOW_SECONDS} s (exit {other.poll()})")
            return None
        # A new process may be refused the foreground (the foreground lock), so this harness, which put the
        # Bag window in front, puts the other program's window in front too, and confirms that it is there.
        if not (api.u.GetForegroundWindow() == oh or api.to_front(oh)):
            _, fpid, fname = api.foreground_owner()
            events = hooks.take()
            phys = sum(1 for e in events if e["src"] in ("mouse", "key") and not e.get("injected") and e["ev"] != "MOUSEMOVE")
            return (f"Windows refused the foreground to the other program's window (the foreground is {fname or 'none'}, "
                    f"pid {fpid}; loop still running {api.in_modal(h)}; {phys} physical input event(s))")
        t1 = time.monotonic()
        while api.in_modal(h) and time.monotonic() < t1 + LOOP_END_SECONDS:
            time.sleep(0.01)
        time.sleep(max(0.2, t0 + MODAL_SECONDS - time.monotonic()))  # the end's WinEvents; polls counted over 1.5 s as before
        count, _ = peer.since(t0)
        still = api.in_modal(h)
        events = hooks.take()
        by = interrupted_by(api, events, h, peer.p.pid)
        phys = [e for e in events if e["src"] in ("mouse", "key") and not e.get("injected") and e["ev"] != "MOUSEMOVE"]
        detail = f"loop ended {not still}, attributed to {by}, {count} polls in {time.monotonic() - t0:.1f} s"
        if not still and by is not None and count >= MODAL_MIN_TICKS:
            row(name, label, "PASS", detail + "; the other window owned the foreground")
        elif phys:
            row(name, label, "FAIL", f"{ENVIRONMENT} {detail}; physical input during the attempt: {events_before_end(events, h)}")
        elif count < MODAL_MIN_TICKS:
            row(name, label, "FAIL", f"{detail}: the program stopped polling inside the loop")
        elif still:
            row(name, label, "FAIL", f"{detail}: the other program's window owned the foreground and the loop did not end")
        else:
            row(name, label, "FAIL", f"{detail}: the loop ended and no other program's foreground was seen; "
                f"events before the end: {events_before_end(events, h)}")
        api.close_request(h)
        peer.expect(["E 2 0", "C"], timeout=5.0)
        peer.finish()
        return None
    finally:
        if other is not None:
            other.kill()
        peer.kill()


def modal_close_inside(api, name, argv):
    # The program ends the window while the loop is running.
    peer = Timed(argv)
    try:
        problem = peer.expect(["O"])
        h = peer.wait_window(api, "bag-wincheck-modal") if not problem else None
        if problem or not h or not enter_modal(api, peer, h, 0xF010):
            row(name, "modal: close inside the loop", "FAIL", problem or "no modal loop")
            return
        api.close_request(h)
        problem = peer.expect(["E 2 0", "C"], timeout=5.0)
        status = peer.finish()
        good = not problem and status == 0 and not api.is_window(h)
        row(name, "modal: close inside the loop", "PASS" if good else "FAIL", f"exit {status}, window gone" if good else f"{problem}, exit {status}")
    finally:
        peer.kill()


def module_list(api, argv):
    peer = Peer(argv, stream(64, 16, b"bag-wincheck-modules"))
    try:
        p = peer.expect(["F 0"])
        h = peer.wait_window(api) if not p else None
        mods = api.modules(int(peer.p._handle)) if h else None
        if mods is None:
            row("native", "loaded modules", "FAIL", p or "not read")
            return
        sysd = api.system_dir()
        names = sorted(os.path.basename(m).lower() for m in mods[1:])
        outside = [m for m in mods[1:] if not m.lower().startswith(sysd) and "\\winsxs\\" not in m.lower()]
        row("native", "loaded modules", "FAIL" if outside else "PASS",
            f"{len(names)} modules, none outside the system directory: {', '.join(names)}" if not outside else f"outside: {outside}")
        api.close_request(h)
        peer.expect(["E 2 0"])
        peer.finish()
    finally:
        peer.kill()


def probe_open(argv, env, preexec_fn=None):
    """The result of wincheck's `open` probe with this environment."""
    r = subprocess.run(argv, input=b"e", capture_output=True, timeout=60, env=env, preexec_fn=preexec_fn)
    for line in r.stdout.decode(errors="replace").splitlines():
        if line.startswith("P open "):
            return int(line.split()[2])
    return f"no probe (exit {r.returncode})"


# The fake peer, passed to Python as text (-c). It can run as `nobody`, who cannot read a checkout below a private
# home directory; started from this file it never ran there, and the check was silently NOT RUN (REL-08).
# It listens on Linux's abstract X11 name, prints its own UID, and prints every byte the first client sends.
ABSTRACT_LISTENER = """
import os, socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(8.0)
s.bind("\\0/tmp/.X11-unix/X" + sys.argv[1])
s.listen(1)
print("READY", os.geteuid(), flush=True)
conn, _ = s.accept()
with conn:
    conn.settimeout(3.0)
    try:
        data = conn.recv(4096)
    except TimeoutError:
        data = b"<timeout>"
    print("DATA " + data.hex(), flush=True)
s.close()
"""


def _start_abstract_listener(display, foreign_uid):
    """Run a fake abstract peer, optionally as a different UID: (process, "", its UID) or (None, result, reason).

    The result is NOT RUN only where this host has no second account to use; a peer that should have started and did
    not, or that runs as the wrong user, is a FAIL: the check was not made, and nothing about the host explains it."""
    import pwd, select, shutil
    argv = [sys.executable, "-I", "-c", ABSTRACT_LISTENER, str(display)]
    preexec_fn = None
    if foreign_uid and os.geteuid() == 0:
        try:
            nobody = pwd.getpwnam("nobody")
        except KeyError:
            return None, "NOT RUN", "no unprivileged 'nobody' account is available"
        if nobody.pw_uid == os.geteuid():
            return None, "NOT RUN", "the current process already runs as 'nobody'"

        def drop_to_nobody():
            os.setgroups([])
            os.setgid(nobody.pw_gid)
            os.setuid(nobody.pw_uid)

        preexec_fn = drop_to_nobody
    elif foreign_uid:
        sudo = shutil.which("sudo")
        if not sudo or subprocess.run([sudo, "-n", "-u", "nobody", "true"], capture_output=True).returncode != 0:
            return None, "NOT RUN", "cannot start a different-UID peer (sudo -n -u nobody is unavailable)"
        argv = [sudo, "-n", "-u", "nobody", "--", *argv]
    try:
        proc = subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1,
                                cwd="/", preexec_fn=preexec_fn)
    except (OSError, subprocess.SubprocessError) as exc:
        return None, "FAIL", f"cannot start the fake peer: {exc}"
    ready, _, _ = select.select([proc.stdout], [], [], 8.0)
    said = proc.stdout.readline().split() if ready else []
    if len(said) != 2 or said[0] != "READY" or (int(said[1]) != os.geteuid()) != foreign_uid:
        if said:
            proc.kill()
        try:
            out, err = proc.communicate(timeout=2)
        except subprocess.TimeoutExpired:
            proc.kill()
            out, err = proc.communicate()
        return None, "FAIL", f"fake listener did not start as asked: {' '.join(said)} {(out + err).strip()[-240:]}"
    return proc, "", int(said[1])


def _abstract_peer_probe(impl, argv, work, label, foreign_uid, client_preexec_fn=None):
    """An abstract peer rejected by policy must receive no X11 setup bytes."""
    if os.name != "posix" or not hasattr(os, "geteuid"):
        row(impl[0], label, "NOT RUN", "Linux AF_UNIX credentials are unavailable")
        return
    import socket
    display = None
    for candidate in range(DISPLAY_GUARD, DISPLAY_GUARD + 64):
        if pathlib.Path(f"/tmp/.X11-unix/X{candidate}").exists():
            continue
        probe = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            probe.bind(f"\0/tmp/.X11-unix/X{candidate}")
            display = candidate
            break
        except OSError:
            pass
        finally:
            probe.close()
    if display is None:
        row(impl[0], label, "NOT RUN", "no unused abstract display name is available")
        return
    proc, result, peer = _start_abstract_listener(display, foreign_uid)
    if proc is None:
        row(impl[0], label, result, peer)
        return
    import x11client
    cookie = bytes(range(16))
    auth = work / "Xauthority-untrusted-abstract"
    auth.write_bytes(x11client.authority_entry(256, b"x", str(display).encode(), cookie))
    auth.chmod(0o600)
    env = {k: v for k, v in os.environ.items() if k not in ("DISPLAY", "XAUTHORITY", "HOME")}
    env.update({"DISPLAY": f":{display}", "XAUTHORITY": str(auth)})
    try:
        got = probe_open(argv, env, client_preexec_fn)
        try:
            out, err = proc.communicate(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            out, err = proc.communicate()
            row(impl[0], label, "FAIL", f"listener timed out; open {got}")
            return
        data = next((line[5:] for line in out.splitlines() if line.startswith("DATA ")), None)
        received = bytes.fromhex(data) if data is not None and data != "3c74696d656f75743e" else None
        ok = got == -2 and received == b""
        detail = f"open {got}; listener received {len(received) if received is not None else 'unknown'} bytes" \
                 f"; peer uid {peer}, own uid {os.geteuid()}"
        if err.strip():
            detail += f"; listener stderr: {err.strip()[-160:]}"
        row(impl[0], label, "PASS" if ok else "FAIL", detail)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.communicate()


def untrusted_abstract_peer(impl, argv, work):
    """A foreign-UID abstract listener must be rejected before any setup bytes arrive."""
    _abstract_peer_probe(impl, argv, work, "untrusted abstract peer", True)


def _deny_getsockopt_seccomp():
    """Return a pre-exec hook that makes Linux SO_PEERCRED unavailable, or None."""
    import ctypes, errno, platform
    nr = {"x86_64": 55, "amd64": 55, "aarch64": 209, "arm64": 209}.get(platform.machine().lower())
    if nr is None:
        return None

    class SockFilter(ctypes.Structure):
        _fields_ = [("code", ctypes.c_ushort), ("jt", ctypes.c_ubyte),
                    ("jf", ctypes.c_ubyte), ("k", ctypes.c_uint)]

    class SockFprog(ctypes.Structure):
        _fields_ = [("len", ctypes.c_ushort), ("filter", ctypes.POINTER(SockFilter))]

    instructions = (SockFilter * 4)(
        SockFilter(0x20, 0, 0, 0),                 # load seccomp_data.nr
        SockFilter(0x15, 0, 1, nr),                # if getsockopt, skip allow
        SockFilter(0x06, 0, 0, 0x00050000 | errno.EPERM),  # return EPERM
        SockFilter(0x06, 0, 0, 0x7FFF0000),        # allow all other syscalls
    )
    program = SockFprog(len(instructions), instructions)

    def install_filter():
        libc = ctypes.CDLL(None, use_errno=True)
        libc.prctl.argtypes = [ctypes.c_int, ctypes.c_ulong, ctypes.c_void_p,
                               ctypes.c_ulong, ctypes.c_ulong]
        libc.prctl.restype = ctypes.c_int
        if libc.prctl(38, 1, None, 0, 0) != 0:      # PR_SET_NO_NEW_PRIVS
            raise OSError(ctypes.get_errno(), "PR_SET_NO_NEW_PRIVS")
        if libc.prctl(22, 2, ctypes.byref(program), 0, 0) != 0:  # PR_SET_SECCOMP / FILTER
            raise OSError(ctypes.get_errno(), "PR_SET_SECCOMP")

    return install_filter


def unavailable_abstract_peer_credentials(impl, argv, work):
    """An otherwise trusted peer is rejected if SO_PEERCRED cannot be read."""
    if not sys.platform.startswith("linux"):
        row(impl[0], "unavailable abstract credentials", "NOT RUN", "Linux seccomp is unavailable")
        return
    filter_hook = _deny_getsockopt_seccomp()
    if filter_hook is None:
        row(impl[0], "unavailable abstract credentials", "NOT RUN", f"no SO_PEERCRED syscall number for {platform.machine()}")
        return
    _abstract_peer_probe(impl, argv, work, "unavailable abstract credentials", False, filter_hook)


def x11_access(impl, argv, work):
    """Who may connect, with a private server that demands a cookie."""
    import x11client
    name = impl[0]
    cookie = bytes(range(16))
    srv = x11client.Xvfb(DISPLAY_AUTH, work, cookie)
    try:
        path_socket = pathlib.Path(f"/tmp/.X11-unix/X{DISPLAY_AUTH}")
        abstract_only = False
        try:
            path_socket.unlink(missing_ok=True)
            abstract_only = not path_socket.exists()
        except OSError as exc:
            row(name, "Xvfb abstract route", "NOT RUN", f"could not remove pathname socket: {exc}")
        else:
            row(name, "Xvfb abstract route", "PASS" if abstract_only else "FAIL",
                "pathname socket removed; access probes use the abstract fallback" if abstract_only else
                "pathname socket still exists")
        base = {k: v for k, v in os.environ.items() if k not in ("DISPLAY", "XAUTHORITY", "HOME")}
        d = f":{DISPLAY_AUTH}"
        home = work / "home"
        home.mkdir(exist_ok=True)
        (home / ".Xauthority").write_bytes(srv.auth.read_bytes())
        empty = work / "home-empty"
        empty.mkdir(exist_ok=True)
        wrong = work / "Xauthority-wrong"
        wrong.write_bytes(x11client.authority_entry(256, b"x", str(DISPLAY_AUTH).encode(), bytes(16)))
        other = work / "Xauthority-other-display"
        other.write_bytes(x11client.authority_entry(256, b"x", b"1", cookie))
        other_proto = work / "Xauthority-other-protocol"
        other_proto.write_bytes(x11client.authority_entry(256, b"x", str(DISPLAY_AUTH).encode(), cookie, b"XDM-AUTHORIZATION-1"))
        two = work / "Xauthority-second-entry"
        two.write_bytes(x11client.authority_entry(0, b"x", str(DISPLAY_AUTH).encode(), bytes(16)) +
                        x11client.authority_entry(256, b"x", str(DISPLAY_AUTH).encode(), bytes(16), b"XDM-AUTHORIZATION-1") +
                        x11client.authority_entry(65535, b"", b"", cookie))
        cases = [("cookie via XAUTHORITY", {"DISPLAY": d, "XAUTHORITY": str(srv.auth)}, 0),
                 ("cookie via HOME", {"DISPLAY": d, "HOME": str(home)}, 0),
                 ("screen suffix :N.0", {"DISPLAY": d + ".0", "XAUTHORITY": str(srv.auth)}, 0),
                 ("later wild entry", {"DISPLAY": d, "XAUTHORITY": str(two)}, 0),
                 ("wrong cookie", {"DISPLAY": d, "XAUTHORITY": str(wrong)}, -2),
                 ("entry for another display", {"DISPLAY": d, "XAUTHORITY": str(other)}, -2),
                 ("entry for another protocol", {"DISPLAY": d, "XAUTHORITY": str(other_proto)}, -2),
                 ("no authority file", {"DISPLAY": d, "XAUTHORITY": str(work / "missing")}, -2),
                 ("no HOME file", {"DISPLAY": d, "HOME": str(empty)}, -2),
                 ("no HOME, no XAUTHORITY", {"DISPLAY": d}, -2),
                 ("no DISPLAY", {"XAUTHORITY": str(srv.auth)}, -8),
                 ("no server there", {"DISPLAY": ":97", "XAUTHORITY": str(srv.auth)}, -8),
                 ("remote form", {"DISPLAY": "localhost:0", "XAUTHORITY": str(srv.auth)}, -8),
                 ("no colon", {"DISPLAY": f"x{DISPLAY_AUTH}", "XAUTHORITY": str(srv.auth)}, -8),
                 ("malformed display", {"DISPLAY": ":x"}, -8),
                 ("empty display", {"DISPLAY": ""}, -8)]
        for label, extra, want in cases:
            if abstract_only:
                label = "abstract: " + label
            got = probe_open(argv, {**base, **extra})
            row(name, f"access: {label}", "PASS" if got == want else "FAIL", f"open {got}" + ("" if got == want else f", expected {want}"))
        untrusted_abstract_peer(impl, argv, work)
        unavailable_abstract_peer_credentials(impl, argv, work)
    finally:
        srv.stop()


def lost_server(impl, argv, work):
    """A server that goes away while the program polls: BROKEN, reported as a Sys error."""
    import x11client
    srv = x11client.Xvfb(DISPLAY_LOST, work)
    old = os.environ.get("DISPLAY"), os.environ.pop("XAUTHORITY", None)
    os.environ["DISPLAY"] = f":{DISPLAY_LOST}"
    peer = Peer(argv, stream(64, 16, b"bag-wincheck-lost"))
    try:
        p = peer.expect(["F 0"])
        srv.stop()
        rc = peer.finish()
        ok = not p and rc == 1 and peer.err[-1:] == ["return 95"]
        row(impl[0], "server lost during a poll", "PASS" if ok else "FAIL", p or f"exit {rc}, {peer.err[-1:]} (the program's report of a failed poll)")
    finally:
        peer.kill()
        srv.stop()
        if old[0] is None:
            os.environ.pop("DISPLAY", None)
        else:
            os.environ["DISPLAY"] = old[0]


def private_server(srv, work):
    """R3 PL-01: the private server must outlive its last client, and this check must notice one that does not."""
    import x11client
    ok = srv.keeps_state()
    row("-", "Xvfb outlives its last client", "PASS" if ok else "FAIL", "" if ok else "the server started over: -noreset is missing or has no effect")
    control = x11client.Xvfb(DISPLAY_LOST, work, noreset=False)
    try:
        seen = not control.keeps_state()
    finally:
        control.stop()
    row("-", "control: Xvfb that starts over", "PASS" if seen else "FAIL", "noticed" if seen else "not noticed: the row above shows nothing")


def resized(api, name, argv):
    """R3 PL-03: a window manager may give the window another size (B-05 X3 and Limitations: no size hints, no resize
    semantics). The program must not notice: the frame stays at (0, 0), unscaled, and repeats or is cut; input and close
    go on; and the frame is whole again at its own size."""
    w, ht = 64, 16
    for cw, ch in ((200, 90), (40, 10)):
        peer = Peer(argv, stream(w, ht, b"bag-wincheck-resized"))
        problems = []
        try:
            p = peer.expect(["F 0"])
            h = peer.wait_window(api) if not p else None
            p = p or ("no window" if not h else compare(api, h, w, ht, 0, 1))
            if p:
                row(name, f"window resized to {cw}x{ch}", "FAIL", p)
                continue
            if api.x.prop(h, "WM_NORMAL_HINTS") is not None:
                problems.append("WM_NORMAL_HINTS is set: B-05's Limitations and this row need a review")
            api.x.resize(h, cw, ch)
            api.key(h, 37, True)
            p = peer.expect(["E 0 37", "F 1"])
            if p:
                problems.append(p)
            want, bad, end = frame(w, ht, 1), -1, time.monotonic() + 3.0
            while bad != 0 and time.monotonic() < end:
                gw, gh, px = api.read_client(h)
                bad = -1 if px is None else sum(px[y * gw + x] != want[y % ht * w + x % w] for y in range(gh) for x in range(gw))
            if (gw, gh, bad) != (cw, ch, 0):
                problems.append(f"client {gw}x{gh}, {bad} pixels are not the frame's")
            api.x.resize(h, w, ht)
            p = compare(api, h, w, ht, 1, 1)
            if p:
                problems.append(f"back at its own size: {p}")
            api.close_request(h)
            p = peer.expect(["E 2 0"])
            if p:
                problems.append(p)
            rc = peer.finish()
            if rc != 1 or peer.err[-1:] != ["return 1"]:
                problems.append(f"exit {rc}, stderr {peer.err[-1:]}: expected `return 1`, exit 1")
            row(name, f"window resized to {cw}x{ch}", "FAIL" if problems else "PASS",
                "; ".join(problems) or "the frame at (0, 0), repeated or cut; keys and close still arrive; whole again at its own size")
        finally:
            peer.kill()


def x11_suite(api, impl, argv, tag):
    name = f"{impl[0]} {tag}"
    pixels(api, name, argv)
    events(api, name, argv)
    titles(api, name, argv)
    queue(api, name, argv)
    lifecycle(api, name, argv)
    if api.real_keys:
        real_keys(api, name, argv)
        resized(api, name, argv)


def real_window_x11(impls, work):
    import x11client
    saved = os.environ.get("DISPLAY"), os.environ.get("XAUTHORITY")
    os.environ.pop("XAUTHORITY", None)
    runnable = [i for i in impls if i[0] != "eval"]
    srv = None
    try:
        srv = x11client.Xvfb(DISPLAY_TEST, work)
        os.environ["DISPLAY"] = f":{DISPLAY_TEST}"
        private_server(srv, work)
        api = X11Host(DISPLAY_TEST, None, "xvfb", True)
        for impl in runnable:
            status, argv, text = build(impl, CASES / "wincheck.bag", work, ALLOW, "wincheck")
            if status != 0:
                row(impl[0], "build wincheck", "FAIL", text[-300:])
                continue
            check_probes(impl[0], "error probes, a display", subprocess.run(argv, input=b"e", capture_output=True, timeout=120).stdout, PROBES_WINDOWS)
            x11_suite(api, impl, argv, "xvfb")
            x11_access(impl, argv, work)
            lost_server(impl, argv, work)
    except FileNotFoundError:
        row("-", "Xvfb", "NOT RUN", "Xvfb is not installed")
    finally:
        if srv:
            srv.stop()
    wslg = saved[0] if saved[0] and pathlib.Path("/mnt/wslg").exists() else None
    if not wslg or not pathlib.Path(f"/tmp/.X11-unix/X{wslg.lstrip(':').split('.')[0]}").exists():
        row("-", "WSLg", "NOT RUN", "no WSLg server in this session")
    else:
        os.environ["DISPLAY"] = wslg
        api = X11Host(int(wslg.lstrip(":").split(".")[0]), None, "wslg", False)
        for impl in runnable:
            status, argv, text = build(impl, CASES / "wincheck.bag", work, ALLOW, "wincheck")
            if status == 0:
                x11_suite(api, impl, argv, "wslg")
    row("-", "native Linux desktop", "NOT RUN", "no such host: WSLg results are WSLg's (ADR-0028 §6.3)")
    if saved[0] is None:
        os.environ.pop("DISPLAY", None)
    else:
        os.environ["DISPLAY"] = saved[0]
    if saved[1] is not None:
        os.environ["XAUTHORITY"] = saved[1]


def real_window(impls, work):
    runnable = [i for i in impls if i[0] != "eval"]
    if not WIN:
        return real_window_x11(impls, work)
    api = Win32()
    for impl in runnable:
        status, argv, text = build(impl, CASES / "wincheck.bag", work, ALLOW, "wincheck")
        if status != 0:
            row(impl[0], "build wincheck", "FAIL", text[-300:])
            continue
        pixels(api, impl[0], argv)
        events(api, impl[0], argv)
        titles(api, impl[0], argv)
        queue(api, impl[0], argv)
        lifecycle(api, impl[0], argv)
        modal(api, impl[0], argv)
        if impl[0] == "native":
            module_list(api, argv)
    for impl in runnable:
        row(impl[0], "real key presses (SendInput)", "NOT RUN", "would type into whatever has the focus; messages are posted instead")


# ---- bageval's headless host ----

def headless(impls, work):
    for impl in [i for i in impls if i[0] == "eval"]:
        status, argv, text = build(impl, CASES / "wincheck.bag", work, ALLOW, "wincheck")
        if status != 0:
            row("eval", "build wincheck", "FAIL", text[-300:])
            continue
        d = work / "eval-frames"
        d.mkdir(exist_ok=True)
        for old in d.glob("*.bin"):
            old.unlink()
        ev = work / "eval-events.txt"
        ev.write_text("0 37\n\n0 1;1 1;3 0\n2 0\n", encoding="ascii", newline="\n")
        w, ht = 16, 8
        r = subprocess.run(argv[:4] + ["--window-headless", str(d), "--window-events", str(ev)] + argv[4:],
                           input=stream(w, ht, b"bag-eval"), capture_output=True, timeout=600)
        want = ["F 0", "E 0 37", "F 1", "E 0 1", "E 1 1", "E 3 0", "E 2 0"]
        got = r.stdout.decode(errors="replace").split("\n")[:-1]
        got = [g.strip() for g in got]
        row("eval", "headless events", "PASS" if got == want else "FAIL", f"{got}" if got != want else f"{len(want)} lines, exit {r.returncode}")
        problems = []
        for n in (0, 1):
            f = d / f"frame-{n:05d}.bin"
            data = f.read_bytes() if f.exists() else b""
            if data != struct.pack(f"<{w * ht}I", *frame(w, ht, n)):
                problems.append(f"frame {n} differs ({len(data)} bytes)")
        row("eval", "headless frames", "FAIL" if problems else "PASS", "; ".join(problems) or "frames 0 and 1 equal the formula, little-endian u32")
        q = work / "eval-queue.txt"
        q.write_text(";".join("0 1" for _ in range(300)) + "\n", encoding="ascii", newline="\n")
        d2 = work / "eval-queue-frames"
        d2.mkdir(exist_ok=True)
        r = subprocess.run(argv[:4] + ["--window-headless", str(d2), "--window-events", str(q)] + argv[4:],
                           input=b"qg", capture_output=True, timeout=600)
        lines = r.stdout.decode(errors="replace").split()
        ok = "N" in lines and lines[lines.index("N") + 1] == "256"
        row("eval", "headless queue limit", "PASS" if ok else "FAIL", f"{lines[-2:]}")


# ---- image audit ----

def audit(impls, work):
    for impl in impls:
        if impl[0] != "native":
            continue
        status, _, text = build(impl, CASES / "wincheck.bag", work, ALLOW, "wincheck")
        exe = work / ("wincheck-native" + (".exe" if WIN else ""))
        if status != 0:
            row("native", "audit", "FAIL", text[-200:])
            continue
        a = subprocess.run([sys.executable, str(REPO / "tools/b9/audit_no_c.py"), "static", "--allow", ALLOW, str(exe)],
                           capture_output=True, text=True)
        lines = [l for l in a.stdout.splitlines() if l.startswith(("PASS", "FAIL"))]
        bad = [l for l in lines if l.startswith("FAIL")]
        row("native", "audit per-service lists", "FAIL" if bad or not lines else "PASS", "; ".join(l[:400] for l in lines))
        s = subprocess.run([sys.executable, str(REPO / "tools/b9/audit_no_c.py"), "static", "--allow", "clock", str(exe)],
                           capture_output=True, text=True)
        rejected = any(l.startswith("FAIL") for l in s.stdout.splitlines())
        row("native", "audit rejects without window", "PASS" if rejected else "FAIL", "the clock list rejects the window image" if rejected else s.stdout[-200:])


def main():
    sys.stdout.reconfigure(errors="backslashreplace")
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--work", required=True)
    ap.add_argument("--native")
    ap.add_argument("--c", dest="bagc")
    ap.add_argument("--cc", default="cc")
    ap.add_argument("--eval", dest="bageval")
    ap.add_argument("--report")
    ap.add_argument("--only", default="static,probes,window,headless,audit")
    a = ap.parse_args()
    work = pathlib.Path(a.work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    impls = ([("native", a.native)] if a.native else []) + ([("c", a.bagc, a.cc)] if a.bagc else []) + \
            ([("eval", a.bageval)] if a.bageval else [])
    parts = a.only.split(",")
    if "static" in parts:
        static_rules(impls, work)
    if "probes" in parts:
        probes(impls, work)
    if "window" in parts:
        real_window(impls, work)
    if "headless" in parts:
        headless(impls, work)
    if "audit" in parts:
        audit(impls, work)
    bad = [r for r in ROWS if r[2] == "FAIL"]
    summary = f"result: {'PASS' if not bad else 'FAIL'} ({len(ROWS)} rows, {len(bad)} failed, " \
              f"{sum(r[2] == 'NOT RUN' for r in ROWS)} not run, target {HOST_TARGET})"
    print(summary)
    if a.report:
        lines = ["| implementation | check | result | detail |", "|---|---|---|---|"]
        lines += ["| " + " | ".join(str(x).replace("|", "/") for x in r) + " |" for r in ROWS]
        pathlib.Path(a.report).write_text("\n".join(lines) + "\n\n" + summary + "\n", encoding="utf-8", newline="\n")
    return 0 if not bad else 1


if __name__ == "__main__":
    sys.exit(main())
