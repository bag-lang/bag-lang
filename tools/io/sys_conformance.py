#!/usr/bin/env python3
"""B-03: host-service conformance (B8-CORE §4.9, ADR-0028 D1-D7).

    sys_conformance.py --work DIR [--native COMPILER] [--c BAGC --cc CC]
                       [--eval BAGEVAL] [--report FILE] [--only NAME,...]

1. Static rules, for each front end given (bagc check, the native compiler
   through tools/b9/bagc_native.py, bageval --check): T028 for a service that
   is not allowed, T002 for redefining an allowed primitive or library name,
   ordinary names when not allowed, primitive argument types.
2. Runtime scenarios: conformance/sys/syspeer.bag driven with a command
   script against prepared fixtures. Every expected line is computed here
   from the fixtures and the host, never from compiler output; all
   implementations must also agree with each other.
3. Console lifecycle: conformance/sys/rawcheck.bag with a real terminal on
   stdin (a pty on Linux; a new console on Windows, probed from a helper
   process): raw while running, restored after return, trap, exit 4 and an
   explicit console_raw(false).
4. Image audit: tools/b9/audit_no_c.py static --allow with the exact
   per-service lists, and its rejection without --allow.

Exit status: 0 every result as expected (NOT RUN rows allowed); 1 otherwise.
"""
import argparse, os, pathlib, shutil, stat, struct, subprocess, sys, time

REPO = pathlib.Path(__file__).resolve().parents[2]
CASES = REPO / "conformance" / "sys"
HOST_TARGET = "x86_64-windows" if os.name == "nt" else "x86_64-linux"
WIN = os.name == "nt"
ALL = "files,clock,console"
LONG = chr(92) * 2 + "?" + chr(92)  # the Windows extended-length prefix, for the fixtures only
ROWS = []


def row(impl, name, result, detail):
    ROWS.append((impl, name, result, detail))
    mark = "ok " if result in ("PASS", "NOT RUN") else "BAD"
    print(f"{mark} {impl:7} {name:34} {result:7} {detail}", flush=True)


# ---- building ----

def build(impl, src, work, allow, tag):
    """Returns (status, argv or None, diagnostic text)."""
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
    ext = ".exe" if WIN else ""
    out = work / f"{tag}-{kind}{ext}"
    argv = [sys.executable, str(REPO / "tools/b9/bagc_native.py"), "build", str(src), "-o", str(out), "--target", HOST_TARGET]
    argv += ["--allow", allow] if allow else []
    if kind == "native":
        argv += ["--backend", "native", "--compiler", impl[1]]
    else:
        argv += ["--backend", "c", "--bagc", impl[1], "--cc", impl[2], "--cflags", "-Wall -Wextra -Wpedantic -Werror"]
    r = subprocess.run(argv, capture_output=True, text=True)
    return r.returncode, ([str(out)] if r.returncode == 0 else None), (r.stdout + r.stderr).strip()


def diag_of(impl, src, work, allow, tag):
    """The diagnostic line ('T028 3:5') or 'ok'."""
    status, _, text = build(impl, src, work, allow, tag)
    if status == 0:
        return "ok"
    for line in text.splitlines():
        line = line.strip()
        if len(line) > 4 and line[0] in "LPT" and line[1:4].isdigit():
            return line.split()[0] + " " + line.split()[1]
    return "error: " + text[-200:]


STATIC = [
    # name, allow, source, expected
    ("t028-surface-without-allow", "", "fn main() -> i64 {\n    let t: i64 = clock_ns();\n    return 0;\n}\n", "T028 2:18"),
    ("t028-primitive-without-allow", "", "fn main() -> i64 {\n    return sys_clock_ns();\n}\n", "T028 2:12"),
    ("t028-other-service", "files",
     "fn main() -> i64 {\n    let b: [1]u8 = [0];\n    let k: i64 = console_poll(mut b[..]) else e { return 1; }\n    return k;\n}\n",
     "T028 3:18"),
    ("primitive-name-free-without-allow", "", "fn sys_file_size(x: i64) -> i64 { return x; }\nfn main() -> i64 {\n    return sys_file_size(0);\n}\n", "ok"),
    ("t002-primitive-redeclared", "clock", "fn sys_clock_ns() -> i64 { return 1; }\nfn main() -> i64 {\n    return 0;\n}\n", "T002 1:4"),
    # The library follows the program, so the repeat is the library's declaration (computed below).
    ("t002-library-name-redeclared", "files", "fn file_size(p: []u8) -> i64 { return 0; }\nfn main() -> i64 {\n    return 0;\n}\n",
     "library:fn file_size("),
    ("t003-primitive-argument", "files", "fn main() -> i64 {\n    return sys_file_size(5);\n}\n", "T003 2:26"),
    ("t005-primitive-arity", "clock", "fn main() -> i64 {\n    return sys_clock_ns(1);\n}\n", "T005 2:12"),
    ("t014-unhandled-sys-error", "files", "fn main() -> i64 {\n    return file_size(\"a\");\n}\n", "T014 2:12"),
    ("allowed-ok", ALL, "fn main() -> i64 {\n    let t: i64 = clock_ns();\n    if t < 0 { return 1; }\n    return 0;\n}\n", "ok"),
]


def static_rules(impls, work):
    for impl in impls:
        for name, allow, text, want in STATIC:
            src = work / f"st-{name}.bag"
            src.write_text(text, encoding="ascii", newline="\n")
            got = diag_of(impl, src, work, allow, f"st-{name}")
            if want.startswith("library:"):
                sys.path.insert(0, str(REPO / "tools/b9"))
                import bagc_native
                full = bagc_native.with_library(text.encode(), bagc_native.parse_allow(allow)).decode()
                at = full.index(want[8:], len(text))
                want = f"T002 {full.count(chr(10), 0, at) + 1}:4"
            row(impl[0], name, "PASS" if got == want else "FAIL", f"{got} (expected {want})")


# ---- runtime scenarios ----

def path_bytes(p):
    return p if isinstance(p, bytes) else str(p).encode("utf-8")


def cmd_path(op, p):
    b = path_bytes(p)
    return op + struct.pack("<H", len(b)) + b


def S(p):
    return cmd_path(b"S", p)


def R(p, off, n):
    if off >= 2 ** 56:  # W5: near INT64_MAX, as INT64_MAX minus a 7-byte magnitude (syspeer.bag)
        return cmd_path(b"R", p) + bytes([2]) + (2 ** 63 - 1 - off).to_bytes(7, "little") + struct.pack("<I", n)
    return cmd_path(b"R", p) + bytes([1 if off < 0 else 0]) + abs(off).to_bytes(7, "little") + struct.pack("<I", n)


def M(p, mode):
    return cmd_path(b"M", p) + bytes([mode])


def W(p, mode, data):
    return cmd_path(b"W", p) + struct.pack("<BI", mode, len(data)) + data


def ok(op, v, extra=b""):
    return f"{op} {v}\n".encode() + extra


def err(op, k):
    return f"{op} E{k}\n".encode()


def fixtures(work):
    fx = work / "fx"
    if fx.exists() and WIN:  # W5: the fixtures include a path past MAX_PATH, removed through LONG
        if (fx / "ro.txt").exists():
            os.chmod(fx / "ro.txt", stat.S_IWRITE | stat.S_IREAD)
        shutil.rmtree(LONG + str(fx.resolve()))
    if fx.exists():
        for p in sorted(fx.rglob("*"), reverse=True):
            os.chmod(p, stat.S_IWRITE | stat.S_IREAD | (stat.S_IEXEC if p.is_dir() else 0))
            p.rmdir() if p.is_dir() else p.unlink()
        fx.rmdir()
    fx.mkdir(parents=True)
    a = bytes(range(256)) * 4
    (fx / "a.txt").write_bytes(a)
    (fx / "empty.txt").write_bytes(b"")
    (fx / "dir").mkdir()
    big = bytes((k * 7) % 256 for k in range(1048593))
    (fx / "big.bin").write_bytes(big)
    ro = fx / "ro.txt"
    ro.write_bytes(b"ro")
    os.chmod(ro, stat.S_IREAD)
    # W5 (D-40): a file whose full path is past MAX_PATH (260 UTF-16 units), within the 4 096-byte rule.
    deep = deep_dir(fx)
    os.makedirs((LONG + str(deep)) if WIN else deep)
    with open((LONG + str(deep / "leaf.txt")) if WIN else deep / "leaf.txt", "wb") as f:
        f.write(b"deep-data")
    return fx, a, big


def deep_dir(fx):
    deep = fx.resolve()
    for k in range(5):
        deep = deep / ("d" * 60 + str(k))
    return deep


def scenarios(fx, a, big):
    """(name, script, expected stdout, expected exit, outcome line); None expected = NOT RUN (reason)."""
    out = []
    p = lambda n: fx / n
    out.append(("size", S(p("a.txt")) + S(p("empty.txt")) + S(p("dir")) + S(p("missing")) + S(p("nodir/x")),
                ok("S", 1024) + ok("S", 0) + err("S", 4) + err("S", 1) + err("S", 1)))
    out.append(("read-offsets", R(p("a.txt"), 0, 1024) + R(p("a.txt"), 1000, 100) + R(p("a.txt"), 1024, 8)
                + R(p("a.txt"), 5000, 8) + R(p("a.txt"), -1, 8) + R(p("a.txt"), 3, 0),
                ok("R", 1024, a) + ok("R", 24, a[1000:]) + ok("R", 0) + ok("R", 0) + err("R", 4) + ok("R", 0)))
    out.append(("read-errors", R(p("dir"), 0, 8) + R(p("missing"), 0, 8) + R(p("empty.txt"), 0, 8),
                err("R", 4) + err("R", 1) + ok("R", 0)))
    # W5 (D-30): a directory is INVALID however long the buffer, past its end too.
    out.append(("read-directory-any-buffer", R(p("dir"), 0, 0) + R(p("dir"), 65536 * 1024, 0) + R(p("dir"), 0, 4),
                err("R", 4) + err("R", 4) + err("R", 4)))
    # W5 (D-09): far past the end is 0, up to INT64_MAX.
    out.append(("read-far-past-end", R(p("a.txt"), 2 ** 55, 8) + R(p("a.txt"), 2 ** 56 - 1, 8)
                + R(p("a.txt"), 2 ** 63 - 4, 4) + R(p("a.txt"), 2 ** 63 - 1, 8) + R(p("dir"), 2 ** 63 - 1, 0),
                ok("R", 0) + ok("R", 0) + ok("R", 0) + ok("R", 0) + err("R", 4)))
    # W5 (D-41): a path ending in a separator names a directory: INVALID, every operation, every host.
    seps = [b"/"] + ([b"\\"] if WIN else [])
    for sep in seps:
        f_, d_, m_ = (str(p(x)).encode() + sep for x in ("a.txt", "dir", "missing"))
        out.append((f"path-trailing-separator-{'slash' if sep == b'/' else 'backslash'}",
                    S(f_) + R(f_, 0, 8) + W(f_, 1, b"x") + S(d_) + S(m_) + W(m_, 1, b"x") + S(p("a.txt")),
                    err("S", 4) + err("R", 4) + err("W", 4) + err("S", 4) + err("S", 4) + err("W", 4) + ok("S", 1024)))
    # W5 (D-40): past MAX_PATH, absolute.
    deep = deep_dir(fx)
    out.append(("path-past-max-path", S(deep / "leaf.txt") + R(deep / "leaf.txt", 5, 16) + W(deep / "new.txt", 1, b"abc")
                + S(deep / "new.txt") + S(deep / "none.txt"),
                ok("S", 9) + ok("R", 4, b"data") + ok("W", 3) + ok("S", 3) + err("S", 1)))
    out.append(("read-large-offset", R(p("big.bin"), 1048570, 64) + R(p("big.bin"), 65536 * 9 + 5, 65536),
                ok("R", 23, big[1048570:]) + ok("R", 65536, big[65536 * 9 + 5:65536 * 10 + 5])))
    n = p("new.txt")
    out.append(("write-modes", W(n, 0, b"hello") + W(n, 0, b"x") + W(n, 1, b"hi") + S(n) + W(n, 2, b"!!") + R(n, 0, 16)
                + W(n, 1, b"") + S(n),
                ok("W", 5) + err("W", 3) + ok("W", 2) + ok("S", 2) + ok("W", 2) + ok("R", 4, b"hi!!") + ok("W", 0)
                + ok("S", 0)))
    out.append(("write-errors", W(p("dir"), 1, b"x") + W(p("nodir/y"), 1, b"x") + W(p("dir"), 0, b"x")
                + W(p("dir"), 2, b"x"),
                err("W", 4) + err("W", 1) + err("W", 4) + err("W", 4)))  # a directory: INVALID, even for CREATE_NEW
    # An invalid mode cannot be written through WriteMode; the primitive itself rejects it.
    out.append(("primitive-invalid-mode", M(n, 3) + M(n, 255) + S(n), ok("M", -4) + ok("M", -4) + err("S", 1)))
    if WIN or os.geteuid() != 0:
        out.append(("write-denied", W(p("ro.txt"), 1, b"x") + R(p("ro.txt"), 0, 8), err("W", 2) + ok("R", 2, b"ro")))
    else:
        out.append(("write-denied", None, "running as root: permission bits do not deny (WSL default user)"))
    long_name = b"a" * 4096
    paths = S(b"") + S(b"a\x00b") + S(b"a" * 4097) + S(str(fx).encode() + b"/" + long_name)
    want = err("S", 4) + err("S", 4) + err("S", 4) + err("S", 4)
    out.append(("path-rules", paths, want))
    bad_utf8 = str(fx).encode() + b"/\xff\xfe.txt"
    out.append(("path-invalid-utf8", S(bad_utf8), err("S", 4) if WIN else err("S", 1)))
    if os.path.exists("/dev/full"):
        out.append(("write-no-space", W("/dev/full", 2, b"x" * 100), err("W", 6)))
    else:
        out.append(("write-no-space", None, "no /dev/full on this host"))
    out.append(("clock", b"C" + b"L" + struct.pack("<I", 30) + b"C", ok("C", 1) + ok("L", 1) + ok("C", 1)))
    # A poll returns every byte available now (the whole script is in the pipe): here the last 3.
    out.append(("console-on-a-pipe", b"K\x01" + b"K\x00" + b"P\x00" + b"P\x08abc",
                err("K", 8) + err("K", 8) + ok("P", 0) + ok("P", 3, b"abc")))
    out.append(("trap", S(p("a.txt")) + b"T", ok("S", 1024), 3, b"trap DIV_ZERO\n"))
    out.append(("return", b"X", b"", 1, b"return 7\n"))
    return out


def run_peer(argv, script, timeout=60):
    t0 = time.monotonic()
    p = subprocess.run(argv, input=script, capture_output=True, timeout=timeout)
    return p.returncode, p.stdout, p.stderr, time.monotonic() - t0


def runtime(impls, work):
    fx, a, big = fixtures(work)
    progs = {}
    for impl in impls:
        status, argv, text = build(impl, CASES / "syspeer.bag", work, ALL, "syspeer")
        if status != 0:
            row(impl[0], "build syspeer", "FAIL", text[-300:])
            continue
        progs[impl[0]] = argv
    results = {}
    for sc in scenarios(fx, a, big):
        name, script, want = sc[0], sc[1], sc[2]
        if script is None:
            for impl in impls:
                row(impl[0], name, "NOT RUN", want)
            continue
        want_rc, outcome = (sc[3], sc[4]) if len(sc) > 3 else (0, b"return 0\n")
        for impl in impls:
            if impl[0] not in progs:
                continue
            if name.startswith("write"):  # each implementation starts from the same files
                for f in ("new.txt",):
                    if (fx / f).exists():
                        (fx / f).unlink()
            rc, out, errb, secs = run_peer(progs[impl[0]], script)
            problems = []
            if out != want:
                problems.append(f"stdout {out[:120]!r} expected {want[:120]!r}")
            if rc != want_rc:
                problems.append(f"exit {rc} expected {want_rc}")
            if not errb.endswith(outcome):
                problems.append(f"stderr ends {errb[-60:]!r}")
            if name == "clock" and secs < 0.03:
                problems.append(f"slept {secs:.3f} s < 0.030")
            results.setdefault(name, {})[impl[0]] = (rc, out)
            row(impl[0], name, "FAIL" if problems else "PASS", "; ".join(problems) or f"{len(out)} stdout bytes, {secs:.2f} s")
    if not WIN and os.geteuid() == 0:
        denied_as_nobody(impls, progs, work)
    for name, per in results.items():
        if len(per) > 1:
            same = len({v for v in per.values()}) == 1
            row("all", f"agree: {name}", "PASS" if same else "FAIL", ", ".join(per))


def denied_as_nobody(impls, progs, work):
    """As root (WSL's default), permission bits deny nothing: run the DENIED case as nobody (setpriv)."""
    import shutil, tempfile
    if not shutil.which("setpriv"):
        for impl in impls:
            row(impl[0], "write-denied-as-nobody", "NOT RUN", "no setpriv")
        return
    d = pathlib.Path(tempfile.mkdtemp(prefix="bagsys-denied-"))
    os.chmod(d, 0o755)
    ro = d / "ro.txt"
    ro.write_bytes(b"ro")
    os.chmod(ro, 0o444)
    for impl in impls:
        if impl[0] not in progs:
            continue
        argv = list(progs[impl[0]])
        copies = []
        for k, x in enumerate(argv):  # the program, bageval and its source must be readable by nobody
            if x.endswith("bageval.py"):
                # CI-R2 (WP-C1): bageval imports its sibling modules (ffi_tape since A2.1, 8710b62), so the whole
                # evaluator directory is copied; a lone bageval.py fails to import as nobody and proves nothing.
                ev = d / f"{impl[0]}-{k}-evaluator"
                shutil.copytree(pathlib.Path(x).parent, ev, ignore=shutil.ignore_patterns("__pycache__"))
                for f in [ev, *ev.rglob("*")]:
                    os.chmod(f, 0o755)
                argv[k] = str(ev / pathlib.Path(x).name)
                copies.append(ev)
            elif x.startswith(str(work)):
                c = d / f"{impl[0]}-{k}-{pathlib.Path(x).name}"
                shutil.copy(x, c)
                os.chmod(c, 0o755)
                argv[k] = str(c)
                copies.append(c)
        script = W(ro, 1, b"x") + W(ro, 2, b"x") + R(ro, 0, 8) + W(d / "new.txt", 0, b"x")
        want = err("W", 2) + err("W", 2) + ok("R", 2, b"ro") + err("W", 2)
        rc, out, errb, _ = run_peer(["setpriv", "--reuid=65534", "--regid=65534", "--clear-groups"] + argv, script)
        problems = [] if out == want and rc == 0 else [f"stdout {out!r} exit {rc} (expected {want!r}, 0)"]
        row(impl[0], "write-denied-as-nobody", "FAIL" if problems else "PASS",
            "; ".join(problems) or "a read-only file and a root-owned directory: DENIED")


# ---- console lifecycle ----

def console_linux(impl, argv):
    import pty, termios
    for how, keys, want_rc in (("return", b"abq", 0), ("trap", b"t", 3), ("explicit-off", b"x", 1), ("exit-4", b"w", 4)):
        master, slave = pty.openpty()
        t = termios.tcgetattr(slave)
        t[3] &= ~termios.ICANON  # the peer's start state: no line editing, echo and signals on
        t[6][termios.VMIN] = 1
        termios.tcsetattr(slave, termios.TCSANOW, t)
        before = termios.tcgetattr(slave)
        p = subprocess.Popen(argv, stdin=slave, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        problems = []
        try:
            import select
            first = b""
            deadline = time.monotonic() + 20
            while not first.endswith(b"R\n") and time.monotonic() < deadline:
                if not select.select([p.stdout], [], [], 0.2)[0]:
                    continue
                c = os.read(p.stdout.fileno(), 1)
                if not c:
                    break
                first += c
            if first != b"R\n":
                problems.append(f"no R: {first!r}")
            during = termios.tcgetattr(slave)
            for flag, nm in ((termios.ECHO, "ECHO"), (termios.ISIG, "ISIG"), (termios.IEXTEN, "IEXTEN")):
                if during[3] & flag:
                    problems.append(f"{nm} still on while raw")
            if how == "exit-4":
                p.stdout.close()
            os.write(master, keys)
            if how == "exit-4":
                time.sleep(0.2)
                os.write(master, b"w")
            rc = p.wait(timeout=60)
            if rc != want_rc:
                problems.append(f"exit {rc} expected {want_rc}")
            after = termios.tcgetattr(slave)
            if after != before:
                problems.append("terminal mode not restored")
        finally:
            if p.poll() is None:
                p.kill()
            os.close(master)
            os.close(slave)
        row(impl[0], f"console-restore-{how}", "FAIL" if problems else "PASS", "; ".join(problems) or "raw while running, restored")


PROBE = r'''
import ctypes, sys, time
from ctypes import wintypes
k = ctypes.windll.kernel32
pid = int(sys.argv[1])
k.FreeConsole()
for _ in range(200):
    if k.AttachConsole(pid):
        break
    time.sleep(0.05)
else:
    print("noattach", flush=True); sys.exit(1)
h = k.CreateFileW("CONIN$", 0xC0000000, 3, None, 3, 0, None)
class KEY(ctypes.Structure):
    _fields_ = [("down", wintypes.BOOL), ("rep", wintypes.WORD), ("vk", wintypes.WORD), ("sc", wintypes.WORD),
                ("ch", wintypes.WCHAR), ("ctrl", wintypes.DWORD)]
class REC(ctypes.Structure):
    _fields_ = [("type", wintypes.WORD), ("pad", wintypes.WORD), ("key", KEY)]
for line in sys.stdin:
    cmd = line.split()
    if cmd[0] == "mode":
        m = wintypes.DWORD()
        print(m.value if k.GetConsoleMode(h, ctypes.byref(m)) else -1, flush=True)
    elif cmd[0] == "keys":
        recs = (REC * (2 * len(cmd[1])))()
        for i, c in enumerate(cmd[1]):
            for j, down in enumerate((1, 0)):
                r = recs[2 * i + j]; r.type = 1; r.key.down = down; r.key.rep = 1; r.key.ch = c
        n = wintypes.DWORD()
        k.WriteConsoleInputW(h, recs, len(recs), ctypes.byref(n))
        print(n.value, flush=True)
'''


# Runs inside the new console: the program's stdin is that console (CONIN$), its stdout and stderr files.
LAUNCH = r"""
import subprocess, sys
out, err, rcf = sys.argv[1:4]
with open("CONIN$", "rb", buffering=0) as conin, open(out, "wb") as o, open(err, "wb") as e:
    rc = subprocess.run(sys.argv[4:], stdin=conin, stdout=o, stderr=e).returncode
open(rcf, "w").write(str(rc))
"""


def console_windows(impl, argv, work):
    probe = work / "console_probe.py"
    probe.write_text(PROBE, encoding="utf-8")
    launch = work / "console_launch.py"
    launch.write_text(LAUNCH, encoding="utf-8")
    for how, keys, want_rc in (("return", "abq", 0), ("trap", "t", 3), ("explicit-off", "x", 1)):
        out, errf, rcf = (work / f"con-{impl[0]}-{how}.{x}" for x in ("out", "err", "rc"))
        for f in (out, errf, rcf):
            if f.exists():
                f.unlink()
        si = subprocess.STARTUPINFO()
        si.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        si.wShowWindow = 0  # SW_HIDE
        p = subprocess.Popen([sys.executable, str(launch), str(out), str(errf), str(rcf)] + argv,
                             creationflags=subprocess.CREATE_NEW_CONSOLE, startupinfo=si)
        h = subprocess.Popen([sys.executable, str(probe), str(p.pid)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                             text=True, creationflags=subprocess.CREATE_NO_WINDOW)
        problems = []
        try:
            deadline = time.monotonic() + 60
            first = b""
            while time.monotonic() < deadline:
                first = out.read_bytes() if out.exists() else b""
                if first.startswith(b"R\n") or first.startswith(b"E") or p.poll() is not None:
                    break
                time.sleep(0.05)
            if not first.startswith(b"R\n"):
                problems.append(f"no R: {first!r}")
            h.stdin.write("mode\n"); h.stdin.flush()
            during = int(h.stdout.readline())
            h.stdin.write(f"keys {keys}\n"); h.stdin.flush()
            h.stdout.readline()
            p.wait(timeout=60)
            rc = int(rcf.read_text()) if rcf.exists() else None
            h.stdin.write("mode\n"); h.stdin.flush()
            after = int(h.stdout.readline())
            if rc != want_rc:
                problems.append(f"exit {rc} expected {want_rc}")
            if during < 0 or after < 0:
                problems.append(f"modes {during} {after}")
            elif during & 7:
                problems.append(f"mode {during:#x} still has PROCESSED/LINE/ECHO input while raw")
            elif after & 7 != 7 or during != after & ~7:
                problems.append(f"mode after exit {after:#x}, while raw {during:#x}: not restored")
        except Exception as exc:
            problems.append(f"{type(exc).__name__}: {exc}")
        finally:
            for q in (p, h):
                if q.poll() is None:
                    q.kill()
        row(impl[0], f"console-restore-{how}", "FAIL" if problems else "PASS",
            "; ".join(problems) or "raw while running, restored")
    row(impl[0], "console-restore-exit-4", "NOT RUN", "Windows: closing the peer's stdout pipe with a console stdin not scripted")


def console(impls, work):
    for impl in impls:
        status, argv, text = build(impl, CASES / "rawcheck.bag", work, "console,clock", "rawcheck")
        if status != 0:
            row(impl[0], "build rawcheck", "FAIL", text[-300:])
            continue
        if WIN:
            console_windows(impl, argv, work)
        else:
            console_linux(impl, argv)


# ---- image audit ----

def audit(impls, work):
    for impl in impls:
        if impl[0] != "native":
            continue
        exe = work / ("syspeer-native" + (".exe" if WIN else ""))
        a = subprocess.run([sys.executable, str(REPO / "tools/b9/audit_no_c.py"), "static", "--allow", ALL, str(exe)],
                           capture_output=True, text=True)
        lines = [l for l in a.stdout.splitlines() if l.startswith(("PASS", "FAIL"))]
        bad = [l for l in lines if l.startswith("FAIL")]
        row("native", "audit per-service lists", "FAIL" if bad or not lines else "PASS", "; ".join(l[:110] for l in lines))
        s = subprocess.run([sys.executable, str(REPO / "tools/b9/audit_no_c.py"), "static", str(exe)],
                           capture_output=True, text=True)
        rejected = any(l.startswith("FAIL") for l in s.stdout.splitlines())
        row("native", "audit rejects without --allow", "PASS" if rejected else "FAIL",
            "strict lists reject the services image" if rejected else s.stdout[-200:])


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--work", required=True)
    ap.add_argument("--native")
    ap.add_argument("--c", dest="bagc")
    ap.add_argument("--cc", default="cc")
    ap.add_argument("--eval", dest="bageval")
    ap.add_argument("--report")
    ap.add_argument("--only", default="static,runtime,console,audit")
    a = ap.parse_args()
    work = pathlib.Path(a.work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    impls = ([("native", a.native)] if a.native else []) + ([("c", a.bagc, a.cc)] if a.bagc else []) + \
            ([("eval", a.bageval)] if a.bageval else [])
    parts = a.only.split(",")
    if "static" in parts:
        static_rules(impls, work)
    if "runtime" in parts:
        runtime(impls, work)
    if "console" in parts:
        console(impls, work)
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
