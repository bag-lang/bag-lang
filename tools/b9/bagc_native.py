#!/usr/bin/env python3
"""B9-04: the native build driver (orchestration only, ADR-0025 D5).

    bagc_native.py flat SOURCE -o OUT [--module-path DIR]... [--compiler EXE | --elaborator EXE]
                   writes a module program's flat text (or a plain source, unchanged)
    bagc_native.py build SOURCE -o OUT [--backend native|c] [--target TRIPLE]
                   [--compiler EXE] [--bagc BAGC --cc CC] [--generation LABEL]
                   [--manifest PATH] [--module-path DIR]... [--elaborator EXE]

--backend native (the default) runs one program, the Bag-Lang native compiler
(--compiler, or $BAG_NATIVE_COMPILER): the `native` driver of selfhost/, built
from selfhost/src + selfhost/native. Its standard input is the line
`target TRIPLE` and the source bytes; its standard output is the executable.
This script reads the source, starts that one process with an EMPTY
environment, and writes the file. It does no compilation itself, starts no
assembler, linker or C compiler, and never falls back to the C backend: if
the native compiler fails, the build fails.

--backend c is the B8 path for comparison and for seeding: `bagc build`
(the C++ bagc0) with an external C compiler. It is never chosen implicitly.

--allow S (B-03, B8-CORE §4.9, ADR-0028 D3) allows host services S, a comma
list of files, clock, console and window. The driver appends lib/sys/00-sys.bag and
each allowed service's lib/sys source to the program (after it, so the
program's line numbers do not change) and tells the compiler: `--allow S` to
bagc, or a second header line `allow S...` to the native compiler. Without
--allow, nothing is appended and the compiler's input is exactly as before.

A module program (docs/spec/MODULES.md, ADR-0023) is elaborated first, so that
both backends compile its flat text: by --elaborator (or $BAG_MODULE_ELABORATOR,
the Bag-Lang program selfhost/drivers/modules.bag; if neither is given, the
native compiler builds that program once, into the temporary directory) for the
native backend, by `bagc modules` for the C backend. A diagnostic is mapped back to its file, and
the manifest lists every module. A source with no module syntax takes no extra
step and starts no extra process.

Every build writes a JSON manifest next to OUT (OUT.manifest.json, or
--manifest) naming the backend, target, revision, generation label, the hashes
of the source, the compiler and the output, the runtime source, the processes
started, the exit status and the outcome line. A failed build leaves no OUT.

Exit status: 0 built; 1 the source was rejected (its diagnostic is printed);
2 usage; 4 the host could not supply what the source needs (general profile,
ADR-0026, proposed); 5 the compiler failed in any other way.
"""
import argparse, datetime, hashlib, json, os, pathlib, platform, re, shlex, subprocess, sys, tempfile, time

REPO = pathlib.Path(__file__).resolve().parents[2]
TARGETS = ("x86_64-linux", "x86_64-windows")
SERVICES = ("files", "clock", "console", "window")  # B8-CORE §4.9, in library order (window: B-04)
ALL_ALLOW = SERVICES + ("foreign",)  # A2: experimental foreign FFI authorization (no lib/sys source)
NATIVE_OPTION_PREFIXES = (b"profile general\n", b"budget ", b"calls ", b"allow ",
                          b"output object\n", b"library\n", b"libprefix ", b"ffi-allow ",
                          b"faultinject\n", b"output header\n", b"stackbudget ",
                          b"optimize ", b"optreport\n")
# A8 (#148): explicit, opt-in optimization levels. No level: historical header (nothing sent).
# -O0: `optimize none`. -O1: `optimize reach`. -O2: `optimize scalar`. -O3: `optimize backend`.
OPT_PASSES = {
    "0": [],
    "1": ["reach"],
    "2": ["reach", "constfold", "prop", "cse", "dce", "cfg"],
    "3": ["reach", "constfold", "prop", "cse", "dce", "cfg", "compact", "regalloc", "imm", "cmpbr", "peep"],
}
OPT_HEADER = {"0": "none", "1": "reach", "2": "scalar", "3": "backend"}


def parse_allow(text):
    names = [s for s in (text or "").split(",") if s and s != "none"]
    bad = [s for s in names if s not in ALL_ALLOW]
    if bad:
        raise SystemExit(f"bagc_native: unknown host service(s) {bad}; known: {', '.join(ALL_ALLOW)}")
    return [s for s in ALL_ALLOW if s in names]


def library(services):
    """The lib/sys sources appended for `services` (none: nothing; foreign has no lib/sys source)."""
    sys_svcs = [s for s in services if s in SERVICES]
    if not sys_svcs:
        return []
    return [REPO / "lib/sys/00-sys.bag"] + [REPO / f"lib/sys/{s}.bag" for s in sys_svcs]


def with_library(src, services):
    data = src
    for p in library(services):
        if data and not data.endswith(b"\n"):
            data += b"\n"
        data += p.read_bytes()
    return data
HOST_TARGET = "x86_64-windows" if os.name == "nt" else "x86_64-linux"


def sha(data):
    return hashlib.sha256(data).hexdigest()


def git_revision():
    try:
        rev = subprocess.run(["git", "-C", str(REPO), "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
        dirty = subprocess.run(["git", "-C", str(REPO), "status", "--porcelain", "--untracked-files=no"],
                               capture_output=True, text=True).stdout.strip()
    except OSError:
        return "unknown"
    return (rev or "unknown") + ("-dirty" if dirty else "")


# MODULES §1, approximately: comments and literals removed. A false positive costs
# one elaboration, which leaves a file not in module mode exactly as it is.
_NOT_CODE = re.compile(rb"//[^\n]*" + rb'|"(?:\\.|[^"\\\n])*"' + rb"|'(?:\\.|[^'\\\n])*'")
_MODULE_WORD = re.compile(rb"\b(?:use|pub)\b|::")


def may_be_module_program(src):
    return _MODULE_WORD.search(_NOT_CODE.sub(b" ", src)) is not None


class Elaborated:
    """A module program's flat text and position map (MODULES §5, §7)."""

    def __init__(self, flat, map_text):
        self.flat = flat
        self.files, self.entries = {}, []
        for line in map_text.decode().splitlines():
            parts = line.split(" ", 3)
            if parts[0] == "file":
                self.files[int(parts[1])] = (parts[2], parts[3])
            else:
                fl, fc = parts[0].split(":")
                sl, sc = parts[2].split(":")
                self.entries.append((int(fl), int(fc), int(parts[1]), int(sl), int(sc)))
        self.flat_lines = flat.count(b"\n") + 1
        self.appended = False  # whether a library follows the flat text (set by the caller)

    def diagnostic(self, text):
        """A flat `CODE line:col`, as the module's `CODE line:col [NAME]`."""
        m = re.fullmatch(r"(\w+) (\d+):(\d+)\n", text)
        if m is None:
            return text
        code, line, col = m.group(1), int(m.group(2)), int(m.group(3))
        best = None
        for e in self.entries:
            if (e[0], e[1]) > (line, col):
                break
            best = e
        if best is not None and line == self.flat_lines and col == 1 and not self.appended:
            # The end of the flat text, which ends with LF: the end of the root file, which is last,
            # where it is in that file (MODULES §5.2, §7.3; W4, D-23).
            root = next((f for f in self.files.values() if f[0] == "main"), None)
            if root is not None:
                data = pathlib.Path(root[1]).read_bytes()
                lf = b"\n"
                end_line, end_col = data.count(lf) + 1, len(data) - (data.rfind(lf) + 1) + 1
                return f"{code} {end_line}:{end_col}\n"
        if best is None or line >= self.flat_lines:
            return text
        name = self.files[best[2]][0]
        src_line = best[3] + line - best[0]
        src_col = best[4] + col - best[1] if best[0] == line else col
        return f"{code} {src_line}:{src_col}" + ("" if name == "main" else f" {name}") + "\n"

    def manifest(self):
        return [{"module": name, "path": path, "sha256": sha(pathlib.Path(path).read_bytes())}
                for name, path in (self.files[k] for k in sorted(self.files))]


def built_elaborator(a):
    """selfhost/drivers/modules.bag, compiled by the native compiler, kept per compiler and source."""
    compiler = a.compiler or os.environ.get("BAG_NATIVE_COMPILER")
    if not compiler or not pathlib.Path(compiler).is_file():
        return None
    parts = [REPO / "selfhost/src/10-lex.bag", REPO / "selfhost/src/30-input.bag"] + \
        sorted((REPO / "selfhost/modules").glob("*.bag")) + \
        [REPO / "selfhost/drivers/modules.bag", REPO / "lib/sys/00-sys.bag", REPO / "lib/sys/files.bag"]
    source = b"".join(p.read_bytes() for p in parts)
    key = sha(pathlib.Path(compiler).read_bytes() + source)[:24]
    tool = pathlib.Path(tempfile.gettempdir()) / f"bag-elaborator-{key}{'.exe' if os.name == 'nt' else ''}"
    if tool.is_file():
        return tool
    header = f"target {HOST_TARGET}\nprofile general\nallow files\n".encode()
    p = subprocess.run([str(pathlib.Path(compiler).resolve())], input=header + source, capture_output=True, env=native_env())
    if p.returncode != 0:
        print(f"bagc_native: the native compiler could not build the module elaborator: {p.stdout[:200]!r}", file=sys.stderr)
        return None
    write_atomic(tool, p.stdout, 0o755)
    return tool


def elaborate(a):
    """(Elaborated or None, status). None with status 0: not a module program."""
    src = a.source.read_bytes()
    if not may_be_module_program(src):
        return None, 0

    def run_one(what):
        if a.backend == "c":
            if not a.bagc:
                return None
            cmd = [a.bagc, "modules"] + (["--map"] if what == "map" else [])
            for d in a.module_path:
                cmd += ["--module-path", d]
            return subprocess.run(cmd + [str(a.source)], capture_output=True)
        tool = a.elaborator or os.environ.get("BAG_MODULE_ELABORATOR") or built_elaborator(a)
        if not tool:
            return None
        parent = str(a.source.parent)
        root = "" if parent == "." else parent
        profile = "profile general\n" if a.profile == "general" else ""
        text = what + "\n" + profile + "root " + root + "\n" + "".join(f"path {d}\n" for d in a.module_path) + f"entry {a.source}\n"
        return subprocess.run([str(pathlib.Path(tool).resolve())], input=text.encode(), capture_output=True, env=native_env())

    flat = run_one("flat")
    if flat is None:
        print("bagc_native: this source has module syntax, and no elaborator or native compiler was given", file=sys.stderr)
        return None, 2
    if flat.returncode == 1:
        sys.stdout.write(flat.stdout.decode())
        return None, 1
    if flat.returncode != 0:
        sys.stderr.write(flat.stderr.decode(errors="replace")[-2000:])
        print("bagc_native: the module elaborator failed", file=sys.stderr)
        return None, 5
    mapped = run_one("map")
    if mapped.returncode != 0:
        print("bagc_native: the module elaborator failed on the map", file=sys.stderr)
        return None, 5
    if not mapped.stdout:
        return None, 0  # not in module mode after all
    return Elaborated(flat.stdout, mapped.stdout), 0


def runtime_identity():
    """The native runtime is generated by the compiler from these sources (no runtime library is linked)."""
    files = sorted((REPO / "selfhost/native").glob("*.bag"))
    return {p.name: sha(p.read_bytes()) for p in files}


def write_atomic(path, data, mode=None):
    tmp = path.with_name(path.name + ".partial")
    tmp.write_bytes(data)
    if mode is not None:
        os.chmod(tmp, mode)
    os.replace(tmp, path)


def native_env():
    # The native compiler needs no environment at all. On Windows, CreateProcess with
    # an empty block still works; SYSTEMROOT is kept only so a crash dialog is not
    # misreported (no variable is read by the compiler).
    if os.name == "nt" and "SYSTEMROOT" in os.environ:
        return {"SYSTEMROOT": os.environ["SYSTEMROOT"]}
    return {}


def build_native(a, src_bytes):
    # Old bootstrap compilers and the current compiler share an optional-line
    # protocol. Reject option directives in the source position before joining
    # the two inputs so every recognized option originates from the driver.
    if src_bytes.startswith(NATIVE_OPTION_PREFIXES):
        print("bagc_native: native compiler options belong on the command line, outside the source file",
              file=sys.stderr)
        return 2, None
    compiler = a.compiler or os.environ.get("BAG_NATIVE_COMPILER")
    if not compiler or not pathlib.Path(compiler).is_file():
        print("bagc_native: no native compiler (give --compiler or set BAG_NATIVE_COMPILER)", file=sys.stderr)
        return 2, None
    compiler = str(pathlib.Path(compiler).resolve())
    header = f"target {a.target}\n"
    if a.profile == "general":
        header += "profile general\n"
        if a.allocation_budget is not None:
            header += f"budget {a.allocation_budget}\n"
        if a.call_budget is not None:
            header += f"calls {a.call_budget}\n"
    if a.services:
        header += f"allow {' '.join(a.services)}\n"
    if a.emit == "object":
        header += "output object\n"
    if a.emit == "header":
        header += "output header\n"
    if a.library:
        header += "library\n"
    if a.lib_prefix:
        header += f"libprefix {a.lib_prefix}\n"
    if a.ffi_allow:
        header += f"ffi-allow {a.ffi_allow}\n"
    if a.fault_injection:
        header += "faultinject\n"
    if a.stack_budget is not None:
        header += f"stackbudget {a.stack_budget}\n"
    if a.opt_passes is not None:
        header += f"optimize {a.opt_passes}\n"
        if a.opt_passes.strip() != "none":
            header += "optreport\n"
    elif a.opt_level is not None:
        header += "optimize " + OPT_HEADER[a.opt_level] + "\n"
        if a.opt_level != "0":
            # Review R-05 / O-06: the pass summary is always requested at -O1/-O2 and recorded in
            # the manifest, so an optimized build is distinguishable from a silent unoptimized fallback.
            header += "optreport\n"
    stdin = header.encode() + src_bytes
    t0 = time.monotonic()
    try:
        p = subprocess.run([compiler], input=stdin, capture_output=True, env=native_env())
    except OSError as exc:  # not executable, not a program for this host: a failed build, never a fallback
        print(f"bagc_native: cannot run the native compiler {compiler}: {exc}", file=sys.stderr)
        return 5, None
    elapsed = time.monotonic() - t0
    outcome = p.stderr.decode(errors="replace").strip().splitlines()
    outcome = outcome[-1] if outcome else ""
    info = {
        "backend": "native",
        "compiler": compiler,
        "compiler_sha256": sha(pathlib.Path(compiler).read_bytes()),
        "compiler_kind": "Bag-Lang native compiler (selfhost/drivers/native.bag)",
        "processes_started": [compiler],
        "assembler": None, "linker": None, "c_compiler": None,
        "compiler_exit_status": p.returncode,
        "compiler_outcome": outcome,
        "elapsed_seconds": round(elapsed, 3),
    }
    if a.opt_level is not None or a.opt_passes is not None:
        report = [l for l in p.stderr.decode(errors="replace").splitlines() if l.startswith("opt ")]
        reach_lines = [l for l in report if l.startswith("opt pass reach ")]
        scalar_lines = [l for l in report if l.startswith("opt pass scalar ")]
        backend_lines = [l for l in report if l.startswith("opt pass backend ")]
        if a.opt_passes is not None:
            passes = [] if a.opt_passes.strip() == "none" else a.opt_passes.split()
            lvl_label = "custom"
        else:
            passes = OPT_PASSES[a.opt_level]
            lvl_label = "O" + a.opt_level
        opt_obj = {"level": lvl_label, "passes": passes,
                   "summary": reach_lines[0] if reach_lines else (scalar_lines[0] if scalar_lines else (backend_lines[0] if backend_lines else None))}
        if scalar_lines:
            opt_obj["scalar_summary"] = scalar_lines[0]
        if backend_lines:
            opt_obj["backend_summary"] = backend_lines[0]
        info["optimization"] = opt_obj
        if p.returncode == 0 and outcome == "return 0" and passes:
            all_bits = {
                "reach": 1, "constfold": 2, "prop": 4, "cse": 8, "dce": 16, "cfg": 32, "scalar": 63,
                "compact": 64, "regalloc": 128, "imm": 256, "cmpbr": 512, "peep": 1024, "backend": 2047,
            }
            full_mask = 0
            for pn in passes:
                full_mask |= all_bits.get(pn, 0)
            expected_scalar = full_mask & 62
            need_reach = (full_mask & 1) != 0
            need_scalar = expected_scalar != 0
            need_backend = (full_mask & (64 | 128 | 256 | 512 | 1024)) != 0
            bad_rep = False
            if need_reach and len(reach_lines) != 1:
                bad_rep = True
            if not need_reach and len(reach_lines) != 0:
                bad_rep = True
            if need_scalar:
                if len(scalar_lines) != 1:
                    bad_rep = True
                else:
                    m_sc = re.search(r"requested (\d+) executed (\d+)", scalar_lines[0])
                    if not m_sc or int(m_sc.group(1)) != expected_scalar or int(m_sc.group(2)) != expected_scalar:
                        bad_rep = True
            elif len(scalar_lines) != 0:
                bad_rep = True
            if need_backend:
                if len(backend_lines) != 1:
                    bad_rep = True
                else:
                    m_bk = re.search(r"mask (\d+)", backend_lines[0])
                    if not m_bk or int(m_bk.group(1)) != full_mask:
                        bad_rep = True
            elif len(backend_lines) != 0:
                bad_rep = True
            if bad_rep:
                print("bagc_native: optimizer pass summary missing, mismatched, or duplicated; "
                      "the output is refused, not presented as optimized", file=sys.stderr)
                return 5, None
        if a.opt_report:
            write_atomic(a.opt_report.resolve(), ("\n".join(report) + "\n").encode())
    if p.returncode == 0 and outcome == "return 0":
        return 0, (info, p.stdout)
    if b"bag native: host resource exhausted" in p.stderr or p.returncode == 4:  # ADR-0026: not a diagnostic
        print(p.stderr.decode(errors="replace"), file=sys.stderr, end="")
        return 4, (info, None)
    if p.returncode == 1 and re.fullmatch(rb"[LPTF]\d{3} \d+:\d+\n", p.stdout):
        line = a.elaborated.diagnostic(p.stdout.decode()) if a.elaborated else p.stdout.decode()
        sys.stdout.write(line)
        info["diagnostic"] = line.strip()
        return 1, (info, None)
    sys.stderr.write(p.stderr.decode(errors="replace")[-2000:])
    info["failure"] = (p.stdout[:400] + p.stderr[-400:]).decode(errors="replace")
    return 5, (info, None)


def build_c(a, out):
    if not a.bagc:
        print("bagc_native: --backend c needs --bagc (and --cc)", file=sys.stderr)
        return 2, None
    source = a.source
    if a.elaborated is not None or a.services:  # bagc reads a file: the program with its library, next to the output
        source = out.with_name(out.name + ".sys.bag")
        program = a.elaborated.flat if a.elaborated is not None else a.source.read_bytes()
        source.write_bytes(with_library(program, a.services))
    cmd = [a.bagc, "build", str(source), "-o", str(out), "--cc", a.cc] + (["--cflags", a.cflags] if a.cflags else [])
    if a.services:
        cmd += ["--allow", ",".join(a.services)]
    if a.profile != "bounded":
        cmd += ["--profile", a.profile]
    if a.allocation_budget is not None:
        cmd += ["--allocation-budget", str(a.allocation_budget)]
    if a.call_budget is not None:
        cmd += ["--call-budget", str(a.call_budget)]
    t0 = time.monotonic()
    try:
        p = subprocess.run(cmd, capture_output=True)
    except OSError as exc:
        print(f"bagc_native: cannot run {a.bagc}: {exc}", file=sys.stderr)
        return 5, None
    elapsed = time.monotonic() - t0
    info = {
        "backend": "c",
        "compiler": str(pathlib.Path(a.bagc).resolve()),
        "compiler_sha256": sha(pathlib.Path(a.bagc).read_bytes()),
        "compiler_kind": "bagc0 (C++), C11 emission and an external C compiler (B8 path)",
        "processes_started": [a.bagc, a.cc],
        "c_compiler": a.cc, "cflags": a.cflags,
        "command": " ".join(shlex.quote(x) for x in cmd),
        "compiler_exit_status": p.returncode,
        "elapsed_seconds": round(elapsed, 3),
    }
    if p.returncode == 0 and out.is_file():
        data = out.read_bytes()
        return 0, (info, data)
    text = p.stdout.decode(errors="replace")
    sys.stdout.write(a.elaborated.diagnostic(text) if a.elaborated and p.returncode == 1 else text)
    sys.stderr.write(p.stderr.decode(errors="replace")[-2000:])
    return (1 if p.returncode == 1 else 5), (info, None)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("command", choices=["build", "flat"])
    ap.add_argument("source", type=pathlib.Path)
    ap.add_argument("-o", dest="out", required=True, type=pathlib.Path)
    ap.add_argument("--backend", choices=["native", "c"], default="native")
    ap.add_argument("--target", choices=TARGETS, default=HOST_TARGET)
    ap.add_argument("--compiler")
    ap.add_argument("--bagc")
    ap.add_argument("--cc", default=os.environ.get("CC", "cc"))
    ap.add_argument("--cflags", default="")
    ap.add_argument("--profile", choices=["bounded", "general"], default="bounded")
    ap.add_argument("--allocation-budget", type=int)
    ap.add_argument("--call-budget", type=int)
    ap.add_argument("--generation", default="")
    ap.add_argument("--manifest", type=pathlib.Path)
    ap.add_argument("--allow", default="")
    ap.add_argument("--emit", choices=["exe", "object", "header"], default="exe")
    ap.add_argument("--library", action="store_true")
    ap.add_argument("--lib-prefix", default="")
    ap.add_argument("--ffi-allow", default="")
    ap.add_argument("--fault-injection", action="store_true",
                    help="A2.6b test builds only: add <prefix>_debug_state and <prefix>_debug_inject_fault")
    ap.add_argument("--stack-budget", type=int,
                    help="Embedded library host-stack byte budget (4096..2147483647; default 327680)")
    ap.add_argument("--module-path", action="append", default=[])
    ap.add_argument("--elaborator")
    ap.add_argument("-O", "--opt-level", dest="opt_level", choices=sorted(OPT_PASSES),
                    help="explicit optimization level (A8, experimental): 0 none, 1 reach, 2 scalar, 3 backend; default: historical, none")
    ap.add_argument("--opt-passes", dest="opt_passes",
                    help="qualification-only: explicit space-separated pass list for optimize header")
    ap.add_argument("--opt-report", type=pathlib.Path,
                    help="write the optimizer's per-function decisions to this file (requires -O 1|2|3 or --opt-passes)")
    a = ap.parse_args()
    if a.emit in ("object", "header") and (a.backend != "native" or a.command != "build"):
        ap.error("--emit object and --emit header require build --backend native")
    if a.library and a.emit not in ("object", "header"):
        ap.error("--library requires --emit object or --emit header")
    if a.emit == "header" and not a.library:
        ap.error("--emit header requires --library")
    if a.library and not a.lib_prefix:
        ap.error("--library requires --lib-prefix (each library's lifecycle symbols are prefixed)")
    if a.fault_injection and not a.library:
        ap.error("--fault-injection requires --library")
    if a.stack_budget is not None and (not a.library or a.stack_budget < 4096 or a.stack_budget > 2147483647):
        ap.error("--stack-budget requires --library and a value from 4096 through 2147483647")
    if a.lib_prefix and (a.emit not in ("object", "header") or re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]{0,63}", a.lib_prefix) is None):
        ap.error("--lib-prefix requires object or header output and a C identifier of at most 64 characters")
    if a.ffi_allow and not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*(?:,[A-Za-z_][A-Za-z0-9_]*)*", a.ffi_allow):
        ap.error("--ffi-allow requires comma-separated C identifiers")
    if a.allocation_budget is not None and (a.profile != "general" or a.allocation_budget < 0 or
                                             a.allocation_budget > (1 << 63) - 1):
        ap.error("--allocation-budget requires --profile general and a value from 0 through INT64_MAX")
    if a.call_budget is not None and (a.profile != "general" or a.call_budget < 0 or a.call_budget > 2147483647):
        ap.error("--call-budget requires --profile general and a value from 0 through 2^31 - 1")
    if a.opt_level is not None and a.opt_passes is not None:
        ap.error("-O and --opt-passes are mutually exclusive")
    if a.opt_report and a.opt_level not in ("1", "2", "3") and not (a.opt_passes and a.opt_passes.strip() != "none"):
        ap.error("--opt-report requires -O 1, -O 2, -O 3, or active --opt-passes")
    if (a.opt_level is not None or a.opt_passes is not None) and (a.backend != "native" or a.emit == "header"):
        ap.error("-O/--opt-passes applies to the native backend's executable and object output only")
    a.services = parse_allow(a.allow)
    if not a.source.is_file():
        print(f"bagc_native: no source {a.source}", file=sys.stderr)
        return 2
    a.source = a.source if a.source.is_absolute() else pathlib.Path(os.path.relpath(a.source))
    if a.backend == "c" and a.target != HOST_TARGET:
        print("bagc_native: the C backend builds for the host only", file=sys.stderr)
        return 2
    a.elaborated, status = elaborate(a)
    if a.elaborated is not None:
        a.elaborated.appended = bool(a.services)
    if status != 0:
        return status
    src = a.elaborated.flat if a.elaborated is not None else a.source.read_bytes()
    out = a.out.resolve()
    if a.command == "flat":
        write_atomic(out, src)
        return 0
    manifest = a.manifest or out.with_name(out.name + ".manifest.json")
    if out.exists():
        out.unlink()
    rc, res = build_native(a, with_library(src, a.services)) if a.backend == "native" else build_c(a, out)
    if res is None:
        return rc
    info, data = res
    record = {
        "manifest_version": "b9-1",
        "bagc_revision": git_revision(),
        "generation": a.generation,
        "target": a.target,
        **({"emit": a.emit} if a.emit != "exe" else {}),
        **({"library": True} if a.library else {}),
        **({"lib_prefix": a.lib_prefix} if a.lib_prefix else {}),
        **({"fault_injection": "TEST BUILD: debug hooks present, not a production library"} if a.fault_injection else {}),
        **({"host_stack_budget_bytes": a.stack_budget} if a.stack_budget is not None else {}),
        **({"ffi_allow": [s for s in re.split(r"[,\s]+", a.ffi_allow) if s]} if a.ffi_allow else {}),
        **({"foreign_effects": True} if "foreign" in a.services else {}),
        **({"execution_profile": a.profile,
            "allocation_budget_bytes": a.allocation_budget if a.allocation_budget is not None else "unlimited"}
           if a.profile == "general" else {}),
        "host": platform.platform(),
        "source": str(a.source),
        "source_sha256": sha(src),
        "source_bytes": len(src),
        **({"modules": a.elaborated.manifest()} if a.elaborated is not None else {}),
        "runtime_sources_sha256": runtime_identity() if a.backend == "native" else None,
        "allowed_services": a.services,
        "library_sources_sha256": {p.name: sha(p.read_bytes()) for p in library(a.services)},
        **info,
        "result": "built" if rc == 0 else "failed",
        "output": str(out) if rc == 0 else None,
        "output_sha256": sha(data) if rc == 0 else None,
        "output_bytes": len(data) if rc == 0 else None,
        "time_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    }
    if rc == 0 and a.backend == "native":
        write_atomic(out, data, 0o644 if a.emit == "object" else 0o755)
    elif rc != 0 and out.exists():
        out.unlink()
    manifest.write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")
    print(f"bagc_native: {a.backend} backend, {a.target}: {'built ' + str(out) if rc == 0 else 'FAILED'}"
          f" (manifest {manifest})", file=sys.stderr)
    return rc


if __name__ == "__main__":
    sys.exit(main())
