#!/usr/bin/env python3
"""B10 general-profile qualification (issue 135, proposed ADR-0026).

    b10_qualify.py --bagc BAGC --native NATIVE --cc CC --work DIR
                   [--impls eval,c,native] [--sections a,b] [--large]
                   [--outcomes FILE.tsv] [--report FILE.json]

NATIVE is the self-hosted compiler built with --profile general (bagc-native3 compiling
itself under `profile general`). Every section compares each implementation with a result
derived independently of all of them: a frozen expectation, or the oracle below, a plain
Python simulator of the machine model that shares no code with bageval, bagc or the native
compiler. Exit status 0 only if nothing failed. What an implementation cannot do in the
time available is written as NOT RUN, with the reason, and is never a pass.

Sections:
  cases    conformance/b10/general/*.case, both profiles
  limits   each ceiling of the bounded profile, one step past and far past it: the same
           source is rejected by `bounded` with its frozen code and accepted by `general`
  calls    call depth, growing; the machine stack and frames are not the limit
  extents  owned storage and `size` extents past 2^24, past 2^32 with --large
  machines the universal interpreter on exhaustive, random, constructive and encoded machines
  growth   counters growing across byte, 2^16, 2^24 and 2^32 boundaries
  source   machines compiled to finite-control source: source, table and call-depth growth
  nonterm  machines with a proof of nontermination: exact states on a fuel ladder
  negative malformed machines and injected resource failures
  cross    the general compiler's executables, for comparison between hosts
"""
import argparse, hashlib, json, os, pathlib, platform, random, re, subprocess, sys, time

REPO = pathlib.Path(__file__).resolve().parents[2]
EVALUATOR = REPO / "evaluator" / "bageval.py"
NATIVE_DRIVER = REPO / "tools" / "b9" / "bagc_native.py"
TCM = REPO / "workloads" / "b10" / "universal" / "tcm.bag"
CASES = REPO / "conformance" / "b10" / "general"
HOST_TARGET = "x86_64-windows" if os.name == "nt" else "x86_64-linux"
SUFFIX = ".exe" if os.name == "nt" else ""
MOD = 1000000007


def sha(data):
    return hashlib.sha256(data).hexdigest()


# ---------------------------------------------------------------- the oracle
# The machine model of docs/design/B10-UNIVERSALITY.md, on Python's natural numbers.
# It knows nothing of byte vectors except to print the same digest.


def growth_cflags(cc, tag):
    """C flags for a generated growth source, or None for bagc's default.

    These sources only need compiling; optimising them takes hours. zig cc at -O0 also turns on
    UBSan implicitly, and the two match-patterns giants then need 20 GB and 29 GB of memory (a
    180 MB executable), which is the hosted Windows failure: clang's 0x20474343 under a 6.5 GB cap,
    a paging timeout at 1800 s on 8 GB. Those two rows alone drop the implicit instrumentation; gcc
    never had it, and every other zig cc row keeps it. See docs/qualification/reconciliation/.
    """
    if not tag.startswith(("limit-", "source-")):
        return None
    if tag.startswith("limit-match-patterns-g") and pathlib.Path(cc.split()[0]).stem.lower() == "zig":
        return "-O0 -fno-sanitize=undefined -g0"
    return "-O0"


class M:
    """A two-counter machine: a list of ("I", r, next), ("D", r, nonzero, zero) or ("H",)."""

    def __init__(self, program):
        self.program = program

    def text(self):
        parts = []
        for i in self.program:
            parts.append(" ".join(str(x) for x in i))
        return f"{len(self.program)} " + " ".join(parts)


def run_machine(m, c0, c1, fuel):
    """(kind, pc, steps, c0, c1). `fuel` None: runs until it halts."""
    pc, steps = 0, 0
    c = [c0, c1]
    prog = m.program
    while True:
        i = prog[pc]
        if i[0] == "H":
            return "halt", pc, steps, c[0], c[1]
        if fuel is not None and steps == fuel:
            return "fuel", pc, steps, c[0], c[1]
        if i[0] == "I":
            c[i[1]] += 1
            pc = i[2]
        elif c[i[1]] == 0:
            pc = i[3]
        else:
            c[i[1]] -= 1
            pc = i[2]
        steps += 1


def digest(v):
    b = v.to_bytes((v.bit_length() + 7) // 8, "little")
    h = 0
    for x in b:
        h = (h * 257 + x) % MOD
    shown = "~" if len(b) > 64 else format(v, "x")
    return f"{len(b)},{h},{shown}"


def state_line(kind, pc, steps, c0, c1):
    return f"{kind} pc={pc} steps={steps} c0={digest(c0)} c1={digest(c1)}\n"


def proves_nonhalting(m):
    """Sound, not complete: abstract each counter to zero/nonzero, follow every transition the
    abstraction allows from every start, and report whether no reachable label halts. A
    machine this accepts cannot halt from any start state."""
    seen = set()
    stack = [(0, a, b) for a in (0, 1) for b in (0, 1)]
    while stack:
        s = stack.pop()
        if s in seen:
            continue
        seen.add(s)
        pc, a, b = s
        i = m.program[pc]
        if i[0] == "H":
            return False
        z = [a, b]
        if i[0] == "I":
            z[i[1]] = 1
            stack.append((i[2], z[0], z[1]))
        elif z[i[1]] == 0:
            stack.append((i[3], z[0], z[1]))
        else:
            stack.append((i[2], z[0], z[1]))
            z[i[1]] = 0
            stack.append((i[2], z[0], z[1]))
    return True


class Asm:
    """Named labels, for the constructive machines. A branch is a label name, resolved at the end."""

    def __init__(self):
        self.code = []
        self.labels = {}

    def here(self, name):
        self.labels[name] = len(self.code)

    def inc(self, r, nxt):
        self.code.append(["I", r, nxt])

    def dec(self, r, nz, z):
        self.code.append(["D", r, nz, z])

    def halt(self):
        self.code.append(["H"])

    def machine(self):
        out = []
        for i in self.code:
            out.append((i[0], *(self.labels[x] if isinstance(x, str) else x for x in i[1:])))
        return M(out)


def add_machine():  # c0 + c1 into c0
    a = Asm()
    a.here("loop"); a.dec(1, "more", "end")
    a.here("more"); a.inc(0, "loop")
    a.here("end"); a.halt()
    return a.machine()


def double_machine():  # c0 * 2 into c0, through c1
    a = Asm()
    a.here("a"); a.dec(0, "b", "back")
    a.here("b"); a.inc(1, "c")
    a.here("c"); a.inc(1, "a")
    a.here("back"); a.dec(1, "d", "end")
    a.here("d"); a.inc(0, "back")
    a.here("end"); a.halt()
    return a.machine()


class RegisterProgram:
    """A k-register program: ("inc", r, next), ("dec", r, nonzero, zero), ("halt",)."""

    def __init__(self, k, code):
        self.k, self.code = k, code

    def run(self, regs):
        pc = 0
        regs = list(regs)
        while True:
            i = self.code[pc]
            if i[0] == "halt":
                return regs
            if i[0] == "inc":
                regs[i[1]] += 1
                pc = i[2]
            elif regs[i[1]] == 0:
                pc = i[3]
            else:
                regs[i[1]] -= 1
                pc = i[2]


PRIMES = (2, 3, 5, 7, 11, 13)


def encode_registers(p):
    """Minsky's reduction, as a compiler: a k-register program becomes a two-counter machine whose
    c0 holds 2^r0 * 3^r1 * 5^r2 ... and whose c1 is scratch, so a universal register model reaches
    the interpreter unchanged. Increment multiplies by the register's prime; test-and-decrement
    divides, restoring c0 when the prime does not divide it."""
    a = Asm()

    def multiply(q, tag, then):
        a.here(f"{tag}.m")
        a.dec(0, f"{tag}.m1", f"{tag}.b")
        for k in range(q):
            a.here(f"{tag}.m{k + 1}")
            a.inc(1, f"{tag}.m{k + 2}" if k + 1 < q else f"{tag}.m")
        a.here(f"{tag}.b")
        a.dec(1, f"{tag}.b1", then)
        a.here(f"{tag}.b1")
        a.inc(0, f"{tag}.b")

    def divide(q, tag, then_divisible, then_not):
        a.here(f"{tag}.d")
        for k in range(q):
            a.dec(0, f"{tag}.d{k + 1}" if k + 1 < q else f"{tag}.got",
                  f"{tag}.done" if k == 0 else f"{tag}.u{k}")
            if k + 1 < q:
                a.here(f"{tag}.d{k + 1}")
        a.here(f"{tag}.got")
        a.inc(1, f"{tag}.d")
        # c0 was exactly divisible: move the quotient back.
        a.here(f"{tag}.done")
        a.dec(1, f"{tag}.done1", then_divisible)
        a.here(f"{tag}.done1")
        a.inc(0, f"{tag}.done")
        # A remainder k: c0 = c1 * q + k.
        for k in range(1, q):
            a.here(f"{tag}.u{k}")
            a.inc(0, f"{tag}.u{k - 1}" if k > 1 else f"{tag}.r")
        a.here(f"{tag}.r")
        a.dec(1, f"{tag}.r1", then_not)
        for k in range(q):
            a.here(f"{tag}.r{k + 1}")
            a.inc(0, f"{tag}.r{k + 2}" if k + 1 < q else f"{tag}.r")

    for pc, i in enumerate(p.code):
        a.here(f"s{pc}")
        tag = f"p{pc}"
        if i[0] == "halt":
            a.halt()
        elif i[0] == "inc":
            multiply(PRIMES[i[1]], tag, f"s{i[2]}")
        else:
            divide(PRIMES[i[1]], tag, f"s{i[2]}", f"s{i[3]}")
    return a.machine()


def encoded(regs):
    v = 1
    for r, q in zip(regs, PRIMES):
        v *= q ** r
    return v


MULTIPLY = RegisterProgram(4, [  # r2 = r0 * r1, r3 scratch, keeping nothing of r0
    ("dec", 0, 1, 7),      # 0
    ("dec", 1, 2, 4),      # 1: move r1 to r3, adding to r2
    ("inc", 2, 3),         # 2
    ("inc", 3, 1),         # 3
    ("dec", 3, 5, 0),      # 4: restore r1
    ("inc", 1, 4),         # 5
    ("halt",),             # 6 (unused)
    ("halt",),             # 7
])


def machine_text(fuel, c0, c1, m):
    f = "-" if fuel is None else str(fuel)
    a = c0 if isinstance(c0, str) else format(c0, "x")
    b = c1 if isinstance(c1, str) else format(c1, "x")
    return f"{f} {a} {b} {m.text()}\n"


def all_machines(labels):
    choices = [("H",)]
    for r in (0, 1):
        for n in range(labels):
            choices.append(("I", r, n))
            for z in range(labels):
                choices.append(("D", r, n, z))

    def rec(prefix):
        if len(prefix) == labels:
            yield M(list(prefix))
            return
        for c in choices:
            yield from rec(prefix + [c])
    yield from rec([])


def random_machine(rng, labels):
    prog = []
    for _ in range(labels):
        roll = rng.random()
        if roll < 0.08:
            prog.append(("H",))
        elif roll < 0.54:
            prog.append(("I", rng.randrange(2), rng.randrange(labels)))
        else:
            prog.append(("D", rng.randrange(2), rng.randrange(labels), rng.randrange(labels)))
    return M(prog)


# ---------------------------------------------------------------- running implementations

class Run:
    def __init__(self, status, stdout=b"", stderr=b"", seconds=0.0, rc=None):
        self.status, self.stdout, self.stderr, self.seconds, self.rc = status, stdout, stderr, seconds, rc


def classify(p, seconds):
    """A plain program's outcome: `return V`, `trap K`, `reject CODE L:C`, `resource`, or a failure word."""
    out = p.stdout.decode(errors="replace").replace("\r\n", "\n")
    last = out.strip().splitlines()[-1] if out.strip() else ""
    if p.returncode == 4:
        return Run("resource", p.stdout, p.stderr, seconds, 4)
    if p.returncode in (0, 3, 1) and re.fullmatch(r"(return -?\d+|trap [A-Z_]+|reject [LPT]\d+ \d+:\d+|[LPT]\d{3} \d+:\d+)", last):
        return Run(last if not re.match(r"[LPT]\d", last) else "reject " + last, p.stdout, p.stderr, seconds, p.returncode)
    err = p.stderr.decode(errors="replace").replace("\r\n", "\n").strip().splitlines()
    if err and re.fullmatch(r"(return -?\d+|trap [A-Z_]+)", err[-1]):  # an I/O program's outcome is on stderr
        return Run(err[-1], p.stdout, p.stderr, seconds, p.returncode)
    return Run(f"CRASH rc={p.returncode} {last[:60]} {(err or [''])[-1][:100]}", p.stdout, p.stderr, seconds, p.returncode)


class Impl:
    def __init__(self, a):
        self.a = a
        self.work = a.work
        self.env = dict(os.environ)
        self.host_env = {k: v for k, v in os.environ.items()}

    def execute(self, cmd, stdin=None, timeout=900):
        if self.a.quick:  # a planted defect can loop forever
            timeout = min(timeout, 180)
        t0 = time.monotonic()
        try:
            return subprocess.run(cmd, input=stdin, capture_output=True, timeout=timeout), time.monotonic() - t0
        except subprocess.TimeoutExpired:
            return None, time.monotonic() - t0

    def build(self, impl, source, tag, profile="general", budget=None, calls=None):
        """The executable for (source, options), or a Run that is its compile-time outcome."""
        exe = self.work / f"{tag}-{impl}{SUFFIX}"
        opts = []
        if profile == "general":
            opts += ["--profile", "general"]
        if budget is not None:
            opts += ["--allocation-budget", str(budget)]
        if calls is not None:
            opts += ["--call-budget", str(calls)]
        if impl == "c":
            cmd = [str(self.a.bagc), "build", str(source), "-o", str(exe), "--cc", self.a.cc, "--timeout", "1800", *opts]
            cflags = self.a.cflags or growth_cflags(self.a.cc, tag)
            if cflags:
                cmd += ["--cflags", cflags]
        else:
            compiler = self.a.native if profile == "general" else (self.a.native_bounded or self.a.native)
            cmd = [sys.executable, str(NATIVE_DRIVER), "build", str(source), "-o", str(exe), "--compiler", str(compiler),
                   "--target", HOST_TARGET, "--generation", "b10", *opts]
        p, seconds = self.execute(cmd, timeout=1800)
        if p is None:
            return None, Run("TIMEOUT compile", seconds=seconds)
        if p.returncode == 0 and exe.is_file():
            return exe, None
        return None, classify_compile(p, seconds)

    def run(self, impl, source, tag, stdin=None, profile="general", budget=None, calls=None, size_bits=None, timeout=900, exe=None):
        if impl == "eval":
            opts = []
            if profile == "general":
                opts += ["--profile", "general"]
            if budget is not None:
                opts += ["--allocation-budget", str(budget)]
            if calls is not None:
                opts += ["--call-budget", str(calls)]
            if size_bits is not None:
                opts += ["--size-bits", str(size_bits)]
            p, seconds = self.execute([sys.executable, str(EVALUATOR), *opts, str(source)], stdin, timeout)
            return Run("TIMEOUT", seconds=seconds) if p is None else classify(p, seconds)
        if exe is None:
            exe, compiled = self.build(impl, source, tag, profile, budget, calls)
            if exe is None:
                return compiled
        p, seconds = self.execute([str(exe)], stdin, timeout)
        return Run("TIMEOUT", seconds=seconds) if p is None else classify(p, seconds)


def classify_compile(p, seconds):
    out = p.stdout.decode(errors="replace").replace("\r\n", "\n")
    err = p.stderr.decode(errors="replace")
    m = re.search(r"^([LPT]\d{3} \d+:\d+)$", out, re.M) or re.search(r"^([LPT]\d{3} \d+:\d+)$", err, re.M)
    if m:
        return Run("reject " + m.group(1), p.stdout, p.stderr, seconds, 1)
    if p.returncode == 4 or "host resource exhausted" in err:
        return Run("resource", p.stdout, p.stderr, seconds, 4)
    return Run(f"COMPILE-FAILED rc={p.returncode} {err[-300:]}", p.stdout, p.stderr, seconds, p.returncode)


class Book:
    """Results: what ran, on what, with what outcome. Every row goes to the TSV; only rows the
    two hosts should agree on carry a comparable outcome."""

    def __init__(self, stop_on_fail, impls):
        self.rows, self.failures, self.not_run = [], [], []
        self.stop_on_fail, self.impls = stop_on_fail, impls

    def failed(self, message):
        self.failures.append(message)
        if self.stop_on_fail:
            print("FAILED " + message[:400], flush=True)
            sys.exit(1)

    def record(self, section, case, impl, expected, run, detail=""):
        ok = run.status == expected
        print(f"{'PASS' if ok else 'FAIL'} {section}/{case}/{impl}: {run.status}"
              + ("" if ok else f" (expected {expected})") + (f" {run.seconds:.2f}s" if run.seconds > 1 else ""), flush=True)
        self.rows.append((section, case, impl, expected, run.status, f"{run.seconds:.3f}", detail))
        if not ok:
            tail = (run.stderr or b"")[-300:].decode(errors="replace")
            self.failed(f"{section}/{case}/{impl}: {run.status}, expected {expected}; {tail}")

    def compare_bytes(self, section, case, impl, expected, run):
        ok = run.stdout.replace(b"\r\n", b"\n") == expected
        status = "matches" if ok else "DIFFERS"
        print(f"{'PASS' if ok else 'FAIL'} {section}/{case}/{impl}: {len(expected)} expected bytes {status}"
              + (f" {run.seconds:.2f}s" if run.seconds > 1 else ""), flush=True)
        self.rows.append((section, case, impl, sha(expected), sha(run.stdout.replace(b"\r\n", b"\n")), f"{run.seconds:.3f}", ""))
        if not ok:
            self.failed(f"{section}/{case}/{impl}: stdout differs; got {run.stdout[:200]!r} "
                        f"expected {expected[:200]!r}; rc={run.rc} stderr={(run.stderr or b'')[-200:]!r}")

    def skip(self, section, case, impl, why):
        print(f"NOT RUN {section}/{case}/{impl}: {why}", flush=True)
        self.rows.append((section, case, impl, "-", "NOT RUN", "0", why))
        self.not_run.append(f"{section}/{case}/{impl}: {why}")


# ---------------------------------------------------------------- sections

def meta(text, key):
    m = re.search(rf"^// {key}: (.*)$", text, re.M)
    return m.group(1).strip() if m else None


def section_cases(a, x, book):
    for path in sorted(CASES.glob("*.case")):
        text = path.read_text(encoding="utf-8")
        expect, profile = meta(text, "expect"), meta(text, "profile")
        bits, exact, calls = meta(text, "size-bits"), meta(text, "exact"), meta(text, "call-budget")
        calls = int(calls) if calls else None
        name = path.stem
        positions = set()
        for impl in book.impls:
            run = x.run(impl, path, f"case-{name}", profile=profile, calls=calls,
                        size_bits=int(bits) if bits and impl == "eval" else None)
            shown = run
            if expect.startswith("reject") and run.status.startswith("reject"):
                if impl != "eval":  # B1 8: the evaluator is compared on phase and code only
                    positions.add(run.status)
                shown = Run(" ".join(run.status.split()[:2]), seconds=run.seconds)
            book.record("cases", name, impl, expect, shown)
            if exact and impl == "eval":  # the abstract semantics: exact, past any cell
                book.record("cases", name + "-exact", impl, exact, x.run(impl, path, "", profile=profile))
        if len(positions) > 1:
            book.failed(f"cases/{name}: implementations disagree on the position: {sorted(positions)}")


# Each generated program: (name, source text for a size parameter, bounded outcome past the limit).
def limit_programs():
    def parens(n):
        return "fn main() -> i64 { return " + "(" * n + "1" + ")" * n + "; }\n"

    def blocks(n):
        return "fn main() -> i64 {" + "{" * n + "}" * n + " return 0; }\n"

    def params(n):
        ps = ", ".join(f"p{i}: i64" for i in range(n))
        args = ", ".join("1" for _ in range(n))
        return f"fn f({ps}) -> i64 {{ return p{n - 1}; }}\nfn main() -> i64 {{ return f({args}); }}\n"

    def fields(n):
        fs = ", ".join(f"f{i}: u8" for i in range(n))
        inits = ", ".join(f"f{i}: 1" for i in range(n))
        return f"struct S {{ {fs} }}\nfn main() -> i64 {{\n    let s: S = S {{ {inits} }};\n    return s.f{n - 1} as i64;\n}}\n"

    def variants(n):
        vs = ", ".join(f"V{i}" for i in range(n))
        return f"enum K {{ {vs} }}\nfn main() -> i64 {{\n    let k: K = K.V{n - 1};\n    match k {{\n        K.V0 => {{ return 0; }}\n        else => {{ return 1; }}\n    }}\n}}\n"

    def array_long(n):
        return (f"fn main() -> i64 {{\n    let mut a: [{n}]u8 = [0; {n}];\n    a[{n - 1}] = 1;\n"
                f"    return a[{n - 1}] as i64;\n}}\n")

    def array_bytes(n):
        return (f"fn main() -> i64 {{\n    let mut a: [{n}]u64 = [0; {n}];\n    a[{n - 1}] = 1;\n"
                f"    return a[{n - 1}] as i64;\n}}\n")

    def array_list(n):
        items = ", ".join("1" for _ in range(n))
        return f"fn main() -> i64 {{\n    let a: [{n}]u8 = [{items}];\n    return a[{n - 1}] as i64;\n}}\n"

    def patterns(n):
        arm = " | ".join(str(i) for i in range(1, n + 1))
        return f"fn main() -> i64 {{\n    let k: i64 = 1;\n    match k {{\n        {arm} => {{ return 1; }}\n        else => {{ return 0; }}\n    }}\n}}\n"

    def string(n):
        return ("fn f(s: []u8) -> i64 { return len(s); }\n"
                'fn main() -> i64 { return f("' + "x" * n + '") - ' + str(n - 1) + "; }\n")

    def source_bytes(n):
        return "// " + "x" * n + "\nfn main() -> i64 { return 1; }\n"

    def struct_bytes(n):  # n copies of an 8000-byte struct, past 64 KiB
        fs = ", ".join(f"f{i}: u64" for i in range(1000))
        inits = ", ".join(f"f{i}: 1" for i in range(1000))
        outer = ", ".join(f"a{i}: I" for i in range(n))
        given = ", ".join(f"a{i}: mk()" for i in range(n))
        return (f"struct I {{ {fs} }}"+chr(10)+f"struct O {{ {outer} }}"+chr(10)+f"fn mk() -> I {{ return I {{ {inits} }}; }}"+chr(10)
                + "fn main() -> i64 {"+chr(10)+f"    let o: O = O {{ {given} }};"+chr(10)+f"    return o.a{n - 1}.f999 as i64;"+chr(10)+"}"+chr(10))

    def prefix_ops(n):
        return "fn main() -> i64 { return " + "- " * (n + n % 2) + "1; }\n"

    # name, generator, the first size past the bounded limit, its code, larger sizes, the evaluator's largest
    return [
        ("expr-nesting", parens, 257, "P004", [1000, 20000, 200000], 20000),
        ("block-nesting", blocks, 129, "P004", [1000, 20000, 100000], 20000),
        ("prefix-operators", prefix_ops, 257, "P004", [1000, 100000], 20000),
        ("parameters", params, 128, "P004", [2000], 2000),
        ("struct-fields", fields, 1024, "P004", [5000], 5000),
        ("enum-variants", variants, 1024, "P004", [5000], 5000),
        ("array-length", array_long, 65537, "T018", [1000000], 1000000),
        ("array-bytes", array_bytes, 65537, "T018", [130000], 130000),
        ("array-list", array_list, 65537, "P004", [150000], 150000),
        ("match-patterns", patterns, 65537, "P004", [100000], 100000),
        ("string-literal", string, 65537, "L008", [2000000], 2000000),
        ("source-bytes", source_bytes, 1048577, "L009", [3000000, 20000000], 20000000),
        ("struct-bytes", struct_bytes, 9, "T025", [300], 300),
    ]


def section_limits(a, x, book):
    for name, gen, first, code, more, eval_max in limit_programs():
        if a.quick:  # one rung, except where the first is still within what a compiler reads at once
            more = more[:1] if name == "source-bytes" else []
        path = a.work / f"limit-{name}-{first}.bag"
        path.write_bytes(gen(first).encode())
        for impl in book.impls:  # the bounded profile keeps its limit
            run = x.run(impl, path, f"limit-{name}-b", profile="bounded")
            if run.status.startswith("reject"):
                run = Run(run.status.split()[0] + " " + run.status.split()[1], seconds=run.seconds)
            book.record("limits", f"{name}-bounded-{first}", impl, "reject " + code, run)
        for n in [first] + more:
            path = a.work / f"limit-{name}-{n}.bag"
            path.write_bytes(gen(n).encode())
            for impl in book.impls:
                if impl == "eval" and n > eval_max:
                    book.skip("limits", f"{name}-general-{n}", impl, f"evaluator speed; largest run is {eval_max}")
                    continue
                run = x.run(impl, path, f"limit-{name}-g{n}")
                want = {"block-nesting": "return 0", "enum-variants": "return 1"}.get(name, "return 1")
                book.record("limits", f"{name}-general-{n}", impl, want, run)


def section_calls(a, x, book):
    source = "fn down(n: i64) -> i64 { if n == 0 { return 0; } return 1 + down(n - 1); }\nfn main() -> i64 { return down(@N@); }\n"
    for n in (1001, 100000, 3000000) if a.quick else (1001, 100000, 3000000, 20000000):
        path = a.work / f"calls-{n}.bag"
        path.write_text(source.replace("@N@", str(n)))
        for impl in book.impls:
            if impl == "eval" and n > 100000:
                book.skip("calls", f"depth-{n}", impl, "evaluator speed and memory; largest run is 100000")
                continue
            book.record("calls", f"depth-{n}", impl, f"return {n}", x.run(impl, path, f"calls-{n}"))
    # Mutual recursion through the hardware `call`s of more than one function, returning
    # through a struct, so a frame's saved state is exercised on every path.
    deep = a.work / "calls-mutual.bag"
    deep.write_text("struct R { a: i64, b: i64 }\n"
                    "fn even(n: i64, r: R) -> R { if n == 0 { return r; } return odd(n - 1, R { a: r.a + 1, b: r.b }); }\n"
                    "fn odd(n: i64, r: R) -> R { if n == 0 { return r; } return even(n - 1, R { a: r.a, b: r.b + 1 }); }\n"
                    "fn main() -> i64 {\n    let r: R = even(1000001, R { a: 0, b: 0 });\n    return r.a * 2 - r.b;\n}\n")
    for impl in book.impls:
        if impl == "eval":
            book.skip("calls", "mutual-1000001", impl, "evaluator speed and memory")
            continue
        book.record("calls", "mutual-1000001", impl, "return 500002", x.run(impl, deep, "calls-mutual"))


EXTENT = """// Owned storage addressed only through size: fill, carry a value across every byte, read back.
fn fill(v: []mut u8, stride: size) -> size {
    let mut k: size = 0;
    let mut sum: size = 0;
    while k < extent(v) {
        v[k] = 1;
        sum = sum + 1;
        k = k + stride;
    }
    return sum;
}
fn run(n: size, stride: size) -> i64 ! Alloc {
    let mut b: own []u8 = try alloc [0; n];
    let s: size = fill(mut b[..], stride);
    let top: u8 = b[n - 1];
    let mid: u8 = b[(n / stride) / 2 * stride];
    b[n - 1] = 7;
    let view: size = extent(b) - n;
    let tail: u8 = b[n - 1];
    drop b;
    return (s - n / stride) as i64 + mid as i64 + tail as i64 + top as i64 * 0 + view as i64;
}
fn main() -> i64 {
    let r: i64 = run(@N@, @S@) else e { return 0 - 1; }
    return r;
}
"""


def section_extents(a, x, book):
    ladder = [(1 << 24, 1), ((1 << 24) + 1, 4096), ((1 << 31) + 5, 4096)]
    if a.large:
        ladder.append(((1 << 32) + 5, 4096))
    else:
        book.skip("extents", f"bytes-{(1 << 32) + 5}", "all", "needs --large")
    for n, stride in ladder:
        path = a.work / f"extent-{n}.bag"
        path.write_text(EXTENT.replace("@N@", str(n)).replace("@S@", str(stride)))
        # n / stride fills, rounded up when n is not a multiple.
        extra = 1 if n % stride else 0
        want = f"return {extra + 1 + 7}"
        for impl in book.impls:
            if impl == "eval" and stride < 4096 and n > (1 << 24):
                book.skip("extents", f"bytes-{n}", impl, "evaluator speed")
                continue
            if impl == "eval" and n > (1 << 24):
                book.skip("extents", f"bytes-{n}", impl, "host memory: bytes objects past 16 MiB are slow to fill here")
                continue
            book.record("extents", f"bytes-{n}", impl, want, x.run(impl, path, f"extent-{n}", timeout=3000))
    # The 16 MiB line, in both directions, for the same source.
    path = a.work / f"extent-{(1 << 24) + 1}.bag"
    for impl in book.impls:
        book.record("extents", "bounded-past-16mib", impl, "reject", reject_only(x.run(impl, path, "extent-b", profile="bounded")))


def reject_only(run):
    if run.status.startswith("reject"):
        return Run("reject", seconds=run.seconds)
    return run


def run_tcm(a, x, book, section, case, text, expected, *, eval_ok=True, why="", budget=None, timeout=900):
    """One stdin for the interpreter, against the oracle's exact bytes."""
    stdin = text.encode()
    for impl in book.impls:
        if impl == "eval" and not eval_ok:
            book.skip(section, case, impl, why or "evaluator speed")
            continue
        if budget is None:
            exe = x.tcm_exe.get(impl)
            run = x.run(impl, TCM, "tcm", stdin, exe=exe, timeout=timeout)
        else:
            run = x.run(impl, TCM, f"tcm-b{budget}", stdin, budget=budget, timeout=timeout)
        book.compare_bytes(section, case, impl, expected, run)


def batch(a, x, book, section, case, machines, fuel, eval_cap=None):
    """Many (machine, c0, c1) runs in one process, in chunks so that a failure is findable."""
    runs = [(m, c0, c1) for m, c0, c1 in machines]
    text = f"{len(runs)}\n" + "".join(machine_text(fuel, c0, c1, m) for m, c0, c1 in runs)
    expected = "".join(state_line(*run_machine(m, c0, c1, fuel)) for m, c0, c1 in runs).encode()
    run_tcm(a, x, book, section, f"{case}-{len(runs)}", text, expected)
    return runs


def section_machines(a, x, book):
    starts = [(0, 0), (1, 0), (0, 2), (3, 1)]
    for labels in (1, 2):
        ms = list(all_machines(labels))
        batch(a, x, book, "machines", f"exhaustive-{labels}-labels", [(m, s[0], s[1]) for m in ms for s in starts], 64)
    # All 15625 three-label machines. The evaluator takes one start; the backends all four.
    ms3 = list(all_machines(3))
    runs = [(m, s[0], s[1]) for m in ms3 for s in starts]
    text = f"{len(runs)}\n" + "".join(machine_text(64, c0, c1, m) for m, c0, c1 in runs)
    expected = "".join(state_line(*run_machine(m, c0, c1, 64)) for m, c0, c1 in runs).encode()
    saved = book.impls
    book.impls = [i for i in saved if i != "eval"]
    if "eval" in saved:
        book.skip("machines", f"exhaustive-3-labels-{len(runs)}", "eval", "evaluator speed; one start per machine runs below")
    run_tcm(a, x, book, "machines", f"exhaustive-3-labels-{len(runs)}", text, expected)
    book.impls = saved
    if "eval" in saved:
        sample = random.Random(135).sample(ms3, 400)
        book.impls = ["eval"]
        batch(a, x, book, "machines", "exhaustive-3-labels-sampled", [(m, 3, 1) for m in sample], 64)
        book.impls = saved
    # Random machines of growing size, with counters of growing length.
    rng = random.Random(135135)
    for labels, count, fuel, bits in ((5, 2000, 2000, 16), (64, 1000, 20000, 64)) if a.quick else ((5, 2000, 2000, 16), (64, 1000, 20000, 64), (1024, 100, 50000, 300), (40000, 5, 200000, 2000)):
        chosen = [(random_machine(rng, labels), rng.getrandbits(bits), rng.getrandbits(bits)) for _ in range(count)]
        if labels > 1024 and "eval" in book.impls:
            saved = book.impls
            book.impls = [i for i in saved if i != "eval"]
            book.skip("machines", f"random-{labels}-labels", "eval", "evaluator speed")
            batch(a, x, book, "machines", f"random-{labels}-labels", chosen, fuel)
            book.impls = saved
        else:
            batch(a, x, book, "machines", f"random-{labels}-labels", chosen, fuel)
    # Constructive machines, each judged against arithmetic rather than the simulator alone.
    add, dbl = add_machine(), double_machine()
    checks = []
    for x0, y0 in ((0, 0), (5, 7), (255, 1), (65535, 1), (1 << 20, 3)):
        r = run_machine(add, x0, y0, None)
        assert r[0] == "halt" and r[3] == x0 + y0 and r[4] == 0
        checks.append((add, x0, y0))
    for x0 in (0, 1, 127, 128, 32768, 1 << 20):
        r = run_machine(dbl, x0, 0, None)
        assert r[0] == "halt" and r[3] == 2 * x0 and r[4] == 0
        checks.append((dbl, x0, 0))
    text = f"{len(checks)}\n" + "".join(machine_text(None, c0, c1, m) for m, c0, c1 in checks)
    expected = "".join(state_line(*run_machine(m, c0, c1, None)) for m, c0, c1 in checks).encode()
    run_tcm(a, x, book, "machines", "constructive-arithmetic", text, expected, eval_ok=False, why="evaluator speed: 8 million steps")
    # A k-register program through Minsky's reduction: the universal model reaches this interpreter.
    enc = encode_registers(MULTIPLY)
    enc_checks = []
    for ra, rb in ((0, 3), (1, 1), (2, 2), (3, 2)):
        regs = MULTIPLY.run([ra, rb, 0, 0])
        assert regs[2] == ra * rb
        start = encoded([ra, rb, 0, 0])
        r = run_machine(enc, start, 0, None)
        assert r[0] == "halt" and r[3] == encoded(regs) and r[4] == 0, (ra, rb, r)
        enc_checks.append((enc, start, 0))
    text = f"{len(enc_checks)}\n" + "".join(machine_text(None, c0, c1, m) for m, c0, c1 in enc_checks)
    expected = "".join(state_line(*run_machine(m, c0, c1, None)) for m, c0, c1 in enc_checks).encode()
    run_tcm(a, x, book, "machines", f"minsky-encoded-multiply-{len(enc.program)}-labels", text, expected,
            eval_ok=False, why="evaluator speed")
    small = [(enc, encoded([1, 1, 0, 0]), 0)]
    text = "1\n" + machine_text(None, small[0][1], 0, enc)
    expected = state_line(*run_machine(enc, small[0][1], 0, None)).encode()
    run_tcm(a, x, book, "machines", "minsky-encoded-multiply-1x1", text, expected)


def growth_state(kind, pc, steps, n_ff, c1=0):
    """The digest of 256^n - 1 in closed form, so the oracle needs no 4 GiB integer."""
    h = 255 * (pow(257, n_ff, MOD) - 1) % MOD * pow(256, MOD - 2, MOD) % MOD
    return f"{kind} pc={pc} steps={steps} c0={n_ff},{h},~ c1={digest(c1)}\n" if n_ff > 64 else state_line(kind, pc, steps, (1 << (8 * n_ff)) - 1, c1)


def section_growth(a, x, book):
    """c0 = 256^n - 1: the increment's carry crosses every byte and the vector grows; the decrement
    borrows back across all of them. Each n is a boundary of some fixed-width representation."""
    up_down = M([("I", 0, 1), ("D", 0, 2, 2), ("H",)])
    ladder = [1, 2, 255, 256, 65535, 65536, 1 << 20, (1 << 24) + 1, (1 << 31) + 1]
    if a.quick:
        ladder = [n for n in ladder if n <= 1 << 20]
    elif a.large:
        ladder.append((1 << 32) + 1)
    else:
        book.skip("growth", f"carry-{(1 << 32) + 1}", "all", "needs --large")
    for n in ladder:
        text = f"1\n- x{n} 0 {up_down.text()}\n"
        expected = growth_state("halt", 2, 2, n).encode()
        run_tcm(a, x, book, "growth", f"carry-{n}", text, expected, eval_ok=n <= 65536, timeout=3000)
    # A large value going through the same interpreter, by value rather than by shape.
    v = (1 << 4096) - 12345
    m = M([("I", 0, 1), ("I", 0, 2), ("D", 1, 3, 3), ("I", 1, 4), ("D", 0, 5, 5), ("H",)])
    text = "1\n" + machine_text(None, v, 1 << 70, m)
    run_tcm(a, x, book, "growth", "exact-4096-bit", text, state_line(*run_machine(m, v, 1 << 70, None)).encode())


def finite_control(m, c0, c1):
    """A machine as finite control: one function per label, a call per step, so the call depth is
    the step count and the source grows with the machine. Counters are size."""
    out = []
    for pc, i in enumerate(m.program):
        out.append(f"fn l{pc}(a: size, b: size) -> i64 {{")
        if i[0] == "H":
            out.append(f"    return (a % 1000000 + b % 1000) as i64 * 1000 + {pc} % 1000;")
        elif i[0] == "I":
            args = "a + 1, b" if i[1] == 0 else "a, b + 1"
            out.append(f"    return l{i[2]}({args});")
        else:
            var, args = ("a", "a - 1, b") if i[1] == 0 else ("b", "a, b - 1")
            out.append(f"    if {var} == 0 {{ return l{i[3]}(a, b); }}")
            out.append(f"    return l{i[2]}({args});")
        out.append("}")
    out.append(f"fn main() -> i64 {{ return l0({c0}, {c1}); }}")
    return "\n".join(out) + "\n"


def section_source(a, x, book):
    """Source, tables and call depth grow together past the bounded profile's 1 MiB and 1,000 calls."""
    for labels, loops in ((2000, 50), (40000, 100), (200000, 10)):
        prog = []
        # A chain of increments, then one counter counts the loops around it.
        for k in range(labels - 2):
            prog.append(("I", 0, k + 1))
        prog.append(("D", 1, 0, labels - 1))
        prog.append(("H",))
        m = M(prog)
        kind, pc, steps, c0, c1 = run_machine(m, 0, loops, None)
        assert kind == "halt"
        path = a.work / f"source-{labels}.bag"
        path.write_text(finite_control(m, 0, loops), newline="\n")
        want = f"return {(c0 % 1000000 + c1 % 1000) * 1000 + pc % 1000}"
        for impl in book.impls:
            if impl == "eval" and labels > 2000:
                book.skip("source", f"labels-{labels}", impl, "evaluator speed")
                continue
            if impl == "c" and labels > 40000:  # observed: zig cc -O0, 8 minutes, then LLVM out of memory on 31 GiB
                book.skip("source", f"labels-{labels}", impl, "227 MB of emitted C exhausts this host's external C compiler")
                continue
            run = x.run(impl, path, f"source-{labels}", timeout=3000)
            book.record("source", f"labels-{labels}-bytes-{path.stat().st_size}-depth-{steps}", impl, want, run)
        if labels == 40000:
            for impl in book.impls:
                run = x.run(impl, path, "source-b", profile="bounded")
                book.record("source", f"labels-{labels}-bounded", impl, "reject", reject_only(run))


def section_nonterm(a, x, book):
    """Each machine carries a proof that it never halts (proves_nonhalting, or a repeated
    configuration). Then the implementations must reach the exact state the model reaches at each
    step of a fuel ladder. The interpreter's correspondence with the model at every step, with the
    proof about the model, is the evidence; no timeout is. Timed runs below are an observation."""
    family = {
        "grow": (M([("I", 0, 0)]), 0, 0),
        "two-labels": (M([("I", 0, 1), ("I", 1, 0)]), 0, 0),
        "exchange": (M([("D", 0, 1, 2), ("I", 1, 0), ("D", 1, 3, 0), ("I", 0, 2)]), 5, 0),
        "sawtooth": (M([("I", 0, 1), ("I", 0, 2), ("D", 0, 3, 0), ("D", 0, 0, 0)]), 0, 0),
        "zero-spin": (M([("D", 0, 0, 0)]), 0, 0),
    }
    for name, (m, c0, c1) in family.items():
        if not proves_nonhalting(m):
            book.failed(f"nonterm/{name}: the abstraction does not prove it; the fixture is wrong")
            continue
        for fuel in (0, 1, 2, 3, 255, 256, 65536, 1000000):
            text = "1\n" + machine_text(fuel, c0, c1, m)
            expected = state_line(*run_machine(m, c0, c1, fuel)).encode()
            run_tcm(a, x, book, "nonterm", f"{name}-fuel-{fuel}", text, expected, eval_ok=fuel <= 65536)
    m = family["grow"][0]
    for fuel in () if a.quick else (100000000,):  # the backends, far along: a counter needing 4 bytes, exact
        text = "1\n" + machine_text(fuel, 0, 0, m)
        run_tcm(a, x, book, "nonterm", f"grow-fuel-{fuel}", text, state_line("fuel", 0, fuel, fuel, 0).encode(),
                eval_ok=False, why="evaluator speed", timeout=3000)
    # Random machines, classified by the oracle, fuel-checked either way.
    rng = random.Random(7135)
    proved = []
    while len(proved) < 300:
        m = random_machine(rng, rng.randrange(1, 9))
        if proves_nonhalting(m):
            proved.append((m, rng.getrandbits(8), rng.getrandbits(8)))
    batch(a, x, book, "nonterm", "random-proved", proved, 3000)
    # An observation only: without fuel it is still running when stopped, and a halting twin is not.
    for impl in book.impls:
        exe = x.tcm_exe.get(impl)
        forever = b"1\n- 0 0 1 I 0 0\n"
        cmd = [sys.executable, str(EVALUATOR), "--profile", "general", str(TCM)] if impl == "eval" else [str(exe)]
        p, seconds = x.execute(cmd, forever, timeout=5)
        run = Run("still running at 5s" if p is None else f"ended rc={p.returncode}", seconds=seconds)
        book.record("nonterm", "observed-5s-not-a-proof", impl, "still running at 5s", run)


def section_negative(a, x, book):
    good = M([("I", 0, 1), ("H",)])
    bad = {
        "branch-past-table": "1\n- 0 0 2 I 0 2 H\n",
        "dec-zero-branch-past-table": "1\n- 0 0 2 D 0 1 9 H\n",
        "register-2": "1\n- 0 0 2 I 2 1 H\n",
        "unknown-op": "1\n- 0 0 2 Q 0 1 H\n",
        "no-labels": "1\n- 0 0 0\n",
        "truncated-table": "1\n- 0 0 2 I 0 1\n",
        "bad-hex": "1\n- 0g 0 2 I 0 1 H\n",
        "bad-fuel": "1\nq 0 0 2 I 0 1 H\n",
        "bad-count": "x\n",
        "truncated-run": "1\n- 0\n",
        "x-without-count": "1\n- x 0 2 I 0 1 H\n",
    }
    for name, text in bad.items():
        run_tcm(a, x, book, "negative", name, text, b"reject\n")
    # A reject after good runs: the good output stands.
    run_tcm(a, x, book, "negative", "reject-after-good", "2\n" + machine_text(None, 0, 0, good) + "- 0 0 1 Q\n",
            state_line("halt", 1, 1, 1, 0).encode() + b"reject\n")
    # Injected allocation exhaustion at the growth step. The state printed is the one the failed
    # step left: the old owner's bytes, whole. read_input holds 4096 bytes, c1 1, the table 72.
    n = 1000
    text = f"1\n- x{n} 0 3 I 0 1 D 0 2 2 H\n"
    live = 4096 + n + 1 + 72
    grown = 2 * n + 1
    h = growth_state("exhausted", 0, 0, n).encode()
    for budget, want in ((live + grown - 1, h), (live, h), (live + grown, growth_state("halt", 2, 2, n).encode())):
        run_tcm(a, x, book, "negative", f"growth-budget-{budget}", text, want, budget=budget)
    # Exhausted before the run starts: nothing to show.
    run_tcm(a, x, book, "negative", "table-budget", "1\n- 0 0 2 I 0 1 H\n", b"exhausted\n", budget=4096 + 1 + 1 + 47)
    # Host-limited compilation: a local array the frame encoding cannot hold is exit 4, for the
    # backends, and not a language diagnostic; the evaluator has no such encoding and is not asked.
    path = a.work / "negative-frame.bag"
    path.write_text("fn main() -> i64 {\n    let a: [4000000000]u8 = [0; 4000000000];\n    return a[0] as i64;\n}\n")
    for impl in book.impls:
        if impl == "eval":
            book.skip("negative", "frame-encoding", impl, "no frame encoding; would allocate 4 GB of Python list")
            continue
        run = x.run(impl, path, "negative-frame")
        book.record("negative", "frame-encoding", impl, "resource", run)
    path = a.work / "negative-two-frames.bag"
    path.write_text("fn main() -> i64 {\n    let a: [2000000000]u8 = [0; 2000000000];\n    let b: [2000000000]u8 = [0; 2000000000];\n    return a[0] as i64 + b[0] as i64;\n}\n")
    if "native" in book.impls:
        book.record("negative", "frame-encoding-sum", "native", "resource", x.run("native", path, "negative-two"))
    # The compiler's own stack, injected small (bagc --host-stack): exit 4, never a crash.
    deep = a.work / "limit-expr-nesting-200000.bag"
    if "c" in book.impls and deep.is_file():
        p, seconds = x.execute([str(a.bagc), "check", "--profile", "general", "--host-stack", "16777216", str(deep)])
        run = Run("resource" if p.returncode == 4 and b"host resource" in p.stderr else f"rc={p.returncode}", seconds=seconds)
        book.record("negative", "compiler-stack", "c", "resource", run)
    # A diagnostic's position is unchanged by the profile.
    path = a.work / "negative-position.bag"
    path.write_text("fn main() -> i64 {\n    return x;\n}\n")
    for impl in book.impls:
        run = x.run(impl, path, "negative-position")
        if impl == "eval" and run.status.startswith("reject"):
            run = Run(" ".join(run.status.split()[:2]) + " 2:12", seconds=run.seconds)
        book.record("negative", "diagnostic-position", impl, "reject T001 2:12", run)


def section_cross(a, x, book):
    """Each host's general compiler writes the same executable for each target, itself included:
    the expected value is this host's, and compare_hosts.py compares the hosts."""
    if "native" not in book.impls:
        return
    env = {"SYSTEMROOT": os.environ["SYSTEMROOT"]} if os.name == "nt" else {}
    sources = {"tcm": TCM.read_bytes()}
    assembled = a.work / "native-general.bag"
    parts = sorted((REPO / "selfhost/src").glob("*.bag")) + sorted((REPO / "selfhost/native").glob("*.bag")) + [REPO / "selfhost/drivers/native.bag"]
    assembled.write_bytes(b"".join(p.read_bytes() for p in parts))
    sources["compiler"] = assembled.read_bytes()
    for name, src in sources.items():
        for target in ("x86_64-linux", "x86_64-windows"):
            stdin = f"target {target}\nprofile general\n".encode() + src
            p = subprocess.run([str(a.native)], input=stdin, capture_output=True, env=env)
            digest_hex = sha(p.stdout)
            run = Run(digest_hex if p.returncode == 0 else f"rc={p.returncode}", seconds=0.0)
            book.record("cross", f"{name}-{target}", "native", digest_hex, run)


SECTIONS = {"cases": section_cases, "limits": section_limits, "calls": section_calls, "extents": section_extents,
            "machines": section_machines, "growth": section_growth, "source": section_source,
            "nonterm": section_nonterm, "negative": section_negative, "cross": section_cross}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bagc", type=pathlib.Path)
    ap.add_argument("--native", type=pathlib.Path, help="the self-hosted compiler, built with --profile general")
    ap.add_argument("--native-bounded", type=pathlib.Path, help="the bounded build, for bounded sources (default: --native)")
    ap.add_argument("--cc", default="cc")
    ap.add_argument("--cflags", help="flags for the C backend (bagc build --cflags)")
    ap.add_argument("--work", type=pathlib.Path, required=True)
    ap.add_argument("--impls", default="eval,c,native")
    ap.add_argument("--sections", default=",".join(SECTIONS))
    ap.add_argument("--large", action="store_true", help="also the extents past 2^32 bytes")
    ap.add_argument("--outcomes", type=pathlib.Path)
    ap.add_argument("--report", type=pathlib.Path)
    ap.add_argument("--stop-on-fail", action="store_true")
    ap.add_argument("--quick", action="store_true", help="for judging planted defects: small ladders only, not a qualification")
    ap.add_argument("--tcm", type=pathlib.Path, help="another interpreter source (planted defects)")
    ap.add_argument("--evaluator", type=pathlib.Path, help="another evaluator (planted defects)")
    a = ap.parse_args()
    global TCM, EVALUATOR
    TCM = (a.tcm or TCM).resolve()
    EVALUATOR = (a.evaluator or EVALUATOR).resolve()
    a.work.mkdir(parents=True, exist_ok=True)
    a.work = a.work.resolve()
    impls = [i for i in a.impls.split(",") if i]
    for i in impls:
        if i == "c" and not (a.bagc and a.bagc.is_file()):
            ap.error("--bagc must name a compiler for the c implementation")
        if i == "native" and not (a.native and a.native.is_file()):
            ap.error("--native must name a compiler for the native implementation")
    if a.bagc:
        a.bagc = a.bagc.resolve()
    if a.native:
        a.native = a.native.resolve()
    if a.native_bounded:
        a.native_bounded = a.native_bounded.resolve()
    book = Book(a.stop_on_fail, impls)
    x = Impl(a)
    x.tcm_exe = {}
    for impl in impls:
        if impl != "eval":
            exe, compiled = x.build(impl, TCM, "tcm")
            if exe is None:
                print(f"FAIL build/interpreter/{impl}: {compiled.status[:300]}", flush=True)
                return 1
            x.tcm_exe[impl] = exe
    started = time.monotonic()
    for name in a.sections.split(","):
        print(f"== {name}", flush=True)
        SECTIONS[name](a, x, book)
    passed = sum(1 for r in book.rows if r[4] != "NOT RUN") - len(book.failures)
    print(f"== {len(book.rows)} rows: {passed} passed, {len(book.failures)} failed, {len(book.not_run)} NOT RUN, "
          f"{time.monotonic() - started:.0f}s", flush=True)
    for f in book.failures:
        print("FAILED " + f[:400])
    if a.outcomes:
        with a.outcomes.open("w", encoding="utf-8", newline="\n") as fh:
            fh.write("section\tcase\timplementation\texpected\toutcome\tseconds\tdetail\n")
            for r in book.rows:
                fh.write("\t".join(str(c) for c in r) + "\n")
    if a.report:
        report = {"status": "PASS" if not book.failures else "FAIL", "host": platform.platform(),
                  "python": platform.python_version(), "implementations": impls, "sections": a.sections.split(","),
                  "large": a.large, "rows": len(book.rows), "failures": book.failures, "not_run": book.not_run,
                  "interpreter_sha256": sha(TCM.read_bytes()),
                  "bagc_sha256": sha(a.bagc.read_bytes()) if a.bagc else None,
                  "native_sha256": sha(a.native.read_bytes()) if a.native else None}
        a.report.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return 1 if book.failures else 0


if __name__ == "__main__":
    sys.exit(main())
