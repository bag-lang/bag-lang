#!/usr/bin/env python3
"""B8-01 conformance runner (B8-CORE §9): runs .case files through bagc and
bageval, with the I/O-program protocol of §9.2 and the stdin/stdout case
headers of §9.3.

Modes (each prints one line per failure and a summary; exit 0 iff no failure):
  check   bagc check and bageval --check agree with each case's expectation
  eval    bageval runs each case (outcome, stdout, exit status)
  native  bagc build, then the executable runs each case
  diff    native and bageval agree with each other on every input, whatever
          the expectation (for independent corpora before triage)

Whether a case is an I/O program is decided by its source (§4.7, §9.3): it
calls read_stdin, write_stdout or write_stderr. The runner finds such calls
with a regular expression over the source with // comments and string and
character literals removed; it never consults the case headers for this.

Usage: run_cases.py MODE --bagc BAGC --bageval BAGEVAL [--work DIR] [--cc CC]
                     [--triage TSV] [--timeout S] CASE_OR_DIR...
"""
import argparse
import hashlib
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

EXPECT = re.compile(r"(return -?\d+|trap [A-Z_]+|reject [LPT]\d{3})")
IO_CALL = re.compile(rb"\b(read_stdin|write_stdout|write_stderr)\s*\(")
ESC = {b"n": b"\n", b"r": b"\r", b"t": b"\t", b"0": b"\0", b"\\": b"\\", b'"': b'"', b"'": b"'"}


def unescape(lit, where):
    """The bytes of a header's "..." value, with B8-CORE §2.2 escapes."""
    if len(lit) < 2 or lit[:1] != b'"' or lit[-1:] != b'"':
        raise SystemExit(f"{where}: header value must be a double-quoted string")
    # A complete §2.2 literal (harness audit #11): printable ASCII only, no
    # unescaped quote inside, well-formed escapes.
    out, i, s = bytearray(), 1, lit
    hexd = b"0123456789abcdefABCDEF"
    while i < len(s) - 1:
        c = s[i]
        if c == 0x5C:
            e = s[i + 1:i + 2]
            if e == b"x" and i + 4 <= len(s) - 1 and all(h in hexd for h in s[i + 2:i + 4]):
                out += bytes([int(s[i + 2:i + 4], 16)])
                i += 4
                continue
            if e not in ESC or i + 2 > len(s) - 1:
                raise SystemExit(f"{where}: bad escape in header value")
            out += ESC[e]
            i += 2
            continue
        if c == 0x22 or c < 0x20 or c > 0x7E:
            raise SystemExit(f"{where}: unescaped quote or non-printable byte in header value")
        out.append(c)
        i += 1
    return bytes(out)


def strip_code(src):
    """Source with comments and string/char literals blanked (for the I/O test)."""
    out, i, n = bytearray(), 0, len(src)
    while i < n:
        if src[i:i + 2] == b"//":
            while i < n and src[i] != 0x0A:
                i += 1
            continue
        if src[i] in (0x22, 0x27):
            q = src[i]
            i += 1
            while i < n and src[i] not in (q, 0x0A):
                i += 2 if src[i] == 0x5C else 1
            i += 1
            out += b" "
            continue
        out.append(src[i])
        i += 1
    return bytes(out)


class Case:
    def __init__(self, path, triage):
        self.path = path
        data = path.read_bytes()
        self.expect, self.stdin, self.stdout = None, b"", b""
        has_out = has_in = False
        for line in data.split(b"\n"):
            if not line.startswith(b"// "):
                break
            if line.startswith(b"// expect: "):
                if self.expect is not None:
                    raise SystemExit(f"{path}: more than one expect line")
                m = EXPECT.fullmatch(line[11:].decode().strip())
                if not m:
                    raise SystemExit(f"{path}: unparsable expect line")
                self.expect = m.group(1)
            elif line.startswith(b"// stdin: "):
                self.stdin += unescape(line[10:].rstrip(b"\r"), path)
                has_in = True
            elif line.startswith(b"// stdout: "):
                self.stdout += unescape(line[11:].rstrip(b"\r"), path)
                has_out = True
        if self.expect is None:
            raise SystemExit(f"{path}: no expect line")
        self.expect = triage.get(path.resolve(), self.expect)
        self.io = bool(IO_CALL.search(strip_code(data)))
        self.malformed = (has_out or has_in) and not self.io  # §9.3 (an empty header counts)


def outcome(rc, out, err, io):
    """(outcome text, stdout data) from a run, under §9.1 or §9.2."""
    if not io:
        text = out.decode("utf-8", "replace")
        if text != text.strip() + "\n":
            return f"malformed output {out[:60]!r} exit {rc}", b""
        want_rc = {"return": 0, "trap": 3}.get(text.split()[0] if text.split() else "", None)
        return (text.strip() if rc == want_rc else f"{text.strip()} with exit {rc}"), b""
    # Exactly one final LF ends the protocol output (harness audit #4).
    lines = err[:-1].split(b"\n") if err.endswith(b"\n") else [b""]
    last = lines[-1].decode("utf-8", "replace")
    if not err.endswith(b"\n") or not re.fullmatch(r"return -?\d+|trap [A-Z_]+", last):
        return f"no outcome line on stderr (exit {rc}, stderr {err[-60:]!r})", out
    want_rc = 3 if last.startswith("trap") else (0 if last == "return 0" else 1)
    return (last if rc == want_rc else f"{last} with exit {rc}"), out


class Runner:
    def __init__(self, a):
        self.bagc, self.bageval, self.timeout = a.bagc, a.bageval, a.timeout
        self.cc = a.cc
        self.work = Path(a.work or tempfile.mkdtemp(prefix="b8-"))
        self.work.mkdir(parents=True, exist_ok=True)

    def run(self, argv, stdin=b""):
        try:
            p = subprocess.run(argv, input=stdin, capture_output=True, timeout=self.timeout)
        except subprocess.TimeoutExpired:
            return None
        if p.returncode < 0:
            return ("crash", p.returncode)
        return p.returncode, p.stdout, p.stderr

    def check(self, impl, c):
        argv = [self.bagc, "check", str(c.path)] if impl == "bagc" else [sys.executable, self.bageval, "--check", str(c.path)]
        r = self.run(argv)
        if r is None or r[0] == "crash":
            return f"{impl} check: {'TIMEOUT' if r is None else 'CRASH'}"
        rc, out, _ = r
        if c.expect.startswith("reject "):
            code = c.expect.split()[1]
            return None if rc == 1 and out.startswith(code.encode() + b" ") else f"{impl} check: expected {code}, got exit {rc} {out[:40]!r}"
        return None if rc == 0 and out == b"ok\n" else f"{impl} check: expected ok, got exit {rc} {out[:40]!r}"

    def native(self, c):
        # Keyed on the source bytes, the compiler binary and the C compiler, never on
        # the path alone, so a reused --work directory cannot run a stale build (audit #3).
        h = hashlib.sha256(c.path.read_bytes())
        h.update(Path(self.bagc).resolve().read_bytes())
        h.update((self.cc or "").encode())
        exe = self.work / f"{c.path.stem}-{h.hexdigest()[:16]}.exe"
        argv = [self.bagc, "build", str(c.path), "-o", str(exe)] + (["--cc", self.cc] if self.cc else [])
        if not exe.exists():
            r = self.run(argv)
            if r is None or r[0] == "crash":
                return ("bagc build " + ("TIMEOUT" if r is None else "CRASH"), b"")
            rc, out, err = r
            if rc == 1:
                return f"reject {(out.split() or [b'?'])[0].decode()}", b""
            if rc != 0:
                return f"bagc build exit {rc}: {err[-200:]!r}", b""
        r = self.run([str(exe)], c.stdin)
        if r is None:
            return "TIMEOUT (no outcome)", b""
        if r[0] == "crash":
            return f"CRASH signal {-r[1]}", b""
        return outcome(r[0], r[1], r[2], c.io)

    def eval(self, c):
        # Rejection is decided by --check: an I/O program's `return 1` also exits 1 (§9.2).
        r = self.run([sys.executable, self.bageval, "--check", str(c.path)])
        if r is None or r[0] == "crash":
            return f"bageval check {'TIMEOUT' if r is None else 'CRASH'}", b""
        if r[0] == 1 and re.fullmatch(rb"[LPT]\d{3} \d+:\d+\n", r[1]):
            return f"reject {r[1].split()[0].decode()}", b""
        if r[0] != 0 or r[1] != b"ok\n":  # anything else is a broken --check (audit #2)
            return f"bageval --check gave exit {r[0]} {r[1][:40]!r}", b""
        r = self.run([sys.executable, self.bageval, str(c.path)], c.stdin)
        if r is None:
            return "TIMEOUT (no outcome)", b""
        if r[0] == "crash":
            return f"CRASH signal {-r[1]}", b""
        return outcome(r[0], r[1], r[2], c.io)


def cases_of(paths):
    out = []
    for p in map(Path, paths):
        out += sorted(p.rglob("*.case")) if p.is_dir() else [p]
    return out


def load_triage(tsv):
    """TRIAGE.tsv rows (path, outcome per spec, reason). Each path must exist under
    the TSV's own directory, appear once, and give a well-formed outcome (audit #10)."""
    t = {}
    if tsv and Path(tsv).is_file():
        base = Path(tsv).parent.resolve()
        for line in Path(tsv).read_text().splitlines():
            if line.strip() and not line.startswith("#"):
                path, want, _ = line.split("\t", 2)
                p = (base / path).resolve()
                if base not in p.parents or not p.is_file():
                    raise SystemExit(f"{tsv}: triage row for a missing or outside case: {path}")
                if p in t:
                    raise SystemExit(f"{tsv}: duplicate triage row: {path}")
                if not EXPECT.fullmatch(want):
                    raise SystemExit(f"{tsv}: malformed triage outcome {want!r} for {path}")
                t[p] = want
    return t


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("mode", choices=["check", "eval", "native", "diff"])
    ap.add_argument("inputs", nargs="+")
    ap.add_argument("--bagc", required=True)
    ap.add_argument("--bageval", required=True)
    ap.add_argument("--work")
    ap.add_argument("--cc")
    ap.add_argument("--triage")
    ap.add_argument("--timeout", type=float, default=60)
    a = ap.parse_args()
    r = Runner(a)
    triage = load_triage(a.triage)
    fails, n = [], 0
    for path in cases_of(a.inputs):
        c = Case(path, triage)
        n += 1
        name = os.path.relpath(path)
        if c.malformed:
            fails.append(f"{name}: malformed case: stdin/stdout headers on a program that is not an I/O program (§9.3)")
            continue
        if a.mode == "check":
            for impl in ("bagc", "bageval"):
                msg = r.check(impl, c)
                if msg:
                    fails.append(f"{name}: {msg}")
            continue
        if a.mode == "diff":
            (n_out, n_data), (e_out, e_data) = r.native(c), r.eval(c)
            if n_out != e_out or n_data != e_data:
                fails.append(f"{name}: native {n_out!r} {n_data[:40]!r} vs bageval {e_out!r} {e_data[:40]!r}")
            continue
        got, data = r.native(c) if a.mode == "native" else r.eval(c)
        if got != c.expect:
            fails.append(f"{name}: expected {c.expect}, got {got}")
        elif c.io and not c.expect.startswith("reject") and data != c.stdout:
            fails.append(f"{name}: stdout {data[:60]!r}, expected {c.stdout[:60]!r}")
    for f in fails:
        print("FAIL", f)
    print(f"{a.mode}: {n} cases, {len(fails)} failures")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
