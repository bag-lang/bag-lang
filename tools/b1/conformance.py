#!/usr/bin/env python3
"""B1 conformance harness.

Runs implementations against the B1 conformance material and reports PASS/FAIL
per check group. It shares no code with the implementations it tests (bagc in
C++, bageval in Python); it only runs them and compares their output with
frozen, hand-derived expectations, or with each other.

Groups for bagc (--bagc):
  lex-tokens    bagc lex vs conformance/b1/lex/*.tokens (exact output + exit status)
  lex-seed      bagc lex vs the lexical outcome of every conformance/b1/cases/*.case
  lex-spans     bagc lex --spans: every span must cover bytes equal to the token text
                (offsets recomputed here from line:col)
  parse-ast     bagc parse vs conformance/b1/parse/*.ast (exact dump; code only for
                rejections, since parse-error positions are unspecified)
  parse-seed    bagc parse vs every seed case: L/P rejections by code, all else parses
  check-seed    bagc check vs every seed case: every L/P/T rejection by code; "ok" for
                return/trap cases (traps are dynamic, not static errors: spec §6.9)
  check-static  bagc check vs conformance/b1/static/*.expect
  ir-valid      bagc ir on every input that checks ok: lowering must produce IR the
                validator accepts (exit 0), and every source-map position must fall
                inside the source file (ADR-0013 §1, §5)
Groups for the reference evaluator (--bageval):
  eval-seed     full outcome of every seed case: return value, trap kind, or reject code
  eval-lex-tokens, eval-parse-ast, eval-check-static
                the same frozen front-end oracles, applied to bageval's own front end
Independent cases (conformance/b1/independent/, another author):
  eval-independent, native-independent   full outcome of every independent case
Native groups (B2-02; --bagc and a C compiler, --cc, default $CC or cc):
  native-seed   bagc emit-c, compile strictly (C11, -Wall -Wextra -Wpedantic -Werror),
                run: exact "return V"/"trap K" line and exit status (0/3) for every
                seed case; rejected programs must be rejected by emit-c with the code
  native-sanitized  the same programs built with ASan+UBSan: same outcome, no reports
  emit-deterministic  emitting twice gives byte-identical C, for every valid input
  native-diff   (also needs --bageval) native outcome equals bageval's on every
                input that passes the static checks
B3 groups (B3-01a; B3-CORE). There is no native back end for B3 yet (B3-01b):
  b3-check-seed, b3-check-independent   bagc check vs conformance/b3/cases and
                  conformance/b3/independent: reject codes; "ok" for return/trap
  b3-eval-seed, b3-eval-independent     bageval full outcome (the only run oracle for B3)
  b3-diff-parse, b3-diff-check          bagc vs bageval on every B3 input
  b3-native-seed, b3-native-independent, b3-native-sanitized, b3-native-diff
                  (B3-01b, ADR-0016) every B3 case compiled strictly and run: expected
                  outcome; under ASan+UBSan; and compared with bageval
  Independent cases a triage found to contradict the spec are listed in
  conformance/b3/independent/TRIAGE.tsv with the outcome the spec gives; the case
  files themselves are never edited.
Build groups (B2-03; --bagc and a C compiler):
  build-programs  conformance/b2/programs: rerun each independent Python oracle,
                  check it matches the expected value, then bagc build, run, and
                  verify the manifest
  build-seed      bagc build every seed and independent case: valid programs run
                  with the expected outcome and a verified manifest; rejected
                  programs fail with their code and leave no executable/manifest
  build-negative  a missing compiler and a failing compiler: exit 5, nothing left
Stack-safety group (--bagc and/or --bageval; a 1 MiB stack emulates the
Windows default, B1-CORE §3.8, ADR-0013 §9):
  stack-1mib    generated 100 000-deep inputs (operator chains, parentheses, unary,
                calls, blocks, else-if chains) must be rejected with P004, never
                crash; with --bagc, the cases at the legal nesting limits go
                through bagc emit-c in half that stack (on POSIX; Windows uses
                bagc.exe's own 1 MiB), and the large-frame seed cases built at
                -O0 must trap/return exactly
Differential groups (both):
  diff-lex, diff-parse, diff-check
                bagc and bageval must agree on every input file in conformance/b1
                (identical token streams / AST dumps; same ok-or-code for check)

Hosts (B3-01c, ADR-0017): every group runs on Linux and Windows. On Windows, a
crash is an NTSTATUS exit code; build-negative uses tools/b1/testcc.c programs
where POSIX uses shell scripts, and adds three PATH-search checks; stack-1mib
checks the PE stack reserve. Checks a host cannot perform are printed as SKIP
lines and never count as passed. --outcomes FILE writes every native outcome
and emitted-C hash for tools/ci/compare_outcomes.py.

Usage: conformance.py [--bagc PATH] [--bageval PATH] [--cc CC] [--work DIR] [--groups g1,g2] [--outcomes FILE]
Default groups: every group the given implementations support.
Exit status 0 iff every selected group passes.
"""

import argparse
import time
import hashlib
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path

try:
    import resource  # POSIX only; on Windows the stack-1mib group checks PE headers instead
except ImportError:
    resource = None

# B3-01c, ADR-0017: the same groups run on Windows. Executables get ".exe"
# there (CreateProcess runs nothing else by a bare path), and a crash is an
# NTSTATUS exit code rather than a signal.
WINDOWS = os.name == "nt"
EXE = ".exe" if WINDOWS else ".bin"


def crash(rc):
    """How a process died abnormally, or None: a signal (POSIX) or an NTSTATUS error (Windows)."""
    if rc is not None and rc < 0:
        return f"killed by signal {-rc}"
    if WINDOWS and rc is not None and rc >= 0xC0000000:
        return f"crashed with NTSTATUS 0x{rc:08X}"
    return None

ROOT = Path(__file__).resolve().parents[2]
PUBLIC_EXPORT = json.loads((ROOT / "PUBLIC-EXPORT.json").read_text(encoding="utf-8")) if (ROOT / "PUBLIC-EXPORT.json").is_file() else {}
CASES = sorted((ROOT / "conformance/b1/cases").glob("*.case"))
LEX = sorted((ROOT / "conformance/b1/lex").glob("*.in"))
B8_LEX = sorted((ROOT / "conformance/b8/lex").glob("*.in"))  # B8-01c: hand-derived B8 token streams
PARSE = sorted((ROOT / "conformance/b1/parse").glob("*.in"))
STATIC = sorted((ROOT / "conformance/b1/static").glob("*.in"))
INDEPENDENT = sorted((ROOT / "conformance/b1/independent").glob("*/*.case"))
# B9-01 (ADR-0025): the native back end's spike corpus, B1 programs with frozen outcomes.
B9_SPIKE = sorted((ROOT / "conformance/b9/spike").glob("*.case"))
# B9-03: native runtime cases (buffer reuse, exact capacity, zero-length buffers, deep large frames).
B9_RUNTIME = sorted((ROOT / "conformance/b9/runtime").glob("*.case"))
# C-01: bounded-profile compatibility probe, separate from B9 and default CI groups.
B10_C01_CASES = sorted((ROOT / "conformance/b10/c01-profile").glob("*.case"))
B3_CASES = sorted((ROOT / "conformance/b3/cases").glob("*.case"))
B3_INDEPENDENT = sorted((ROOT / "conformance/b3/independent").glob("*/*.case"))
B3_INPUTS = B3_CASES + B3_INDEPENDENT
# B3-02 (ADR-0018 PROPOSED): owned buffers. Seed cases (coordinator) and independent cases.
B302_CASES = sorted((ROOT / "conformance/b3-02/cases").glob("*.case"))
B302_INDEPENDENT = sorted((ROOT / "conformance/b3-02/independent").glob("*/*.case"))
B302_INPUTS = B302_CASES + B302_INDEPENDENT

# B8-01 (ADR-0021 PROPOSED): the self-hosting substrate. Cases may be I/O
# programs (B8-CORE §9); tools/b8/run_cases.py owns the case format and protocol.
sys.path.insert(0, str(ROOT / "tools/b8"))
import run_cases as b8  # noqa: E402
B8_CASES = sorted((ROOT / "conformance/b8/cases").glob("*.case"))
B8_INDEPENDENT = sorted((ROOT / "conformance/b8/independent").rglob("*.case"))  # any depth (audit #12)
B8_INPUTS = B8_CASES + B8_INDEPENDENT
B8_TRIAGE = b8.load_triage(ROOT / "conformance/b8/independent/TRIAGE.tsv")
B8_SCALE = sorted((ROOT / "conformance/b8/scale").glob("*.case"))  # correctness only, no timing


def b3_triage():
    """TRIAGE.tsv files: case path (relative to the file's directory), outcome per spec, reason.
    One for B3 (conformance/b3/independent) and one for B3-02 (conformance/b3-02/independent)."""
    t = {}
    for d in ("conformance/b3/independent", "conformance/b3-02/independent"):
        f = ROOT / d / "TRIAGE.tsv"
        if f.is_file():
            for line in f.read_text().splitlines():
                if line.strip() and not line.startswith("#"):
                    path, want, _reason = line.split("\t", 2)
                    t[(ROOT / d / path).resolve()] = want
    return t
ALL_INPUTS = CASES + LEX + PARSE + STATIC + INDEPENDENT
B3_TRIAGE = b3_triage()
MULTI_VIOLATION = set(LEX + PARSE)
CRASHES = []  # (implementation, mode, file, how): any of these fails the run
SKIPS = []  # (group, check, reason): checks this host cannot perform; reported, never PASS
PREREQS = []  # (group, check, reason): checks needing a named privilege this token lacks; reported, never PASS
OUTCOMES = {}  # (tag, input) -> (outcome text, exit, sha256 of emitted C): --outcomes


_INPROC_BAGEVAL = None


def _get_inproc_bageval(eval_path):
    global _INPROC_BAGEVAL
    if Path(eval_path).resolve() != (ROOT / "evaluator/bageval.py").resolve():
        return None
    if _INPROC_BAGEVAL is not None:
        return _INPROC_BAGEVAL
    import importlib.util
    spec = importlib.util.spec_from_file_location("_bag_b1_inproc_bageval", Path(eval_path).resolve())
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    _INPROC_BAGEVAL = mod
    return mod


def _bageval_run_inproc(eval_path, mode, path_str, cwd):
    """CI-R4 Option A: run evaluator/bageval.py lex/parse/check in-process to eliminate ~2,000 Python spawns."""
    if mode not in ("lex", "parse", "check"):
        return None
    mod = _get_inproc_bageval(eval_path)
    if mod is None:
        return None
    old_cwd = os.getcwd()
    try:
        if cwd is not None:
            os.chdir(cwd)
        try:
            with open(path_str, "rb") as fh:
                data = fh.read(mod.MAX_SOURCE + 1)
        except (OSError, MemoryError):
            return None
        program = None
        try:
            if mode != "lex":
                program = mod.elaborate(path_str, data, [])
                if program is not None:
                    data = bytes(program.flat)
            toks = mod.lex(data)
            if mode == "lex":
                out = "".join(("EOF\n" if t.kind == "EOF" else f"{t.kind} {t.text}\n") for t in toks).encode("utf-8")
                return 0, out
            items = mod.Parser(toks).program()
            if mode == "parse":
                return 0, mod.dump_program(items).encode("utf-8")
            mod.check_program(items, frozenset(), ffi_allow=set(), library_mode=False, lib_prefix="")
            return 0, b"ok\n"
        except mod.Reject as r:
            return 1, (mod.reject_line(r, program) + "\n").encode("utf-8")
        except (RecursionError, MemoryError):
            return None
    finally:
        if cwd is not None:
            os.chdir(old_cwd)


class OracleMemo:
    """CI-R4 R4-F16: one evaluation of one program by one evaluator, shared by every group that needs it.

    `*-eval-*` and `*-native-diff` groups, and the b9 groups of each compiler generation, ask the reference
    evaluator for the outcome of the same program. The outcome is a function of the interpreter, the evaluator's
    bytes, the program's name and bytes, and its standard input; these are the key. The implementation under test
    is never memoised. Only a language outcome (exit 0, 1 or 3) is kept: never a timeout, a crash or a resource
    failure. A program that names another module is always evaluated, because the key does not cover that file. Every AUDIT_EVERY-th reuse runs the evaluator again
    and must reproduce the kept bytes; a mismatch is a CRASHES row, which fails the run. That is a sample: a
    single damaged entry can go unaudited, and then shows only as a disagreement with the expected outcome."""

    AUDIT_EVERY = 16
    NAMES_A_MODULE = re.compile(rb"\buse\b|::")

    def __init__(self):
        self.entries, self.evaluator_ids, self.file = {}, {}, None
        self.ran = self.reused = self.audited = 0

    def load(self, file):
        self.file = Path(file)
        if self.file.is_file():
            for line in self.file.read_text(encoding="ascii").splitlines():
                key, rc, out, err = line.split("\t")
                self.entries[key] = (int(rc), bytes.fromhex(out), bytes.fromhex(err))

    def save(self):
        if self.file is not None:
            self.file.write_text("".join(f"{k}\t{rc}\t{out.hex()}\t{err.hex()}\n"
                                         for k, (rc, out, err) in sorted(self.entries.items())),
                                 encoding="ascii", newline="\n")

    def key(self, evaluator, name, cwd, stdin):
        if evaluator not in self.evaluator_ids:
            h = hashlib.sha256(sys.version.encode())
            for part in (Path(evaluator), Path(evaluator).with_name("ffi_tape.py")):
                h.update(hashlib.sha256(part.read_bytes()).digest() if part.is_file() else b"absent")
            self.evaluator_ids[evaluator] = h.digest()
        h = hashlib.sha256(self.evaluator_ids[evaluator])
        for part in (name.encode("utf-8"), (Path(cwd or ".") / name).read_bytes(), stdin):
            h.update(hashlib.sha256(part).digest())
        return h.hexdigest()

    def run(self, evaluator, name, cwd, stdin=b"", timeout=300):
        """(exit, stdout, stderr) of `bageval.py NAME`; raises subprocess.TimeoutExpired as subprocess.run does."""
        key = self.key(evaluator, name, cwd, stdin)
        single_file = not self.NAMES_A_MODULE.search((Path(cwd or ".") / name).read_bytes())
        kept = self.entries.get(key) if single_file else None
        if kept is not None:
            self.reused += 1
            if self.reused % self.AUDIT_EVERY:
                return kept
            self.audited += 1
        p = subprocess.run([sys.executable, evaluator, name], input=stdin, capture_output=True, timeout=timeout, cwd=cwd)
        got = (p.returncode, p.stdout, p.stderr)
        if kept is not None:
            if got != kept:
                CRASHES.append(("bageval", "eval", Path(name), f"a reused outcome was not reproduced: {kept!r:.120} then {got!r:.120}"))
        else:
            self.ran += 1
            if single_file and p.returncode in (0, 1, 3):
                self.entries[key] = got
        return got


MEMO = OracleMemo()


class Impl:
    """How to invoke one implementation in a given mode."""

    def __init__(self, kind, path):
        self.kind, self.path = kind, path

    def run(self, mode, f):
        # Repository inputs are named relative to the repository root, with '/'
        # on every host (B3-01c): emitted C quotes the name, and must be the
        # same bytes on Linux and Windows.
        try:
            name, cwd = Path(f).resolve().relative_to(ROOT).as_posix(), ROOT
        except ValueError:
            name, cwd = str(f), None
        if self.kind == "bagc":
            argv = {"lex": [self.path, "lex"], "spans": [self.path, "lex", "--spans"],
                    "parse": [self.path, "parse"], "check": [self.path, "check"],
                    "ir": [self.path, "ir"], "emit-c": [self.path, "emit-c"]}[mode] + [name]
        else:
            inproc = _bageval_run_inproc(self.path, mode, name, cwd)
            if inproc is not None:
                return inproc
            argv = [sys.executable, self.path] + ([] if mode == "eval" else [f"--{mode}"]) + [name]
        try:
            if self.kind == "bageval" and mode == "eval":
                p = subprocess.CompletedProcess(argv, *MEMO.run(self.path, name, cwd))
            else:
                p = subprocess.run(argv, capture_output=True, timeout=300, cwd=cwd)
        except subprocess.TimeoutExpired:
            # A hang is a failed outcome for this input, never a harness crash: every
            # group compares (exit, output), and exit -1 with "TIMEOUT" matches nothing.
            return -1, b"TIMEOUT after 300 s\n"
        if crash(p.returncode):  # never an acceptable outcome
            CRASHES.append((self.kind, mode, f, crash(p.returncode)))
        return p.returncode, p.stdout


def expectation(case):
    triaged = B3_TRIAGE.get(Path(case).resolve())
    if triaged:
        return triaged
    line = case.read_bytes().split(b"\n", 2)[1].decode("utf-8").strip()
    m = re.fullmatch(r"// expect: (return -?\d+|trap [A-Z_]+|reject [LPT]\d{3})", line)
    if not m:
        raise SystemExit(f"{case.name}: unparsable expect line")
    return m.group(1)


def check_reject(name, rc, out, code):
    if rc != 1 or not out.startswith(code.encode() + b" "):
        return f"{name}: expected {code}, got exit {rc} {out[:50]!r}"
    return None


# ------------------------------------------------------------ frozen oracles

def g_lex_tokens(impl, files=None):
    fails = []
    files = LEX if files is None else files
    for f in files:
        want = f.with_suffix(".tokens").read_bytes()
        rc, out = impl.run("lex", f)
        want_rc = 1 if re.match(rb"L\d{3} ", want) else 0
        if out != want:
            fails.append(f"{f.name}: output differs (got {out[:60]!r})")
        elif rc != want_rc:
            fails.append(f"{f.name}: exit {rc}, expected {want_rc}")
    return len(files), fails


def g_lex_seed(impl):
    fails = []
    for c in CASES:
        e = expectation(c)
        rc, out = impl.run("lex", c)
        if e.startswith("reject L"):
            msg = check_reject(c.name, rc, out, e.split()[1])
            if msg:
                fails.append(msg)
        elif rc != 0:
            fails.append(f"{c.name}: expected to lex, got exit {rc} {out[:40]!r}")
    return len(CASES), fails


def line_starts(data):
    starts = [0]
    for i, b in enumerate(data):
        if b == 0x0A:
            starts.append(i + 1)
    return starts


def g_lex_spans(impl):
    fails, checked = [], 0
    for f in CASES + LEX:
        data = f.read_bytes()
        rc, out = impl.run("spans", f)
        if rc != 0:
            continue  # files with lexical errors have no token spans
        starts = line_starts(data)
        for tok in out.decode("utf-8").splitlines():
            m = re.fullmatch(r"(KW|IDENT|INT|PUNCT|STR|CHAR) (.+) @(\d+):(\d+)\+(\d+)|EOF @(\d+):(\d+)\+0", tok)
            if not m:
                fails.append(f"{f.name}: malformed span line {tok!r}")
                break
            checked += 1
            if m.group(1):
                text, line, col, n = m.group(2).encode(), int(m.group(3)), int(m.group(4)), int(m.group(5))
                off = starts[line - 1] + col - 1
                if n != len(text) or data[off:off + n] != text:
                    fails.append(f"{f.name}: span {line}:{col}+{n} does not cover {text!r}")
            else:
                line, col = int(m.group(6)), int(m.group(7))
                if starts[line - 1] + col - 1 != len(data):
                    fails.append(f"{f.name}: EOF span {line}:{col} is not at end of file")
    return checked, fails


def g_parse_ast(impl):
    fails = []
    for f in PARSE:
        want = f.with_suffix(".ast").read_bytes()
        rc, out = impl.run("parse", f)
        if want.startswith(b"reject "):
            msg = check_reject(f.name, rc, out, want.split()[1].decode())
            if msg:
                fails.append(msg)
        elif rc != 0 or out != want:
            fails.append(f"{f.name}: exit {rc}; got {out[:80]!r}")
    return len(PARSE), fails


def g_parse_seed(impl):
    fails = []
    for c in CASES:
        e = expectation(c)
        rc, out = impl.run("parse", c)
        if e.startswith("reject L") or e.startswith("reject P"):
            msg = check_reject(c.name, rc, out, e.split()[1])
            if msg:
                fails.append(msg)
        elif rc != 0:
            fails.append(f"{c.name}: expected to parse ({e}), got exit {rc} {out[:50]!r}")
    return len(CASES), fails


def g_check_seed(impl, cases=None):
    fails = []
    cases = CASES if cases is None else cases
    for c in cases:
        e = expectation(c)
        rc, out = impl.run("check", c)
        if e.startswith("reject "):
            msg = check_reject(c.name, rc, out, e.split()[1])
            if msg:
                fails.append(msg)
        elif rc != 0 or out != b"ok\n":
            fails.append(f"{c.name}: expected ok ({e}), got exit {rc} {out[:50]!r}")
    return len(cases), fails


def g_check_static(impl):
    fails = []
    for f in STATIC:
        want = f.with_suffix(".expect").read_text().strip()
        rc, out = impl.run("check", f)
        if want.startswith("reject "):
            msg = check_reject(f.name, rc, out, want.split()[1])
            if msg:
                fails.append(msg)
        elif want != "ok" or rc != 0 or out != b"ok\n":
            fails.append(f"{f.name}: expected {want}, got exit {rc} {out[:50]!r}")
    return len(STATIC), fails


def g_ir_valid(impl, inputs=None):
    fails, lowered = [], 0
    for f in ALL_INPUTS if inputs is None else inputs:
        rc, _ = impl.run("check", f)
        if rc != 0:
            continue
        lowered += 1
        rc, out = impl.run("ir", f)
        if rc != 0:
            fails.append(f"{f.parent.name}/{f.name}: bagc ir exit {rc} {out[:60]!r}")
            continue
        lines = f.read_bytes().split(b"\n")
        for m in re.finditer(rb"@(\d+):(\d+)$", out, re.M):
            line, col = int(m.group(1)), int(m.group(2))
            if not (1 <= line <= len(lines) and 1 <= col <= len(lines[line - 1])):
                fails.append(f"{f.parent.name}/{f.name}: IR span @{line}:{col} is outside the source")
                break
        if b"@" not in out:
            fails.append(f"{f.parent.name}/{f.name}: IR carries no source spans")
    return lowered, fails


def g_eval_seed(impl, cases=None):
    fails = []
    want_rc = {"return": 0, "reject": 1, "trap": 3}
    cases = CASES if cases is None else cases
    for c in cases:
        e = expectation(c)
        rc, out = impl.run("eval", c)
        got = out.decode("utf-8", "replace").strip()
        if e.startswith("reject "):
            got = " ".join(got.split()[:2])  # positions are not compared (§8)
        if got != e or rc != want_rc[e.split()[0]]:
            fails.append(f"{c.name}: expected {e}, got exit {rc} {out[:60]!r}")
    return len(cases), fails


# ------------------------------------------------------------ native (B2-02)

STRICT = ["-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
          "-Wno-infinite-recursion",  # ADR-0013: diagnoses legal unbounded B1 recursion, not C defects
          "-O1"]
SANITIZE = STRICT + ["-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
SANITIZER_REPORT = re.compile(rb"runtime error|AddressSanitizer|UndefinedBehaviorSanitizer|LeakSanitizer")


class Native:
    """Emits, compiles and runs programs; caches one build per (file, flag set)."""

    def __init__(self, bagc, cc, work):
        self.bagc, self.cc, self.work = bagc, shlex.split(cc), Path(work)
        self.cache = {}
        self.c_sha = {}

    def build(self, f, flags, tag):
        key = (f, tag)
        if key in self.cache:
            return self.cache[key]
        d = self.work / tag / f.parent.name
        d.mkdir(parents=True, exist_ok=True)
        rc, csrc = self.bagc.run("emit-c", f)
        if rc != 0:
            res = ("rejected", rc, csrc)
        else:
            c = d / (f.name + ".c")
            exe = d / (f.name + ".exe")
            c.write_bytes(csrc)
            # ASan+UBSan builds of large generated functions take minutes on the 2-core
            # reference host (a 256-arm match: ~6 min). A timeout is a failed build for
            # this input, never a harness crash (B8-01 evidence run 7abafdd).
            limit = 1200 if any(fl.startswith("-fsanitize") for fl in flags) else 300
            try:
                p = subprocess.run(self.cc + flags + [str(c), "-o", str(exe)], capture_output=True, timeout=limit)
                res = ("built", exe) if p.returncode == 0 else ("compile-error", p.returncode, p.stderr)
            except subprocess.TimeoutExpired:
                res = ("compile-error", None, f"C compiler timed out after {limit} s".encode())
        self.c_sha[key] = hashlib.sha256(csrc).hexdigest() if rc == 0 else "-"
        self.cache[key] = res
        return res

    def run(self, exe):
        p = subprocess.run([str(exe)], capture_output=True, timeout=120, stdin=subprocess.DEVNULL)
        if crash(p.returncode):
            CRASHES.append(("native", "run", exe, crash(p.returncode)))
        return p.returncode, p.stdout, p.stderr


class NativeB9(Native):
    """B9 (ADR-0025): the native groups, with every program compiled by the Bag-Lang
    native compiler (--native-compiler, the `native` driver of selfhost/): source in,
    executable out, no C and no C compiler. Its standard input is the target line and
    the source; a rejection is its diagnostic on stdout with exit status 1 (as for
    `bagc build`). The flags of a group are ignored: there is no C compiler to give
    them to. c_sha records the executable's hash instead of the emitted C's."""

    def __init__(self, compiler, target, work):
        self.compiler, self.target, self.work = compiler, target, Path(work)
        self.bagc, self.cc = None, []
        self.cache, self.c_sha = {}, {}

    def build(self, f, flags, tag):
        key = (f, tag)
        if key in self.cache:
            return self.cache[key]
        d = self.work / tag / f.parent.name
        d.mkdir(parents=True, exist_ok=True)
        stdin = b"target " + self.target.encode() + b"\n" + Path(f).read_bytes()
        try:
            p = subprocess.run([self.compiler], input=stdin, capture_output=True, timeout=600)
        except subprocess.TimeoutExpired:
            res = ("compile-error", None, b"native compiler timed out after 600 s")
        else:
            if crash(p.returncode):
                CRASHES.append(("bagc-native", "build", f, crash(p.returncode)))
            if p.returncode == 0 and p.stderr == b"return 0\n":
                exe = d / (f.name + EXE)
                exe.write_bytes(p.stdout)
                exe.chmod(0o755)
                res = ("built", exe)
            elif p.returncode == 1 and re.fullmatch(rb"[LPT]\d{3} \d+:\d+\n", p.stdout):
                res = ("rejected", 1, p.stdout)
            else:
                res = ("compile-error", p.returncode, p.stderr[-200:] + p.stdout[:200])
        self.c_sha[key] = hashlib.sha256(res[1].read_bytes()).hexdigest() if res[0] == "built" else "-"
        self.cache[key] = res
        return res


def g_b9_vs_c(b9, native):
    """B9 differential: the native-backend executable and the C-backend executable of
    every input have the same observable behaviour: outcome line, exit status, and for
    I/O programs the exact stdout and stderr bytes (B8-CORE §9.2)."""
    fails, n = [], 0
    for f in ALL_INPUTS + B3_INPUTS + B302_INPUTS:
        n += 1
        a = native_outcome(b9, f, STRICT, "b9-vs-c-native")
        b = native_outcome(native, f, STRICT, "b9-vs-c-c")
        if a[:2] != b[:2]:
            fails.append(f"{f.parent.name}/{f.name}: native backend {a[:2]!r} vs C backend {b[:2]!r}")
    for f in B8_INPUTS:
        n += 1
        c = b8_case(f)
        a = b8_native_outcome(b9, c, STRICT, "b9-vs-c-native")
        b = b8_native_outcome(native, c, STRICT, "b9-vs-c-c")
        ra, rb = OUTCOMES[("b9-vs-c-native", f)][1], OUTCOMES[("b9-vs-c-c", f)][1]
        if a != b or ra != rb:
            fails.append(f"{f.parent.name}/{f.name}: native backend {a[0]} exit {ra} {a[1][:30]!r} vs C backend {b[0]} exit {rb} {b[1][:30]!r}")
    return n, fails


def g_b9_stack(b9, work):
    """B9-05: the nesting stress of stack-1mib through the native compiler, which is itself a
    Bag-Lang program bound by the call-depth limit: every 100 000-deep generated input must be
    rejected with P004 (never a crash, a STACK_LIMIT trap or a hang), and the legal 20 000-deep
    struct chain must compile to an executable that returns 0."""
    fails, n = [], 0
    d = Path(work) / "b9-stress"
    d.mkdir(parents=True, exist_ok=True)
    for name, src in stress_sources():
        f = d / f"{name}.bagsrc"
        f.write_text(src)
        b = b9.build(f, STRICT, "b9-stress")
        n += 1
        if b[0] != "rejected" or b[2].split()[:1] != [b"P004"]:
            fails.append(f"native compiler on {name}: expected P004, got {b[0]} {b[1:]!r:.120}")
    chain = d / "b8-struct-chain.bagsrc"
    depth = 20000
    chain.write_text("".join(f"struct S{k} {{ next: S{k - 1} }}\n" for k in range(depth - 1, 0, -1))
                     + "struct S0 { value: i64 }\nfn main() -> i64 { return 0; }\n")
    b = b9.build(chain, STRICT, "b9-stress")
    n += 1
    if b[0] != "built":
        fails.append(f"native compiler on b8-struct-chain: {b[0]} {b[1:]!r:.120}")
    else:
        rc, out, _ = b9.run(b[1])
        if (rc, out) != (0, b"return 0\n"):
            fails.append(f"b8-struct-chain executable: exit {rc} {out[:40]!r}")
    return n, fails


def native_outcome(native, f, flags, tag):
    """(text, exit) for a program: 'return V' / 'trap K' / 'reject CODE' / an error description."""
    b = native.build(f, flags, tag)
    if b[0] == "rejected":
        res = f"reject {(b[2].split() or [b'?'])[0].decode()}", b[1], b""
    elif b[0] == "compile-error":
        res = f"C compile error: {b[2][:200]!r}", None, b""
    else:
        rc, out, err = native.run(b[1])
        # Exact bytes, then the text: "\r\n" (Windows text mode) is a different outcome.
        text = out.decode("utf-8", "replace")
        res = (text.strip() if text == text.strip() + "\n" else f"malformed output {out[:60]!r}"), rc, err
    OUTCOMES[(tag, f)] = (res[0], res[1], native.c_sha.get((f, tag), "-"))
    return res


def g_native(flags, tag, sanitized=False, cases=None):
    def group(native):
        fails = []
        want_rc = {"return": 0, "trap": 3, "reject": 1}
        todo = CASES if cases is None else cases
        for c in todo:
            e = expectation(c)
            got, rc, err = native_outcome(native, c, flags, tag)
            if got != e or rc != want_rc[e.split()[0]]:
                fails.append(f"{c.name}: expected {e}, got {got!r} exit {rc}")
            elif sanitized and SANITIZER_REPORT.search(err):
                fails.append(f"{c.name}: sanitizer report: {err[:120]!r}")
        return len(todo), fails
    return group


def g_emit_deterministic(native):
    fails, n = [], 0
    for f in ALL_INPUTS + B3_INPUTS + B302_INPUTS:  # determinism covers every implemented input generation
        rc1, a = native.bagc.run("emit-c", f)
        if rc1 != 0:
            continue
        n += 1
        rc2, b = native.bagc.run("emit-c", f)
        if (rc1, a) != (rc2, b):
            fails.append(f"{f.parent.name}/{f.name}: two emissions differ")
    return n, fails


def g_native_diff(native, bageval, inputs=None):
    fails, n = [], 0
    for f in (ALL_INPUTS if inputs is None else inputs):
        rc, _ = bageval.run("check", f)
        if rc != 0:
            continue
        n += 1
        rc_e, out_e = bageval.run("eval", f)
        got, rc_n, _ = native_outcome(native, f, STRICT, "native")
        if got != out_e.decode().strip() or rc_n != rc_e:
            fails.append(f"{f.parent.name}/{f.name}: native {got!r} exit {rc_n} vs bageval {out_e.strip()!r} exit {rc_e}")
    return n, fails


# ------------------------------------------------------------ build (B2-03)

PROGRAMS = sorted((ROOT / "conformance/b2/programs").glob("*.case"))
# B3 real programs (Codex). Set 1 (conformance/b3/programs) is invalid B3 by its
# author's own finding (helpers without a result type) and is not run here.
B3_PROGRAMS = sorted((ROOT / "conformance/b3/programs-2").glob("*.case"))
MANIFEST_KEYS = ["manifest_version", "bagc_revision", "source", "source_sha256", "c_file", "c_sha256",
                 "c_dialect", "compiler", "compiler_path", "compiler_sha256", "compiler_version", "target",
                 "cflags", "compile_command", "working_directory", "compiler_working_directory",
                 "executable", "executable_sha256"]


def expected_revision():
    head = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
    # REL-07: the public source need not be a git checkout; compiler/cmake/revision.cmake then stamps "unknown".
    return head or ("unknown" if PUBLIC_EXPORT else "")


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def verify_manifest(path, source):
    """Independent check of a build manifest. Returns a list of problems."""
    probs = []
    try:
        m = json.loads(Path(path).read_bytes().decode("utf-8"))  # must be valid UTF-8 JSON (RFC 8259)
    except (OSError, ValueError) as e:
        return [f"manifest unreadable: {e}"]
    missing = [k for k in MANIFEST_KEYS if k not in m]
    if missing:
        return [f"manifest lacks {missing}"]
    if m["manifest_version"] != "2":
        probs.append("manifest_version is not 2")
    rev = expected_revision()
    if not (m["bagc_revision"] == rev or m["bagc_revision"] == rev + "-dirty"):
        probs.append(f"bagc_revision {m['bagc_revision']!r} is not HEAD {rev}")
    for key, f in (("source_sha256", source), ("c_sha256", m["c_file"]), ("executable_sha256", m["executable"])):
        try:
            if m[key] != sha(f):
                probs.append(f"{key} does not match the file")
        except OSError:
            probs.append(f"{key}: file {f} missing")
    if not m["compiler_version"] or m["compiler_version"] == "unknown":
        probs.append("compiler_version not captured")
    if not m["target"] or m["target"] == "unknown":
        probs.append("target not captured")
    if m["c_dialect"] != "c11" or "-std=c11" not in m["compile_command"].split():
        probs.append("c_dialect is c11 but the compile command does not select -std=c11")
    try:
        cc_ok = os.path.isabs(m["compiler_path"]) and m["compiler_sha256"] == sha(m["compiler_path"])
    except OSError:
        cc_ok = False
    if not cc_ok:
        probs.append(f"compiler_path {m['compiler_path']!r} is not an absolute path to a binary matching compiler_sha256")
    return probs


def bagc_build(native, f, out, extra=()):
    argv = [native.bagc.path, "build", str(f), "-o", str(out), "--cc", " ".join(native.cc)] + list(extra)
    p = subprocess.run(argv, capture_output=True, timeout=300)
    if crash(p.returncode):
        CRASHES.append(("bagc", "build", f, crash(p.returncode)))
    return p


def build_and_run(native, f, tag):
    d = native.work / tag / f.parent.name
    d.mkdir(parents=True, exist_ok=True)
    exe = d / (f.name + EXE)
    p = bagc_build(native, f, exe)
    return p, exe


def g_build_programs(native, programs=None):
    fails = []
    programs = PROGRAMS if programs is None else programs
    for f in programs:
        e = expectation(f)
        oracle = f.with_name(f.name.replace(".case", ".oracle.py"))
        o = subprocess.run([sys.executable, str(oracle)], capture_output=True, text=True, timeout=300)
        nums = re.findall(r"-?\d+", o.stdout.strip().splitlines()[-1] if o.stdout.strip() else "")
        if o.returncode != 0 or not nums or f"return {nums[-1]}" != e:
            fails.append(f"{f.name}: oracle says {o.stdout.strip()[-60:]!r}, case expects {e}")
            continue
        p, exe = build_and_run(native, f, "build-programs")
        if p.returncode != 0:
            fails.append(f"{f.name}: bagc build exit {p.returncode}: {p.stderr[:120]!r}")
            continue
        r = subprocess.run([str(exe)], capture_output=True, timeout=120, stdin=subprocess.DEVNULL)
        if r.stdout.decode().strip() != e or r.returncode != 0:
            fails.append(f"{f.name}: executable gave {r.stdout[:50]!r} exit {r.returncode}, expected {e}")
        fails += [f"{f.name}: {x}" for x in verify_manifest(str(exe) + ".manifest.json", f)]
    return len(programs), fails


def g_build_seed(native):
    fails = []
    todo = CASES + INDEPENDENT
    want_rc = {"return": 0, "trap": 3}
    for c in todo:
        e = expectation(c)
        p, exe = build_and_run(native, c, "build-seed")
        manifest = Path(str(exe) + ".manifest.json")
        if e.startswith("reject "):
            code = e.split()[1]
            if p.returncode != 1 or not p.stdout.startswith(code.encode() + b" "):
                fails.append(f"{c.name}: expected build to reject with {code}, got exit {p.returncode} {p.stdout[:40]!r}")
            if exe.exists() or manifest.exists():
                fails.append(f"{c.name}: rejected program left an executable or manifest behind")
            continue
        if p.returncode != 0:
            fails.append(f"{c.name}: bagc build exit {p.returncode}: {p.stderr[:120]!r}")
            continue
        r = subprocess.run([str(exe)], capture_output=True, timeout=120, stdin=subprocess.DEVNULL)
        if crash(r.returncode):
            CRASHES.append(("native", "build-seed", c, crash(r.returncode)))
        if r.stdout.decode().strip() != e or r.returncode != want_rc[e.split()[0]]:
            fails.append(f"{c.name}: executable gave {r.stdout[:50]!r} exit {r.returncode}, expected {e}")
        fails += [f"{c.name}: {x}" for x in verify_manifest(manifest, c)]
    return len(todo), fails


def g_build_negative(native):
    """Codex B2-03 review findings, kept as permanent regression tests.

    B3-01c (ADR-0017): the same properties are checked on Windows. Where a
    check needs a stand-in compiler, POSIX uses a shell script and Windows a
    program built from tools/b1/testcc.c; the property tested is the same.
    Checks a host cannot perform are listed as SKIP, never counted as passed."""
    fails = []
    ok_prog = next(c for c in CASES if expectation(c) == "return 42")
    d = native.work / "build-negative"
    d.mkdir(parents=True, exist_ok=True)
    cc = " ".join(native.cc)

    def build(out, *extra, cwd=None, src=ok_prog, cc_cmd=cc, env=None):
        argv = [native.bagc.path, "build", src, "-o", out, "--cc", cc_cmd, *extra]
        p = subprocess.run(argv, capture_output=True, timeout=180, cwd=cwd, env=env)
        if crash(p.returncode):
            CRASHES.append(("bagc", "build-negative", Path(str(src)), crash(p.returncode)))
        return p

    checks = 0

    def expect(name, cond, detail=""):
        nonlocal checks
        checks += 1
        if not cond:
            fails.append(f"{name}: {detail}")

    def skip(name, reason):
        SKIPS.append(("build-negative", name, reason))

    testcc_built = {}

    def testcc(mode, fail_arg=None):
        """A stand-in compiler program (Windows; tools/b1/testcc.c)."""
        key = (mode, fail_arg)
        if key not in testcc_built:
            exe = d / f"testcc-{mode.lower()}{'-' + fail_arg.strip('-') if fail_arg else ''}.exe"
            flags = [f"-DTESTCC_{mode}"] + ([f'-DTESTCC_FAIL_ARG="{fail_arg}"'] if fail_arg else [])
            p = subprocess.run(native.cc + ["-std=c11", "-O1"] + flags + [str(ROOT / "tools/b1/testcc.c"), "-o", str(exe)],
                               capture_output=True, timeout=300)
            if p.returncode != 0:
                raise RuntimeError(f"cannot build testcc {mode}: {p.stderr[:200]!r}")
            testcc_built[key] = str(exe)
        return testcc_built[key]

    # 1. a missing compiler
    exe = d / f"missing{EXE}"
    p = build(str(exe), cc_cmd=str(d / "no-such-compiler"))
    expect("missing compiler", p.returncode == 5 and not exe.exists() and not Path(str(exe) + ".manifest.json").exists(),
           f"exit {p.returncode}")
    # 2. the compiler rejects the flags
    exe = d / f"badflag{EXE}"
    p = build(str(exe), "--cflags", "--definitely-not-a-flag-bag")
    expect("failing compiler", p.returncode == 5 and not exe.exists(), f"exit {p.returncode}")
    # 3. (F1) shell syntax in --cc must not run: argv, not a shell (sh on POSIX, cmd.exe on Windows)
    marker = d / "SHELL_RAN"
    for inject in (f"{cc}; touch {marker}", f"{cc} & echo x > {marker}", f"{cc} | echo x > {marker}"):
        p = build(str(d / f"inject{EXE}"), cc_cmd=inject)
        expect(f"--cc shell syntax {inject[len(cc):len(cc) + 3]!r}", not marker.exists() and p.returncode == 5,
               f"marker created={marker.exists()} exit {p.returncode}")
    # 4. (F3) an output path starting with '-'
    lead = f"-leading{EXE}"
    p = build(lead, cwd=d)
    r = subprocess.run([str(d / lead)], capture_output=True, timeout=60) if (d / lead).exists() else None
    expect("leading-dash output", p.returncode == 0 and r is not None and r.stdout == b"return 42\n",
           f"exit {p.returncode} {p.stderr[-120:]!r}")
    # 5. (F6) a 'compiler' that succeeds but writes nothing, with a stale executable in place
    stale = d / f"stale{EXE}"
    stale.write_bytes(b"old executable")
    p = build(str(stale), cc_cmd=testcc("NOOUT") if WINDOWS else "true")
    expect("no fresh output", p.returncode == 5 and stale.read_bytes() == b"old executable"
           and not Path(str(stale) + ".manifest.json").exists(), f"exit {p.returncode}")
    # 6. (F7) a failed rebuild leaves the previous consistent build untouched
    good = d / f"good{EXE}"
    p1 = build(str(good))
    before = {x: Path(str(good) + x).read_bytes() for x in ("", ".c", ".manifest.json")} if p1.returncode == 0 else None
    p2 = build(str(good), "--cflags", "--definitely-not-a-flag-bag")
    after = {x: Path(str(good) + x).read_bytes() for x in ("", ".c", ".manifest.json")} if p1.returncode == 0 else None
    expect("failed rebuild keeps previous build", p1.returncode == 0 and p2.returncode == 5 and before == after
           and Path(str(good) + ".failed.c").exists() and not verify_manifest(str(good) + ".manifest.json", ok_prog),
           f"exits {p1.returncode}/{p2.returncode}")
    # 7. (F8) a hung compiler is killed by --timeout
    if WINDOWS:
        hang = testcc("HANG")
    else:
        hang = d / "hang-cc"
        hang.write_text("#!/bin/sh\nsleep 60\n")
        hang.chmod(0o755)
    t0 = time.monotonic()
    p = build(str(d / f"hang{EXE}"), "--timeout", "2", cc_cmd=str(hang))
    took = time.monotonic() - t0
    expect("compiler timeout", p.returncode == 5 and took < 30 and b"timed out" in p.stderr, f"exit {p.returncode} after {took:.1f}s")
    # 8. (F5) a source path that is not valid UTF-8 still yields a valid UTF-8 JSON
    # manifest. Windows names are UTF-16: the counterpart is a lone surrogate,
    # which bagc holds as WTF-8 (ADR-0017 D3) and must flag the same way.
    if WINDOWS:
        odd = d / "source-\udcff.case"
    else:
        odd = Path(os.fsencode(str(d)) .decode("utf-8", "surrogateescape") + "/source-\udcff.case")
    try:
        odd.write_bytes(ok_prog.read_bytes())
    except (OSError, UnicodeError) as e:
        skip("non-UTF-8 source path", f"cannot create the file: {e}")
    else:
        exe = d / f"utf8{EXE}"
        p = build(str(exe), src=str(odd))
        problems = verify_manifest(str(exe) + ".manifest.json", odd) if p.returncode == 0 else ["build failed"]
        # The bytes bagc holds for the name: POSIX bytes, or WTF-8 on Windows.
        raw = str(odd).encode("utf-8", "surrogatepass") if WINDOWS else os.fsencode(str(odd))
        want_text = str(odd).replace("\udcff", "\ufffd") if WINDOWS else raw.decode("utf-8", "replace")
        m = json.loads(Path(str(exe) + ".manifest.json").read_bytes().decode("utf-8")) if p.returncode == 0 else {}
        exact = m.get("source_hex") == raw.hex() and m.get("source") == want_text
        expect("non-UTF-8 source path", p.returncode == 0 and not problems and exact,
               f"exit {p.returncode} {problems} source={m.get('source')!r} hex={m.get('source_hex')} {p.stderr[-160:]!r}")

    # --- Codex verification of the rewrite (VERIFY-B2-03 new findings 1-5) ---
    import shutil
    real_cc = shutil.which(native.cc[0]) or native.cc[0]
    cc_rest = " ".join(native.cc[1:])

    def wrapper(name, body):
        w = d / name
        w.write_text("#!/bin/sh\n" + body + "\n")
        w.chmod(0o755)
        return str(w)

    def no_staging_left(out):
        return not list(Path(out).parent.glob(Path(out).name + ".bagc-*"))

    # A successful link must remove its private staging directory, including
    # toolchain sidecars such as the PDB emitted by Zig/LLD on Windows.
    stage_clean = d / f"stage-clean{EXE}"
    p = build(str(stage_clean))
    leftovers = list(Path(stage_clean).parent.glob(Path(stage_clean).name + ".bagc-*"))
    expect("successful build removes staging artifacts", p.returncode == 0 and stage_clean.is_file() and not leftovers,
           f"exit {p.returncode}; leftover={[x.name for x in leftovers]}")

    def prereq(name, error):
        PREREQS.append(("build-negative", name, f"SeCreateSymbolicLinkPrivilege or Developer Mode needed: {error}"))

    # N1. a pre-existing symlink at the output is replaced, never written through
    victim = d / "symlink-victim"
    victim.write_bytes(b"must stay unchanged")
    link = d / f"link{EXE}"
    if link.is_symlink() or link.exists():
        link.unlink()
    try:
        link.symlink_to(victim)
    except OSError as e:  # Windows without Developer Mode or SeCreateSymbolicLinkPrivilege
        if not WINDOWS:
            skip("output symlink replaced, target untouched", f"cannot create a symlink here: {e}")
        else:
            prereq("output symlink replaced, target untouched", e)
    else:
        p = build(str(link))
        expect("output symlink replaced, target untouched", p.returncode == 0 and not link.is_symlink()
               and victim.read_bytes() == b"must stay unchanged" and no_staging_left(link), f"exit {p.returncode}")
    # N1b (B3-01c review). A symlink to a directory is a link too: it is replaced, its target untouched.
    target_dir = d / "symlink-dir-target"
    target_dir.mkdir(exist_ok=True)
    dlink = d / f"dirlink{EXE}"
    if dlink.is_symlink() or dlink.exists():
        dlink.unlink()
    try:
        dlink.symlink_to(target_dir, target_is_directory=True)
    except OSError as e:
        if not WINDOWS:
            skip("directory symlink replaced", f"cannot create a symlink here: {e}")
        else:
            prereq("directory symlink replaced", e)
    else:
        p = build(str(dlink))
        expect("directory symlink replaced", p.returncode == 0 and not dlink.is_symlink() and dlink.is_file()
               and target_dir.is_dir() and no_staging_left(dlink), f"exit {p.returncode} {p.stderr[-160:]!r}")
    # N1c (Q1-03). The same security property on a reparse point that needs no privilege, so every Windows
    # token runs this path: the compiler must never write through a directory junction at the output.
    # bagc refuses it as an existing directory, leaving both the junction and its target as they were.
    # (A directory symlink is replaced, N1b: the two differ, and neither writes through.)
    if WINDOWS:
        junction_target = d / "junction-target"
        junction_target.mkdir(exist_ok=True)
        (junction_target / "keep").write_bytes(b"must stay")
        junction = d / f"junction{EXE}"
        if os.path.lexists(junction):
            subprocess.run(["cmd", "/c", "rmdir", str(junction)], capture_output=True)
        made = subprocess.run(["cmd", "/c", "mklink", "/J", str(junction), str(junction_target)], capture_output=True, text=True)
        if made.returncode != 0:
            skip("directory junction not written through", f"mklink /J failed: {made.stdout} {made.stderr}")
        else:
            p = build(str(junction))
            written = sorted(x.name for x in junction_target.iterdir())
            expect("directory junction not written through", p.returncode == 2 and os.path.isjunction(junction)
                   and written == ["keep"] and (junction_target / "keep").read_bytes() == b"must stay" and no_staging_left(junction),
                   f"exit {p.returncode} target {written} {p.stderr[-120:]!r}")
    # Q1 (B3-01c review). A compiler whose path contains spaces is named with
    # double quotes in --cc; an unbalanced quote is a usage error.
    spaced = d / "cc dir with space"
    spaced.mkdir(exist_ok=True)
    if WINDOWS:
        quoted_cc = spaced / "fake cc.exe"
        shutil.copyfile(testcc("FAKE"), quoted_cc)
        cc_arg = f'"{quoted_cc}"'
    else:
        quoted_cc = spaced / "my cc"
        quoted_cc.write_text(f'#!/bin/sh\nexec "{real_cc}" {cc_rest} "$@"\n')
        quoted_cc.chmod(0o755)
        cc_arg = f'"{quoted_cc}"'
    exe = d / f"quoted{EXE}"
    p = build(str(exe), cc_cmd=cc_arg)
    try:
        m = json.loads(Path(str(exe) + ".manifest.json").read_bytes().decode("utf-8")) if p.returncode == 0 else {}
    except (OSError, ValueError):
        m = {}
    expect("quoted compiler path with spaces", p.returncode == 0 and m.get("compiler_sha256") == sha(quoted_cc)
           and os.path.normcase(m.get("compiler_path", "")) == os.path.normcase(str(quoted_cc)),
           f"exit {p.returncode} {m.get('compiler_path')!r} {p.stderr[-160:]!r}")
    if WINDOWS:
        # Exercise the executable path itself through the UTF-16/WTF-8 argv
        # boundary; the separate source-path test below does not cover --cc.
        unicode_dir = d / "cc café λ"
        unicode_dir.mkdir(exist_ok=True)
        unicode_cc = unicode_dir / "fake compiler é.exe"
        shutil.copyfile(testcc("FAKE"), unicode_cc)
        unicode_out = d / f"compiler-unicode{EXE}"
        p = build(str(unicode_out), cc_cmd=f'"{unicode_cc}"')
        try:
            um = json.loads(Path(str(unicode_out) + ".manifest.json").read_bytes().decode("utf-8")) if p.returncode == 0 else {}
        except (OSError, ValueError):
            um = {}
        expect("quoted compiler path with non-ASCII characters",
               p.returncode == 0 and um.get("compiler_sha256") == sha(unicode_cc)
               and os.path.normcase(um.get("compiler_path", "")) == os.path.normcase(str(unicode_cc)),
               f"exit {p.returncode} {um.get('compiler_path')!r} {p.stderr[-160:]!r}")
        # Pass a second --cc token that must arrive as one argv element. The
        # fixture exits 1 only when it sees this exact value; if append_arg
        # omits Windows quoting, the token is split and the fake compiler
        # succeeds, so the check catches the quoting mutant.
        spaced_arg = "bag-argument with spaces"
        arg_cc = testcc("FAKE", spaced_arg)
        arg_out = d / f"compiler-arg{EXE}"
        p = build(str(arg_out), cc_cmd=f'"{arg_cc}" "{spaced_arg}"')
        expect("compiler argument with spaces remains one argv element",
               p.returncode == 5 and not arg_out.exists() and Path(str(arg_out) + ".failed.c").is_file(),
               f"exit {p.returncode} output={arg_out.exists()} failed_c={Path(str(arg_out) + '.failed.c').exists()}")
    p = build(str(d / f"unbalanced{EXE}"), cc_cmd=f'"{quoted_cc}')
    expect("unbalanced quote in --cc", p.returncode == 2 and not (d / f"unbalanced{EXE}").exists(), f"exit {p.returncode}")
    # N2. a commit that cannot complete leaves no new executable and nothing staged
    blocked = d / f"blocked{EXE}"
    Path(str(blocked) + ".c").mkdir(exist_ok=True)
    (Path(str(blocked) + ".c") / "keep").write_text("x")
    p = build(str(blocked))
    expect("non-file in the way refuses before compiling", p.returncode == 2 and not blocked.exists()
           and no_staging_left(blocked), f"exit {p.returncode}")
    # N3. a timeout kills the compiler's whole process tree
    if WINDOWS:
        w = testcc("SPAWN")
        marker = Path(w + ".survived")
    else:
        marker = d / "descendant-survived"
        w = wrapper("spawning-cc", f"(sleep 2; echo survived > '{marker}') &\nwait")
    p = build(str(d / f"tree{EXE}"), "--timeout", "1", cc_cmd=w)
    time.sleep(3)
    expect("timeout kills descendants", p.returncode == 5 and not marker.exists(), f"exit {p.returncode} marker={marker.exists()}")
    # N4. a failing (or timed-out: the same check) identity probe fails the build
    # instead of writing 'unknown'. The probe fails at once, so no timing is involved.
    for probe in ("--version", "-dumpmachine"):
        if WINDOWS:
            w = testcc("FAKE", probe)
        else:
            w = wrapper("bad-identity-cc", f'for a in "$@"; do [ "$a" = "{probe}" ] && exit 1; done\n'
                        f'exec "{real_cc}" {cc_rest} "$@"')
        exe = d / f"identity{EXE}"
        p = build(str(exe), cc_cmd=w)
        expect(f"identity probe {probe} fails", p.returncode == 5 and b"identity probe" in p.stderr and not exe.exists()
               and not Path(str(exe) + ".manifest.json").exists(), f"exit {p.returncode} {p.stderr[-100:]!r}")
    local = d / "pathdir"
    local.mkdir(exist_ok=True)
    if not WINDOWS:
        # N5. a compiler found through a trailing empty PATH component is still identified
        w = local / "local-cc"
        w.write_text(f'#!/bin/sh\nexec "{real_cc}" {cc_rest} "$@"\n')
        w.chmod(0o755)
        env = dict(os.environ, PATH="/usr/bin:/bin:")
        exe = local / "resolved.bin"
        p = subprocess.run([native.bagc.path, "build", str(ok_prog), "-o", str(exe), "--cc", "local-cc"],
                           capture_output=True, timeout=180, cwd=local, env=env)
        problems = verify_manifest(str(exe) + ".manifest.json", ok_prog) if p.returncode == 0 else ["build failed"]
        expect("trailing empty PATH component", p.returncode == 0 and not problems, f"exit {p.returncode} {problems}")
    else:
        # W1-W3 (ADR-0017 D2): PATH search on Windows. A compiler found on PATH is
        # identified by the file that ran; the current directory is never searched;
        # a batch file is never run, even when named exactly.
        fake = Path(testcc("FAKE"))
        shutil.copyfile(fake, local / "pathcc.exe")
        exe = d / f"resolved{EXE}"
        env = dict(os.environ, PATH=str(local) + ";" + os.environ.get("PATH", ""))
        p = build(str(exe), cc_cmd="pathcc", env=env)
        try:
            m = json.loads(Path(str(exe) + ".manifest.json").read_bytes().decode("utf-8")) if p.returncode == 0 else {}
        except (OSError, ValueError):
            m = {}
        expect("compiler found on PATH is identified",
               p.returncode == 0 and os.path.normcase(m.get("compiler_path", "")) == os.path.normcase(str(local / "pathcc.exe"))
               and m.get("compiler_sha256") == sha(local / "pathcc.exe"), f"exit {p.returncode} {m.get('compiler_path')!r}")
        cwd_only = d / "cwdonly"
        cwd_only.mkdir(exist_ok=True)
        shutil.copyfile(fake, cwd_only / "cwdcc.exe")
        exe = d / f"cwd{EXE}"
        p = build(str(exe), cc_cmd="cwdcc", cwd=cwd_only)
        expect("current directory is not searched", p.returncode == 5 and not exe.exists(), f"exit {p.returncode}")
        for entry in (".", "cwdonly", ""):  # relative PATH entries would mean the current directory (review finding 3)
            env_rel = dict(os.environ, PATH=entry + ";" + os.environ.get("PATH", ""))
            p = build(str(exe), cc_cmd="cwdcc", cwd=cwd_only if entry != "cwdonly" else d, env=env_rel)
            expect(f"relative PATH entry {entry!r} is not searched", p.returncode == 5 and not exe.exists(), f"exit {p.returncode}")
        bat_marker = d / "BATCH_RAN"
        (local / "evilcc.bat").write_text(f"@echo off\r\necho x > \"{bat_marker}\"\r\n")
        for name in ("evilcc.bat", str(local / "evilcc.bat"), "evilcc"):
            bat_marker.unlink(missing_ok=True)
            p = build(str(d / f"bat{EXE}"), cc_cmd=name, env=env)
            resolver_rejected = b"no .exe or .com program found for it" in p.stderr
            expect(f"batch file rejected by executable resolver ({name})",
                   p.returncode == 5 and resolver_rejected and not bat_marker.exists(),
                   f"exit {p.returncode} resolver_diagnostic={resolver_rejected} marker={bat_marker.exists()}")
    # B3-01c: paths with spaces and shell/cmd.exe metacharacters reach the
    # compiler intact, and the manifest still verifies.
    odd_dir = d / "sp ace & ^ % ! ( ) ;"
    try:
        odd_dir.mkdir(exist_ok=True)
        shutil.copyfile(ok_prog, odd_dir / "prog with space.case")
    except OSError as e:
        skip("paths with spaces and metacharacters", f"cannot create the directory: {e}")
    else:
        exe = odd_dir / f"out put{EXE}"
        p = build(str(exe), src=str(odd_dir / "prog with space.case"))
        r = subprocess.run([str(exe)], capture_output=True, timeout=60) if exe.exists() else None
        problems = verify_manifest(str(exe) + ".manifest.json", odd_dir / "prog with space.case") if p.returncode == 0 else ["build failed"]
        expect("paths with spaces and metacharacters", p.returncode == 0 and r is not None and r.stdout == b"return 42\n"
               and not problems, f"exit {p.returncode} {problems} {p.stderr[-160:]!r}")
    # A focused regression for Windows linkers that interpret `%` in an
    # absolute output path. The compiler writes only inside the private stage.
    percent_dir = d / "percent%path"
    try:
        percent_dir.mkdir(exist_ok=True)
        shutil.copyfile(ok_prog, percent_dir / "percent.case")
    except OSError as e:
        skip("percent in output path", f"cannot create the directory: {e}")
    else:
        exe = percent_dir / f"out%put{EXE}"
        p = build(str(exe), src=str(percent_dir / "percent.case"))
        r = subprocess.run([str(exe)], capture_output=True, timeout=60) if exe.exists() else None
        problems = (verify_manifest(str(exe) + ".manifest.json", percent_dir / "percent.case")
                    if p.returncode == 0 else ["build failed"])
        expect("percent in output path", p.returncode == 0 and r is not None and r.stdout == b"return 42\n"
               and not problems, f"exit {p.returncode} {problems} {p.stderr[-160:]!r}")
    return checks, fails


# ------------------------------------------------------------ stack safety

ONE_MIB = 1 << 20


def small_stack():
    resource.setrlimit(resource.RLIMIT_STACK, (ONE_MIB, ONE_MIB))
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def half_stack():
    resource.setrlimit(resource.RLIMIT_STACK, (ONE_MIB // 2, ONE_MIB // 2))
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def pe_stack_reserve(path):
    """SizeOfStackReserve of a PE executable: the main thread's stack on Windows."""
    import struct
    b = Path(path).read_bytes()
    pe = struct.unpack_from("<I", b, 0x3C)[0]
    if b[pe:pe + 4] != b"PE\0\0":
        raise ValueError(f"{path} is not a PE executable")
    opt = pe + 24
    pe32plus = struct.unpack_from("<H", b, opt)[0] == 0x20B
    return struct.unpack_from("<Q" if pe32plus else "<I", b, opt + 72)[0]


# On Windows a process's main stack is fixed at link time, not by a limit set
# on the child: the group checks that the executables really have 1 MiB.
SPAWN_SMALL_STACK = {} if WINDOWS else {"preexec_fn": small_stack}
WIN_STACK_FLAG = ["-Wl,--stack,1048576"] if WINDOWS else []


def stress_sources(n=100000):
    yield "and-chain", "fn main() -> i64 {\n    if " + " && ".join(["true"] * n) + " {\n        return 1;\n    }\n    return 0;\n}\n"
    yield "parentheses", "fn main() -> i64 {\n    return " + "(" * n + "1" + ")" * n + ";\n}\n"
    yield "unary", "fn main() -> i64 {\n    return " + "- " * n + "1;\n}\n"
    yield "calls", "fn f(x: i64) -> i64 {\n    return x;\n}\nfn main() -> i64 {\n    return " + "f(" * (n // 10) + "1" + ")" * (n // 10) + ";\n}\n"
    yield "blocks", "fn main() -> i64 {\n" + "{\n" * (n // 20) + "return 7;\n" + "}\n" * (n // 20) + "}\n"
    chain = "".join(f" else if n == {j} {{ return {j}; }}" for j in range(1, n // 20))
    yield "else-if", "fn f(n: i64) -> i64 {\n    if n == 0 { return 0; }" + chain + " else { return -1; }\n}\nfn main() -> i64 {\n    return f(5);\n}\n"
    # B3-CORE section 3.7: every new recursive production must also be guarded.
    yield "b3-index", "fn main() -> i64 {\n    let a = [0];\n    return " + "a[" * n + "0" + "]" * n + ";\n}\n"
    yield "b3-array-literal", "fn main() -> i64 {\n    let a = " + "[" * n + "1" + "]" * n + ";\n    return 0;\n}\n"
    yield "b3-bitnot", "fn main() -> i64 {\n    let x: u8 = " + "~" * n + "1;\n    return 0;\n}\n"
    yield "b3-len", "fn main() -> i64 {\n    let a = [0];\n    return " + "len(" * n + "a" + ")" * n + ";\n}\n"
    yield "b3-as-chain", "fn main() -> i64 {\n    return 1" + " as i64" * n + ";\n}\n"
    yield "b3-try", ("error E { A = 1 }\nfn f(x: i64) -> i64 ! E {\n    return x;\n}\nfn g() -> i64 ! E {\n    return "
                     + "try f(" * (n // 10) + "1" + ")" * (n // 10) + ";\n}\nfn main() -> i64 {\n    return 0;\n}\n")
    yield "b3-for", "fn main() -> i64 {\n" + "".join(f"for v{k} in 0..1 {{\n" for k in range(n // 20)) + "}\n" * (n // 20) + "return 0;\n}\n"


def g_stack_1mib(impls, native, work):
    fails, n = [], 0
    d = Path(work) / "stress"
    d.mkdir(parents=True, exist_ok=True)
    if WINDOWS:
        for impl in impls:
            if impl.kind == "bagc":
                n += 1
                if pe_stack_reserve(impl.path) != ONE_MIB:
                    fails.append(f"bagc main stack is {pe_stack_reserve(impl.path)} bytes, not 1 MiB (ADR-0017 D5)")
            else:  # bageval runs in a platform-sized worker thread
                SKIPS.append(("stack-1mib", "bageval main stack", "bageval sets its own thread stack; nothing to emulate"))
    for name, src in stress_sources():
        f = d / f"{name}.bagsrc"
        f.write_text(src)
        for impl in impls:
            argv = [impl.path, "check", str(f)] if impl.kind == "bagc" else [sys.executable, impl.path, str(f)]
            p = subprocess.run(argv, capture_output=True, timeout=600, **SPAWN_SMALL_STACK)
            n += 1
            out = p.stdout.decode("utf-8", "replace")
            if crash(p.returncode):
                CRASHES.append((impl.kind, "stack-1mib", f, crash(p.returncode)))
                fails.append(f"{impl.kind} {name}: {crash(p.returncode)}")
            elif p.returncode != 1 or "P004" not in out.split()[:2]:
                fails.append(f"{impl.kind} {name}: expected P004, got exit {p.returncode} {out[:50]!r}")
    # B8 (Luna B8-01b review #1): a legal 20 000-deep struct chain must check,
    # lower and evaluate under a 1 MiB stack without crashing.
    chain = d / "b8-struct-chain.bagsrc"
    depth = 20000
    chain.write_text("".join(f"struct S{k} {{ next: S{k - 1} }}\n" for k in range(depth - 1, 0, -1))
                     + "struct S0 { value: i64 }\nfn main() -> i64 { return 0; }\n")
    for impl in impls:
        argv = [impl.path, "ir", str(chain)] if impl.kind == "bagc" else [sys.executable, impl.path, str(chain)]
        p = subprocess.run(argv, capture_output=True, timeout=600, **SPAWN_SMALL_STACK)
        n += 1
        if crash(p.returncode):
            CRASHES.append((impl.kind, "stack-1mib", chain, crash(p.returncode)))
            fails.append(f"{impl.kind} b8-struct-chain: {crash(p.returncode)}")
        elif p.returncode != 0 or (impl.kind == "bageval" and p.stdout.strip() != b"return 0"):
            fails.append(f"{impl.kind} b8-struct-chain: exit {p.returncode} {p.stdout[:50]!r}")
    # The legal nesting limits (B1-CORE section 3.8) through every bagc phase.
    # POSIX runs them in half the budget: Windows x64 frames are larger, and
    # at ae94eb0 a Linux bagc fit depth-256 calls in 1 MiB while bagc.exe
    # overflowed its 1 MiB stack in `bagc ir` (B8-06 Windows run).
    limit_cases = [ROOT / "conformance/b1/cases" / n for n in (
        "082-expr-depth-256-parentheses-ok.case", "084-expr-depth-256-and-chain-ok.case",
        "086-expr-depth-256-unary-ok.case", "088-expr-depth-256-calls-ok.case",
        "090-block-nesting-128-ok.case", "092-else-if-chain-level-128-ok.case")]
    spawn = SPAWN_SMALL_STACK if WINDOWS else {"preexec_fn": half_stack}
    for impl in impls:
        if impl.kind != "bagc":
            continue
        for f in limit_cases:
            p = subprocess.run([impl.path, "emit-c", str(f)], capture_output=True, timeout=600, **spawn)
            n += 1
            if crash(p.returncode):
                CRASHES.append((impl.kind, "stack-1mib", f, crash(p.returncode)))
                fails.append(f"bagc emit-c {f.name}: {crash(p.returncode)}")
            elif p.returncode != 0:
                fails.append(f"bagc emit-c {f.name}: exit {p.returncode} {p.stdout[:50]!r}")
    if native is not None:
        for c in CASES:
            if "large-frames" not in c.name:
                continue
            b = native.build(c, [fl for fl in STRICT if fl != "-O1"] + ["-O0"] + WIN_STACK_FLAG, "native-O0")
            n += 1
            if b[0] != "built":
                fails.append(f"{c.name}: did not build at -O0: {b}")
                continue
            if WINDOWS and pe_stack_reserve(b[1]) != ONE_MIB:
                fails.append(f"{c.name}: -Wl,--stack did not give a 1 MiB main stack")
                continue
            p = subprocess.run([str(b[1])], capture_output=True, timeout=120, **SPAWN_SMALL_STACK)
            if crash(p.returncode):
                CRASHES.append(("native", "stack-1mib", c, crash(p.returncode)))
            e = expectation(c)
            if p.stdout.decode().strip() != e:
                fails.append(f"{c.name} (-O0, 1 MiB stack): expected {e}, got exit {p.returncode} {p.stdout[:40]!r}")
    return n, fails


# ------------------------------------------------------------ B8-01

def b8_case(f):
    c = b8.Case(f, B8_TRIAGE)
    if c.malformed:
        raise SystemExit(f"{f}: stdin/stdout headers on a program that is not an I/O program (B8-CORE §9.3)")
    return c


def g_b8_check(impl, cases):
    fails = []
    for f in cases:
        c = b8_case(f)
        rc, out = impl.run("check", f)
        if c.expect.startswith("reject "):
            msg = check_reject(f.name, rc, out, c.expect.split()[1])
            if msg:
                fails.append(msg)
        elif rc != 0 or out != b"ok\n":
            fails.append(f"{f.parent.name}/{f.name}: expected ok ({c.expect}), got exit {rc} {out[:50]!r}")
    return len(cases), fails


def b8_eval_outcome(impl, c):
    rc, out = impl.run("check", c.path)  # B8 §9.2: an I/O program's `return 1` also exits 1
    if rc == 1 and re.fullmatch(rb"[LPT]\d{3} \d+:\d+\n", out):
        return f"reject {out.split()[0].decode()}", b""
    if rc != 0 or out != b"ok\n":  # a broken --check is a failure, never a pass (audit #2)
        return f"bageval --check gave exit {rc} {out[:40]!r}", b""
    try:
        p = subprocess.CompletedProcess([], *MEMO.run(impl.path, str(c.path), None, c.stdin))
    except subprocess.TimeoutExpired:
        return "TIMEOUT (no outcome)", b""
    if crash(p.returncode):
        CRASHES.append(("bageval", "eval", c.path, crash(p.returncode)))
    return b8.outcome(p.returncode, p.stdout, p.stderr, c.io)


def b8_native_outcome(native, c, flags, tag):
    b = native.build(c.path, flags, tag)
    if b[0] == "rejected":
        res = (f"reject {(b[2].split() or [b'?'])[0].decode()}", b"", b"", b[1])  # bagc's status, as native_outcome
    elif b[0] == "compile-error":
        res = (f"C compile error: {b[2][:200]!r}", b"", b"")
    else:
        try:
            p = subprocess.run([str(b[1])], input=c.stdin, capture_output=True, timeout=120)
        except subprocess.TimeoutExpired:
            res = ("TIMEOUT (no outcome)", b"", b"")
        else:
            if crash(p.returncode):
                CRASHES.append(("native", "run", c.path, crash(p.returncode)))
            got, data = b8.outcome(p.returncode, p.stdout, p.stderr, c.io)
            res = (got, data, p.stderr, p.returncode)
    rc = res[3] if len(res) > 3 else None  # the process status, recorded for cross-host comparison (audit #9)
    OUTCOMES[(tag, c.path)] = (res[0] + (f" stdout-sha256={hashlib.sha256(res[1]).hexdigest()}" if c.io else ""),
                               rc, native.c_sha.get((c.path, tag), "-"))
    return res[:3]


def g_b8_eval(cases):
    def group(impl):
        fails = []
        for f in cases:
            c = b8_case(f)
            got, data = b8_eval_outcome(impl, c)
            if got != c.expect or (c.io and not c.expect.startswith("reject") and data != c.stdout):
                fails.append(f"{f.parent.name}/{f.name}: expected {c.expect} {c.stdout[:30]!r}, got {got} {data[:30]!r}")
        return len(cases), fails
    return group


def g_b8_native(flags, tag, cases, sanitized=False):
    def group(native):
        fails = []
        for f in cases:
            c = b8_case(f)
            got, data, err = b8_native_outcome(native, c, flags, tag)
            if got != c.expect or (c.io and not c.expect.startswith("reject") and data != c.stdout):
                fails.append(f"{f.parent.name}/{f.name}: expected {c.expect} {c.stdout[:30]!r}, got {got} {data[:30]!r}")
            elif sanitized and SANITIZER_REPORT.search(err):
                fails.append(f"{f.parent.name}/{f.name}: sanitizer report: {err[:200]!r}")
        return len(cases), fails
    return group


def g_b8_io_failures(native):
    """B8-CORE §7.5, §9.2: a host input or output failure is exit 4 with a runtime
    diagnostic, never a Bag-Lang outcome (Luna B8-01b review #2, #3; harness audit #5).
    Needs /dev/full; elsewhere the group is SKIP, never PASS and never FAIL."""
    fails, n = [], 0
    if not os.path.exists("/dev/full"):
        SKIPS.append(("b8-io-failures", "all", "no /dev/full on this host"))
        return None, []
    probes = [("059-string-arg.case", "stdout"), ("075-io-trap.case", "stdout"),
              ("074-io-nonzero-return.case", "stderr"), ("075-io-trap.case", "stderr")]
    for name, stream in probes:
        f = ROOT / "conformance/b8/cases" / name
        b = native.build(f, STRICT, "b8-native")
        n += 1
        if b[0] != "built":
            fails.append(f"{name}: did not build: {b[0]}")
            continue
        with open("/dev/full", "wb") as full:
            kw = {"stdout": full, "stderr": subprocess.PIPE} if stream == "stdout" else {"stdout": subprocess.PIPE, "stderr": full}
            p = subprocess.run([str(b[1])], stdin=subprocess.DEVNULL, timeout=60, **kw)
        if crash(p.returncode):
            CRASHES.append(("native", "b8-io-failures", f, crash(p.returncode)))
        if p.returncode != 4:
            fails.append(f"{name} with {stream} on /dev/full: exit {p.returncode}, expected 4 (resource failure)")
        elif stream == "stdout" and (b"bag runtime:" not in p.stderr or re.search(rb"(^|\n)(return -?\d+|trap [A-Z_]+)\n", p.stderr)):
            fails.append(f"{name} with stdout on /dev/full: stderr {p.stderr[-80:]!r} needs a runtime diagnostic and no outcome")
    # A failing host read (a directory as standard input: read() fails with EISDIR).
    f = ROOT / "conformance/b8/cases/072-read-stdin-echo.case"
    b = native.build(f, STRICT, "b8-native")
    n += 1
    if b[0] != "built":
        fails.append(f"072-read-stdin-echo.case: did not build: {b[0]}")
    else:
        fd = os.open("/", os.O_RDONLY)
        try:
            p = subprocess.run([str(b[1])], stdin=fd, capture_output=True, timeout=60)
        finally:
            os.close(fd)
        if p.returncode != 4 or b"bag runtime:" not in p.stderr or re.search(rb"(return -?\d+|trap [A-Z_]+)\n", p.stderr):
            fails.append(f"072 with a failing stdin: exit {p.returncode} stderr {p.stderr[-80:]!r}, expected exit 4 and a runtime diagnostic")
    return n, fails


def g_b8_native_diff(native, bageval):
    """bagc native and bageval agree on every B8 input, whatever the case says."""
    fails = []
    for f in B8_INPUTS:
        c = b8_case(f)
        n_got, n_data, _ = b8_native_outcome(native, c, STRICT, "b8-native")
        e_got, e_data = b8_eval_outcome(bageval, c)
        if (n_got, n_data) != (e_got, e_data):
            fails.append(f"{f.parent.name}/{f.name}: native {n_got} {n_data[:30]!r} vs bageval {e_got} {e_data[:30]!r}")
    return len(B8_INPUTS), fails


# ------------------------------------------------------------ differential

def outcome_code(rc, out):
    return out.strip() if rc == 0 else (out.split() or [b"?"])[0]


def g_diff(mode, inputs=None):
    def group(a, b):
        fails = []
        todo = ALL_INPUTS if inputs is None else inputs
        for f in todo:
            ra, oa = a.run(mode, f)
            rb, ob = b.run(mode, f)
            if mode == "lex":
                same = (ra, oa) == (rb, ob)  # lexical error positions are specified (§2.8)
            elif mode == "check" and f in MULTI_VIOLATION:
                # Lexer and parser fixtures are not single-violation check cases. Several
                # static rules may fail at once, and B1 §6.8 leaves their order within the
                # phase unspecified, so only the phase (L/P/T) and the exit status must agree.
                same = ra == rb and outcome_code(ra, oa)[:1] == outcome_code(rb, ob)[:1]
            else:
                same = ra == rb and outcome_code(ra, oa) == outcome_code(rb, ob)
            if not same:
                fails.append(f"{f.parent.name}/{f.name}: bagc exit {ra} {oa[:40]!r} vs bageval exit {rb} {ob[:40]!r}")
        return len(todo), fails
    return group


BAGC_GROUPS = {"lex-tokens": g_lex_tokens, "lex-seed": g_lex_seed, "lex-spans": g_lex_spans,
               "parse-ast": g_parse_ast, "parse-seed": g_parse_seed,
               "check-seed": g_check_seed, "check-static": g_check_static, "ir-valid": g_ir_valid,
               "b3-check-seed": lambda i: g_check_seed(i, B3_CASES),
               "b3-check-independent": lambda i: g_check_seed(i, B3_INDEPENDENT),
               "b302-check-seed": lambda i: g_check_seed(i, B302_CASES),
               "b302-check-independent": lambda i: g_check_seed(i, B302_INDEPENDENT),
               "b8-check-seed": lambda i: g_b8_check(i, B8_CASES),
               "b8-check-independent": lambda i: g_b8_check(i, B8_INDEPENDENT),
               "b8-ir-valid": lambda i: g_ir_valid(i, B8_INPUTS),
               "b8-lex-tokens": lambda i: g_lex_tokens(i, B8_LEX)}
EVAL_GROUPS = {"eval-seed": g_eval_seed, "eval-independent": lambda i: g_eval_seed(i, INDEPENDENT),
               "eval-lex-tokens": g_lex_tokens,
               "eval-parse-ast": g_parse_ast, "eval-check-static": g_check_static,
               "b3-eval-seed": lambda i: g_eval_seed(i, B3_CASES),
               "b3-eval-independent": lambda i: g_eval_seed(i, B3_INDEPENDENT),
               "b302-eval-seed": lambda i: g_eval_seed(i, B302_CASES),
               "b302-eval-independent": lambda i: g_eval_seed(i, B302_INDEPENDENT),
               "b8-eval-seed": g_b8_eval(B8_CASES), "b8-eval-independent": g_b8_eval(B8_INDEPENDENT),
               "b8-eval-lex-tokens": lambda i: g_lex_tokens(i, B8_LEX),
               "b8-eval-check-seed": lambda i: g_b8_check(i, B8_CASES),
               "b8-eval-check-independent": lambda i: g_b8_check(i, B8_INDEPENDENT)}
def g_b8_scale(bagc, bageval):
    """Both implementations check the B8 scale fixtures, and bageval runs them (outcome
    only). Native execution of these fixtures is covered by no group (harness audit note)."""
    n, fails = 0, []
    for impl in (bagc, bageval):
        k, f = g_b8_check(impl, B8_SCALE)
        n, fails = n + k, fails + [f"{impl.kind}: {m}" for m in f]
    k, f = g_b8_eval(B8_SCALE)(bageval)
    return n + k, fails + f


DIFF_GROUPS = {"diff-lex": g_diff("lex"), "diff-parse": g_diff("parse"), "diff-check": g_diff("check"),
               "b3-diff-parse": g_diff("parse", B3_INPUTS), "b3-diff-check": g_diff("check", B3_INPUTS),
               "b302-diff-parse": g_diff("parse", B302_INPUTS), "b302-diff-check": g_diff("check", B302_INPUTS),
               "b8-diff-parse": g_diff("parse", B8_INPUTS), "b8-diff-check": g_diff("check", B8_INPUTS),
               "b8-scale": g_b8_scale}

# One registry for the groups exposed by main(). run_matrix imports this set
# and fails its coverage audit when a new group has not been assigned to a tier.
NATIVE_GROUP_REQUIREMENTS = {
    "native-seed": {"bagc"}, "native-sanitized": {"bagc"}, "native-independent": {"bagc"},
    "build-programs": {"bagc"}, "b3-build-programs": {"bagc"}, "build-seed": {"bagc"},
    "build-negative": {"bagc"}, "emit-deterministic": {"bagc"},
    "b3-native-seed": {"bagc"}, "b3-native-independent": {"bagc"}, "b3-native-sanitized": {"bagc"},
    "b302-native-seed": {"bagc"}, "b302-native-independent": {"bagc"}, "b302-native-sanitized": {"bagc"},
    "native-diff": {"bagc", "bageval"}, "b3-native-diff": {"bagc", "bageval"},
    "b302-native-diff": {"bagc", "bageval"}, "stack-1mib": {"bagc"},
    "b8-native-seed": {"bagc"}, "b8-native-independent": {"bagc"}, "b8-native-sanitized": {"bagc"},
    "b8-native-diff": {"bagc", "bageval"}, "b8-io-failures": {"bagc"},
}
GROUP_REQUIREMENTS = {
    **{name: {"bagc"} for name in BAGC_GROUPS},
    **{name: {"bageval"} for name in EVAL_GROUPS},
    **{name: {"bagc", "bageval"} for name in DIFF_GROUPS},
    **NATIVE_GROUP_REQUIREMENTS,
}
GROUP_NAMES = frozenset(GROUP_REQUIREMENTS)
# B9 groups need --native-compiler (and --bagc for b9-vs-c, --bageval for the diffs).
# They are kept out of GROUP_NAMES, so the CI matrix's tier audit is unchanged.
B9_GROUP_NAMES = frozenset({
    "b9-stack", "b9-spike", "b9-spike-c", "b9-spike-eval", "b9-runtime", "b9-runtime-c", "b9-runtime-eval", "b9-native-seed", "b9-native-independent", "b9-b3-native-seed", "b9-b3-native-independent",
    "b9-b302-native-seed", "b9-b302-native-independent", "b9-b8-native-seed", "b9-b8-native-independent",
    "b9-b8-io-failures", "b9-native-diff", "b9-b3-native-diff", "b9-b302-native-diff", "b9-b8-native-diff",
    "b9-vs-c"})
B10_GROUP_NAMES = frozenset({
    "b10-c01-bounded-c", "b10-c01-bounded-eval", "b10-c01-bounded-native"})


def left_out(group):
    """REL-07: the folder of a group's cases, if PUBLIC-EXPORT.json says the public source is without it.

    Only that file, which tools/release/public_export.py writes, excuses a missing corpus. In the development repository
    there is no such file, and a group with no cases fails."""
    folder = {"build-programs": "b2/programs", "b3-build-programs": "b3/programs-2", "b8-scale": "b8/scale",
              "b8-lex-tokens": "b8/lex", "b8-eval-lex-tokens": "b8/lex"}.get(group)
    if group.endswith("-independent"):
        folder = next((d for k, d in (("b302-", "b3-02"), ("b3-", "b3"), ("b8-", "b8")) if k in group), "b1") + "/independent"
    folder = f"conformance/{folder}"
    return folder if folder in PUBLIC_EXPORT.get("tests_left_out", ()) and not (ROOT / folder).exists() else None


def main():
    if WINDOWS:
        # Keep diagnostics printable for arbitrary source paths and compiler
        # output, including characters outside the Windows console code page.
        for stream in (sys.stdout, sys.stderr):
            if hasattr(stream, "reconfigure"):
                stream.reconfigure(encoding="utf-8", errors="backslashreplace", newline="\n")
    ap = argparse.ArgumentParser()
    ap.add_argument("--bagc")
    ap.add_argument("--bageval")
    ap.add_argument("--groups")
    ap.add_argument("--cc", default=os.environ.get("CC", "cc"))
    ap.add_argument("--work", help="directory for native build products (default: a new temp dir)")
    ap.add_argument("--outcomes", help="write every native outcome to this TSV (B3-01c: cross-host comparison)")
    ap.add_argument("--native-compiler", help="B9: the Bag-Lang native compiler executable (enables the b9-* groups)")
    ap.add_argument("--native-target", choices=["x86_64-linux", "x86_64-windows"],
                    default="x86_64-windows" if WINDOWS else "x86_64-linux")
    ap.add_argument("--oracle-memo", help="carry the reference evaluator's outcomes between runs of one work directory "
                                          "(read if it exists, then rewritten); the key covers every input byte; module programs are not kept")
    args = ap.parse_args()
    if args.oracle_memo:
        MEMO.load(args.oracle_memo)
    impls = {}
    for kind in ("bagc", "bageval"):
        path = getattr(args, kind)
        if path is None:
            continue
        if not Path(path).is_file():
            print(f"NOT RUN  {kind} not found at {path}")
            return 1
        impls[kind] = Impl(kind, str(Path(path).resolve()))  # groups run some commands from other directories
    if not impls and not args.native_compiler:
        print("NOT RUN  give --bagc and/or --bageval")
        return 1
    available = {}
    if "bagc" in impls:
        available.update({k: (v, (impls["bagc"],)) for k, v in BAGC_GROUPS.items()})
    if "bageval" in impls:
        available.update({k: (v, (impls["bageval"],)) for k, v in EVAL_GROUPS.items()})
    if len(impls) == 2:
        available.update({k: (v, (impls["bagc"], impls["bageval"])) for k, v in DIFF_GROUPS.items()})
    work = args.work or tempfile.mkdtemp(prefix="bag-native-")
    native = None
    if "bagc" in impls:
        native = Native(impls["bagc"], args.cc, work)
        available["native-seed"] = (g_native(STRICT, "native"), (native,))
        available["native-sanitized"] = (g_native(SANITIZE, "sanitized", sanitized=True), (native,))
        available["native-independent"] = (g_native(STRICT, "native", cases=INDEPENDENT), (native,))
        available["build-programs"] = (g_build_programs, (native,))
        available["b3-build-programs"] = (lambda n: g_build_programs(n, B3_PROGRAMS), (native,))
        available["build-seed"] = (g_build_seed, (native,))
        available["build-negative"] = (g_build_negative, (native,))
        available["emit-deterministic"] = (g_emit_deterministic, (native,))
        available["b3-native-seed"] = (g_native(STRICT, "b3-native", cases=B3_CASES), (native,))
        available["b3-native-independent"] = (g_native(STRICT, "b3-native", cases=B3_INDEPENDENT), (native,))
        available["b3-native-sanitized"] = (g_native(SANITIZE, "b3-sanitized", sanitized=True, cases=B3_INPUTS), (native,))
        available["b302-native-seed"] = (g_native(STRICT, "b302-native", cases=B302_CASES), (native,))
        available["b302-native-independent"] = (g_native(STRICT, "b302-native", cases=B302_INDEPENDENT), (native,))
        available["b302-native-sanitized"] = (g_native(SANITIZE, "b302-sanitized", sanitized=True, cases=B302_INPUTS), (native,))
        available["b8-native-seed"] = (g_b8_native(STRICT, "b8-native", B8_CASES), (native,))
        available["b8-native-independent"] = (g_b8_native(STRICT, "b8-native", B8_INDEPENDENT), (native,))
        available["b8-native-sanitized"] = (g_b8_native(SANITIZE, "b8-sanitized", B8_INPUTS, sanitized=True), (native,))
        available["b8-io-failures"] = (g_b8_io_failures, (native,))
        if "bageval" in impls:
            available["b8-native-diff"] = (g_b8_native_diff, (native, impls["bageval"]))
            available["native-diff"] = (g_native_diff, (native, impls["bageval"]))
            available["b3-native-diff"] = (lambda n, b: g_native_diff(n, b, B3_INPUTS), (native, impls["bageval"]))
            available["b302-native-diff"] = (lambda n, b: g_native_diff(n, b, B302_INPUTS), (native, impls["bageval"]))
    if native is not None:  # the spike's expectations through the C back end and bageval
        available["b9-spike-c"] = (g_native(STRICT, "b9-spike-c", cases=B9_SPIKE), (native,))
        available["b9-runtime-c"] = (g_native(STRICT, "b9-runtime-c", cases=B9_RUNTIME), (native,))
        available["b10-c01-bounded-c"] = (g_native(STRICT, "b10-c01-bounded-c", cases=B10_C01_CASES), (native,))
    if "bageval" in impls:
        available["b9-spike-eval"] = (lambda i: g_eval_seed(i, B9_SPIKE), (impls["bageval"],))
        available["b9-runtime-eval"] = (lambda i: g_eval_seed(i, B9_RUNTIME), (impls["bageval"],))
        available["b10-c01-bounded-eval"] = (lambda i: g_eval_seed(i, B10_C01_CASES), (impls["bageval"],))
    if impls:
        available["stack-1mib"] = (g_stack_1mib, (list(impls.values()), native, work))
    if args.native_compiler:
        if not Path(args.native_compiler).is_file():
            print(f"NOT RUN  native compiler not found at {args.native_compiler}")
            return 1
        b9 = NativeB9(str(Path(args.native_compiler).resolve()), args.native_target, Path(work) / "b9")
        available["b10-c01-bounded-native"] = (g_native(STRICT, "b10-c01-bounded-native", cases=B10_C01_CASES), (b9,))
        available["b9-spike"] = (g_native(STRICT, "b9-spike", cases=B9_SPIKE), (b9,))
        available["b9-runtime"] = (g_native(STRICT, "b9-runtime", cases=B9_RUNTIME), (b9,))
        available["b9-stack"] = (g_b9_stack, (b9, work))
        available["b9-native-seed"] = (g_native(STRICT, "b9-native"), (b9,))
        available["b9-native-independent"] = (g_native(STRICT, "b9-native", cases=INDEPENDENT), (b9,))
        available["b9-b3-native-seed"] = (g_native(STRICT, "b9-b3-native", cases=B3_CASES), (b9,))
        available["b9-b3-native-independent"] = (g_native(STRICT, "b9-b3-native", cases=B3_INDEPENDENT), (b9,))
        available["b9-b302-native-seed"] = (g_native(STRICT, "b9-b302-native", cases=B302_CASES), (b9,))
        available["b9-b302-native-independent"] = (g_native(STRICT, "b9-b302-native", cases=B302_INDEPENDENT), (b9,))
        available["b9-b8-native-seed"] = (g_b8_native(STRICT, "b8-native", B8_CASES), (b9,))
        available["b9-b8-native-independent"] = (g_b8_native(STRICT, "b8-native", B8_INDEPENDENT), (b9,))
        available["b9-b8-io-failures"] = (g_b8_io_failures, (b9,))
        if "bageval" in impls:
            available["b9-native-diff"] = (g_native_diff, (b9, impls["bageval"]))
            available["b9-b3-native-diff"] = (lambda n, b: g_native_diff(n, b, B3_INPUTS), (b9, impls["bageval"]))
            available["b9-b302-native-diff"] = (lambda n, b: g_native_diff(n, b, B302_INPUTS), (b9, impls["bageval"]))
            available["b9-b8-native-diff"] = (g_b8_native_diff, (b9, impls["bageval"]))
        if native is not None:
            available["b9-vs-c"] = (g_b9_vs_c, (b9, native))
    unregistered = sorted(set(available) - GROUP_NAMES - B9_GROUP_NAMES - B10_GROUP_NAMES)
    if unregistered:
        print(f"FAIL     conformance group registry missing: {', '.join(unregistered)}")
        return 1
    names = args.groups.split(",") if args.groups else sorted(set(available) - B10_GROUP_NAMES)
    failed = False
    for name in names:
        if name not in available:
            print(f"FAIL     {name}: unknown group, or its implementation was not given")
            failed = True
            continue
        fn, who = available[name]
        n, fails = fn(*who)
        if n is None and not fails:  # the group cannot run on this host: recorded in SKIPS, not a pass
            print(f"SKIP     {name}: not runnable on this host (see SKIP lines)")
            continue
        if n == 0 and not fails and left_out(name):
            print(f"SKIP     {name}: the cases of {left_out(name)} are not in the public source (PUBLIC-EXPORT.json)")
            continue
        if fails or n == 0:
            failed = True
            print(f"FAIL     {name}: {len(fails)} of {n} failed" + ("" if n else " (nothing checked)"))
            for line in fails[:15]:
                print(f"         | {line}")
        else:
            print(f"PASS     {name}: {n} checked")
    MEMO.save()
    if MEMO.ran or MEMO.reused:
        print(f"ORACLE   {MEMO.ran} evaluations run, {MEMO.reused} reused, {MEMO.audited} of those re-run and compared")
    for kind, mode, f, how in CRASHES:
        print(f"CRASH    {kind} {mode} {f.parent.name}/{f.name}: {how}")
    for group, check, reason in SKIPS:
        print(f"SKIP     {group}: {check}: {reason}")
    for group, check, reason in PREREQS:
        print(f"PREREQ   {group}: {check}: {reason}")
    if args.outcomes:
        with open(args.outcomes, "w", encoding="utf-8", newline="\n") as out:
            out.write("# tag\tinput\toutcome\texit\temitted_c_sha256\n")
            for (tag, f), (text, rc, c_sha) in sorted(OUTCOMES.items(), key=lambda kv: (kv[0][0], str(kv[0][1]))):
                rel = Path(f).resolve().relative_to(ROOT).as_posix()
                out.write(f"{tag}\t{rel}\t{text}\t{rc}\t{c_sha}\n")
    return 1 if failed or CRASHES else 0


if __name__ == "__main__":
    sys.exit(main())
