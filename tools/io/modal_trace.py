#!/usr/bin/env python3
"""Q2-04: a bounded, timestamped trace of a Windows modal move or size loop around a Bag-Lang window.

    modal_trace.py --exe WINCHECK.exe --runs N --out DIR [--command move|size] [--label L]

`WINCHECK.exe` is tools/io/window_conformance.py's wincheck program, native or C, which in mode `m`
polls in a loop and prints `T n` on every poll. Each run starts it, enters the loop exactly as
window_conformance.py does (WM_SYSCOMMAND SC_MOVE or SC_SIZE posted to the window, a keyboard-driven
loop), waits 1.5 s, and records, against one monotonic clock:

* the program's polls (`T` lines) as they arrive;
* the window thread's state every 5 ms: GUI_INMOVESIZE, active, focus and capture windows, and the
  foreground window with its process;
* WinEvents from every process (out of context): foreground, capture start and end, move-size start
  and end, menu start and end, and the system-wide `EVENT_SYSTEM_DESKTOPSWITCH`;
* every mouse and keyboard event that reaches the input desktop (low-level hooks), with Windows'
  own LLMHF_INJECTED / LLKHF_INJECTED flag, so hardware and synthetic input are told apart.

Then it ends the loop with Escape, as the conformance test does, and closes the program. Each run is
one JSON line in DIR/trace.jsonl: the verdict (did the loop last 1.5 s, polls, longest gap) and the
events within 300 ms before the loop ended, if it ended early. It reads only: no input is injected
other than the test's own posted messages, and no system setting changes. Traces are bounded: at
most 20 000 events a run.
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import json
import os
import pathlib
import queue
import subprocess
import threading
import time

u32 = ctypes.WinDLL("user32", use_last_error=True)
k32 = ctypes.WinDLL("kernel32", use_last_error=True)
LRESULT = ctypes.c_ssize_t

WINEVENTPROC = ctypes.WINFUNCTYPE(None, wt.HANDLE, wt.DWORD, wt.HWND, wt.LONG, wt.LONG, wt.DWORD, wt.DWORD)
HOOKPROC = ctypes.WINFUNCTYPE(LRESULT, ctypes.c_int, wt.WPARAM, wt.LPARAM)
ENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)


class GUITHREADINFO(ctypes.Structure):
    _fields_ = [("cbSize", wt.DWORD), ("flags", wt.DWORD), ("hwndActive", wt.HWND), ("hwndFocus", wt.HWND),
                ("hwndCapture", wt.HWND), ("hwndMenuOwner", wt.HWND), ("hwndMoveSize", wt.HWND),
                ("hwndCaret", wt.HWND), ("rcCaret", wt.RECT)]


class MSLLHOOKSTRUCT(ctypes.Structure):
    _fields_ = [("pt", wt.POINT), ("mouseData", wt.DWORD), ("flags", wt.DWORD), ("time", wt.DWORD), ("extra", ctypes.c_size_t)]


class KBDLLHOOKSTRUCT(ctypes.Structure):
    _fields_ = [("vkCode", wt.DWORD), ("scanCode", wt.DWORD), ("flags", wt.DWORD), ("time", wt.DWORD), ("extra", ctypes.c_size_t)]


u32.SetWinEventHook.restype = wt.HANDLE
u32.SetWinEventHook.argtypes = [wt.DWORD, wt.DWORD, wt.HMODULE, WINEVENTPROC, wt.DWORD, wt.DWORD, wt.DWORD]
u32.SetWindowsHookExW.restype = wt.HANDLE
u32.SetWindowsHookExW.argtypes = [ctypes.c_int, HOOKPROC, wt.HINSTANCE, wt.DWORD]
u32.CallNextHookEx.restype = LRESULT
u32.CallNextHookEx.argtypes = [wt.HANDLE, ctypes.c_int, wt.WPARAM, wt.LPARAM]
u32.GetGUIThreadInfo.argtypes = [wt.DWORD, ctypes.POINTER(GUITHREADINFO)]
u32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
u32.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
u32.PostThreadMessageW.argtypes = [wt.DWORD, wt.UINT, wt.WPARAM, wt.LPARAM]
u32.EnumWindows.argtypes = [ENUMPROC, wt.LPARAM]
u32.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
u32.SetForegroundWindow.argtypes = [wt.HWND]
k32.OpenProcess.restype = wt.HANDLE
k32.QueryFullProcessImageNameW.argtypes = [wt.HANDLE, wt.DWORD, wt.LPWSTR, ctypes.POINTER(wt.DWORD)]

EVENTS = {0x3: "FOREGROUND", 0x4: "MENUSTART", 0x5: "MENUEND", 0x6: "MENUPOPUPSTART", 0x7: "MENUPOPUPEND",
          0x8: "CAPTURESTART", 0x9: "CAPTUREEND", 0xA: "MOVESIZESTART", 0xB: "MOVESIZEEND",
          0x16: "MINIMIZESTART", 0x17: "MINIMIZEEND", 0x20: "DESKTOPSWITCH"}
MOUSE = {0x200: "MOUSEMOVE", 0x201: "LBUTTONDOWN", 0x202: "LBUTTONUP", 0x204: "RBUTTONDOWN", 0x205: "RBUTTONUP",
         0x207: "MBUTTONDOWN", 0x208: "MBUTTONUP", 0x20A: "WHEEL", 0x20E: "HWHEEL"}
KEYS = {0x100: "KEYDOWN", 0x101: "KEYUP", 0x104: "SYSKEYDOWN", 0x105: "SYSKEYUP"}
MAX_EVENTS = 20000

T0 = time.monotonic()


def now_ms():
    return round((time.monotonic() - T0) * 1000, 1)


_names = {}


def proc_name(hwnd):
    if not hwnd:
        return None
    pid = wt.DWORD()
    u32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
    if pid.value in _names:
        return _names[pid.value]
    name = f"pid {pid.value}"
    h = k32.OpenProcess(0x1000, False, pid.value)  # PROCESS_QUERY_LIMITED_INFORMATION
    if h:
        buf = ctypes.create_unicode_buffer(1024)
        n = wt.DWORD(1024)
        if k32.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(n)):
            name = os.path.basename(buf.value)
        k32.CloseHandle(h)
    _names[pid.value] = name
    return name


class Hooks(threading.Thread):
    """WinEvent and low-level input hooks on a thread of their own, with its message loop."""

    def __init__(self):
        super().__init__(daemon=True)
        self.events = []
        self.ready = threading.Event()
        self.tid = None
        self.lock = threading.Lock()

    def add(self, e):
        with self.lock:
            if len(self.events) < MAX_EVENTS:
                self.events.append(e)

    def run(self):
        self.tid = k32.GetCurrentThreadId()

        def on_event(hook, ev, hwnd, obj, child, thread, ms):
            if ev in EVENTS and (obj == 0 or ev in (0x3, 0x20)):  # OBJID_WINDOW, or system-wide
                self.add({"t": now_ms(), "src": "winevent", "ev": EVENTS[ev], "hwnd": hwnd or 0, "thread": thread,
                          "proc": proc_name(hwnd)})

        def on_mouse(code, w, l):
            if code == 0:
                m = ctypes.cast(l, ctypes.POINTER(MSLLHOOKSTRUCT)).contents
                self.add({"t": now_ms(), "src": "mouse", "ev": MOUSE.get(w, hex(w)), "x": m.pt.x, "y": m.pt.y,
                          "injected": bool(m.flags & 1), "lower_il_injected": bool(m.flags & 2), "extra": m.extra})
            return u32.CallNextHookEx(None, code, w, l)

        def on_key(code, w, l):
            if code == 0:
                k = ctypes.cast(l, ctypes.POINTER(KBDLLHOOKSTRUCT)).contents
                self.add({"t": now_ms(), "src": "key", "ev": KEYS.get(w, hex(w)), "vk": k.vkCode,
                          "injected": bool(k.flags & 0x10), "lower_il_injected": bool(k.flags & 2), "extra": k.extra})
            return u32.CallNextHookEx(None, code, w, l)

        self._procs = (WINEVENTPROC(on_event), HOOKPROC(on_mouse), HOOKPROC(on_key))
        self._hooks = [u32.SetWinEventHook(0x3, 0x20, None, self._procs[0], 0, 0, 0x0002)]  # OUTOFCONTEXT
        self.ll_mouse = u32.SetWindowsHookExW(14, self._procs[1], None, 0)
        self.ll_keys = u32.SetWindowsHookExW(13, self._procs[2], None, 0)
        self.ready.set()
        msg = wt.MSG()
        while u32.GetMessageW(ctypes.byref(msg), None, 0, 0) > 0:
            u32.TranslateMessage(ctypes.byref(msg))
            u32.DispatchMessageW(ctypes.byref(msg))

    def stop(self):
        u32.PostThreadMessageW(self.tid, 0x12, 0, 0)  # WM_QUIT

    def take(self):
        with self.lock:
            out, self.events = self.events, []
        return out


def find_window(pid):
    found = []

    def cb(h, _):
        p = wt.DWORD()
        u32.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid:
            b = ctypes.create_unicode_buffer(64)
            u32.GetClassNameW(h, b, 64)
            if b.value == "BagLangWindow":
                found.append(h)
        return True
    u32.EnumWindows(ENUMPROC(cb), 0)
    return found[0] if found else None


def gui(h):
    tid = u32.GetWindowThreadProcessId(h, None)
    g = GUITHREADINFO(cbSize=ctypes.sizeof(GUITHREADINFO))
    if not u32.GetGUIThreadInfo(tid, ctypes.byref(g)):
        return None
    fg = u32.GetForegroundWindow()
    return {"inmovesize": bool(g.flags & 2), "active": g.hwndActive or 0, "focus": g.hwndFocus or 0,
            "capture": g.hwndCapture or 0, "movesize": g.hwndMoveSize or 0, "fg": fg or 0, "fg_proc": proc_name(fg)}


class MOUSEINPUT(ctypes.Structure):
    _fields_ = [("dx", wt.LONG), ("dy", wt.LONG), ("mouseData", wt.DWORD), ("dwFlags", wt.DWORD), ("time", wt.DWORD), ("extra", ctypes.c_size_t)]


class INPUT(ctypes.Structure):
    class _U(ctypes.Union):
        _fields_ = [("mi", MOUSEINPUT), ("pad", ctypes.c_byte * 32)]
    _anonymous_ = ("u",)
    _fields_ = [("type", wt.DWORD), ("u", _U)]


def stimulate(kind, exe, h):
    """One controlled disturbance, half a second into the loop. Returns a process to stop afterwards, if any."""
    if kind == "newwindow":   # another program's window appears and takes the foreground, as a WSLg window or a notification would
        u32.AllowSetForegroundWindow(0xFFFFFFFF)  # ASFW_ANY
        q = subprocess.Popen([exe], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        q.stdin.write(b"m")
        q.stdin.flush()
        return q
    if kind == "mousemove":   # real input through the input stack: one pixel right, then back
        for dx in (1, -1):
            i = INPUT(type=0)
            i.mi = MOUSEINPUT(dx, 0, 0, 0x0001, 0, 0)  # MOUSEEVENTF_MOVE, relative
            u32.SendInput(1, ctypes.byref(i), ctypes.sizeof(INPUT))
            time.sleep(0.02)
    if kind == "postclick":   # a click as a message only, not input
        u32.PostMessageW(h, 0x201, 1, 0)
        u32.PostMessageW(h, 0x202, 0, 0)
    if kind == "postkey":     # an arrow key as a message only
        u32.PostMessageW(h, 0x100, 0x25, 1)
        u32.PostMessageW(h, 0x101, 0x25, 0xC0000001)
    return None


def one_run(exe, command, hooks, run, stimulus="none"):
    p = subprocess.Popen([exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    p.stdin.write(b"m")
    p.stdin.flush()
    ticks, lines = [], queue.Queue()

    def reader():
        for raw in p.stdout:
            s = raw.decode(errors="replace").strip()
            (ticks.append(now_ms()) if s.startswith("T ") else lines.put((now_ms(), s)))
    threading.Thread(target=reader, daemon=True).start()
    rec = {"run": run, "command": command, "exe": os.path.basename(exe)}
    try:
        h = None
        end = time.monotonic() + 10
        while not h and time.monotonic() < end:
            h = find_window(p.pid)
            time.sleep(0.02)
        if not h:
            rec["verdict"] = "NO WINDOW"
            return rec
        time.sleep(0.3)
        hooks.take()
        states = []
        u32.SetForegroundWindow(h)
        t_post = now_ms()
        u32.PostMessageW(h, 0x112, 0xF010 if command == "move" else 0xF000, 0)
        entered = None
        stop = time.monotonic() + 3.0
        while time.monotonic() < stop:
            s = gui(h)
            if s and s["inmovesize"]:
                entered = now_ms()
                break
            time.sleep(0.005)
        rec["entered_ms_after_post"] = None if entered is None else round(entered - t_post, 1)
        if entered is None:
            rec["verdict"] = "NOT ENTERED"
            rec["events"] = hooks.take()
            return rec
        last, ended = None, None
        stop = time.monotonic() + 1.5
        poke = time.monotonic() + 0.5
        other = None
        while time.monotonic() < stop:
            if stimulus != "none" and poke and time.monotonic() >= poke:
                rec["stimulus_ms"] = round(now_ms() - entered, 1)
                other = stimulate(stimulus, exe, h)
                poke = None
            s = gui(h)
            key = None if s is None else tuple(sorted(s.items()))
            if key != last:
                states.append(dict(s or {}, t=now_ms()))
                last = key
            if s and not s["inmovesize"] and ended is None:
                ended = now_ms()
            time.sleep(0.005)
        if other is not None:
            other.kill()
        tk = [t for t in ticks if t >= entered]
        gaps = [b - a for a, b in zip([entered] + tk, tk + [now_ms()])]
        rec.update(polls=len(tk), longest_gap_ms=round(max(gaps), 1), ended_early_ms=None if ended is None else round(ended - entered, 1),
                   states=states[:200])
        events = hooks.take()
        rec["event_counts"] = {}
        for e in events:
            k = e["src"] + ":" + e["ev"] + (":injected" if e.get("injected") else "")
            rec["event_counts"][k] = rec["event_counts"].get(k, 0) + 1
        if ended is not None:
            rec["before_end"] = [e for e in events if ended - 300 <= e["t"] <= ended + 20]
            ms_end = [e for e in events if e["ev"] == "MOVESIZEEND" and e["hwnd"] == h]
            rec["movesizeend_ms"] = ms_end[0]["t"] - entered if ms_end else None
        rec["verdict"] = "HELD" if ended is None and len(tk) >= 30 and max(gaps) <= 250 else ("ENDED EARLY" if ended is not None else "STARVED")
        if ended is None:  # only inside the loop: once it has ended, Escape would reach the program as a key
            u32.PostMessageW(h, 0x100, 0x1B, 1)
        time.sleep(0.2)
        u32.PostMessageW(h, 0x10, 0, 0)
        try:
            p.wait(5)
        except subprocess.TimeoutExpired:
            pass
        rec["exit"] = p.returncode
        rec["stray_lines"] = [l for l in list(lines.queue) if not l[1].startswith(("O", "E 2", "C", "E 3"))][:20]
        return rec
    finally:
        if p.poll() is None:
            p.kill()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--runs", type=int, default=10)
    ap.add_argument("--out", required=True)
    ap.add_argument("--command", choices=["move", "size", "both"], default="both")
    ap.add_argument("--label", default="")
    ap.add_argument("--stimulus", choices=["none", "newwindow", "mousemove", "postclick", "postkey"], default="none")
    a = ap.parse_args()
    out = pathlib.Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    hooks = Hooks()
    hooks.start()
    hooks.ready.wait(5)
    tally = {}
    with open(out / "trace.jsonl", "a", encoding="utf-8") as f:
        for run in range(a.runs):
            for command in (("move", "size") if a.command == "both" else (a.command,)):
                rec = one_run(a.exe, command, hooks, run, a.stimulus)
                rec["label"] = a.label
                rec["stimulus"] = a.stimulus
                rec["at"] = time.strftime("%Y-%m-%dT%H:%M:%S")
                f.write(json.dumps(rec) + "\n")
                f.flush()
                tally[(command, rec["verdict"])] = tally.get((command, rec["verdict"]), 0) + 1
                cause = ""
                if rec.get("before_end"):
                    cause = " | before end: " + ", ".join(f"{e['src']}:{e['ev']}{'(inj)' if e.get('injected') else ''}@{e['t'] - rec['before_end'][-1]['t']:.0f}"
                                                        f"{':' + str(e.get('proc')) if e['src'] == 'winevent' else ''}" for e in rec["before_end"][-8:])
                print(f"{run:3} {command:4} {rec['verdict']:11} polls={rec.get('polls')} gap={rec.get('longest_gap_ms')} "
                      f"early={rec.get('ended_early_ms')} counts={rec.get('event_counts')}{cause}", flush=True)
    hooks.stop()
    print("summary:", {f"{c} {v}": n for (c, v), n in sorted(tally.items())})


if __name__ == "__main__":
    main()
