#!/usr/bin/env python3
"""B9-05: the native self-hosting bootstrap (ADR-0025).

  Seed phase (the B8 path, C permitted):
    bagc0 (C++) builds bagc-native1 from the native compiler's source
    (selfhost/src + selfhost/native + selfhost/drivers/native.bag) through
    C11 and CC. This is the only step that uses C.
  Qualified phase (native code generation only, no C anywhere):
    bagc-native1 compiles the same source to bagc-native2;
    bagc-native2 compiles it to bagc-native3; bagc-native3 to bagc-native4.
  Every compilation goes through tools/b9/bagc_native.py, which starts the
  compiler alone with an empty environment and records a manifest.

Required, else exit 1:
  * every generation compiles its own source (outcome `return 0`);
  * bagc-native2 == bagc-native3 == bagc-native4, whole files, byte for byte
    (native2 is the C-built compiler's output, native3 a natively built
    compiler's: equality means they translate the source identically);
  * the other target's executable, compiled by native2 and by native3, is
    identical too (cross compilation does not depend on the host generation);
  * the validated IR of the compiler's source, printed by the `ir` driver
    compiled natively by native2 and by native3, equals `bagc0 ir`;
  * the B9 conformance groups pass with each of native1, native2 and native3
    as the compiler, and their outcome tables (outcome, exit status and the
    executable's SHA-256 for every input) are identical across generations;
  * with --vs-c: b9-vs-c (native-backend executables against C-backend
    executables, every corpus input) passes for native3;
  * the B8 compiler's drivers (emit, parse, check, ir), compiled by native3,
    reproduce bagc0 on every corpus input (tools/selfhost/diff_selfhost.py);
  * tools/b9/audit_no_c.py passes on native2..native4 (static) and for
    native3 compiling itself (dynamic: kernel tracepoints and a masked /usr
    on Linux; job-object process accounting and the loaded-module set under
    the debug API on Windows, A-03).

Profiles (CI-R2 WP-B1; owner decision OD-TC-01; A8-P3 §4; ADR-0026):
  The assembled native compiler source exceeds the bounded profile's 1 MiB source
  limit (L009), so every step that compiles or reads THAT source runs the general
  profile: the seed build, native1..native4, the cross builds, `bagc0 ir`, the
  validated-IR driver (drivers/irgeneral.bag, a general-only copy of drivers/ir.bag)
  and the dynamic no-C audit. The profile is chosen per call site from the
  source's role (COMPILER_PROFILE), never from its size or its bytes, and is
  recorded in the log. Everything else stays bounded: the B8 application drivers,
  the conformance groups (their own harness) and every corpus input. A required
  negative control shows the general-built native3 still rejects an over-limit
  bounded program with L009, so the exemption does not leak to user programs.

Usage: bootstrap_native.py BAGC0 WORK --cc CC [--report FILE] [--vs-c] [--skip-corpus]
"""
import argparse, datetime, hashlib, json, os, pathlib, platform, shutil, subprocess, sys, time

REPO = pathlib.Path(__file__).resolve().parents[2]
WIN = os.name == "nt"
EXE = ".exe" if WIN else ""
TARGET = "x86_64-windows" if WIN else "x86_64-linux"
OTHER = "x86_64-linux" if WIN else "x86_64-windows"
B9 = REPO / "tools/b9"
BOUNDED_SOURCE_LIMIT = 1048576   # B1-CORE §1.4 kMaxSourceBytes, L009
COMPILER_PROFILE = "general"     # OD-TC-01: the self-host compiler source only (see the module docstring)


def sha(p):
    return hashlib.sha256(pathlib.Path(p).read_bytes()).hexdigest()


def run(cmd, **kw):
    return subprocess.run([str(c) for c in cmd], stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kw)


def git_head():
    r = run(["git", "-C", REPO, "rev-parse", "HEAD"])
    dirty = run(["git", "-C", REPO, "status", "--porcelain", "--untracked-files=no"]).stdout.strip()
    return r.stdout.decode().strip() + (" (with uncommitted changes)" if dirty else "")


def assemble(driver, out):
    parts = sorted((REPO / "selfhost/src").glob("*.bag"))
    if driver == "native":
        parts += sorted((REPO / "selfhost/native").glob("*.bag"))
    parts.append(REPO / f"selfhost/drivers/{driver}.bag")
    out.write_bytes(b"".join(p.read_bytes() for p in parts))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("bagc0")
    ap.add_argument("work")
    ap.add_argument("--cc", default=os.environ.get("CC", "cc"))
    ap.add_argument("--report")
    ap.add_argument("--vs-c", action="store_true", help="also run b9-vs-c with native3 (compiles every input with CC too)")
    ap.add_argument("--skip-corpus", action="store_true", help="only the fixed-point checks (not a full run)")
    a = ap.parse_args()
    bagc0 = str(pathlib.Path(a.bagc0).resolve())
    work = pathlib.Path(a.work).resolve()
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    log, ok = [], [True]

    def note(line):
        print(line, flush=True)
        log.append(line)

    def fail(line):
        ok[0] = False
        note("FAIL " + line)

    src = assemble("native", work / "native.bag")
    note(f"source: native.bag (selfhost/src + selfhost/native + drivers/native.bag), {src.stat().st_size} bytes, sha256 {sha(src)}")
    note(f"host target: {TARGET}")

    note(f"profiles: {COMPILER_PROFILE} for the compiler source and the validated-IR driver (OD-TC-01); "
         "bounded for the B8 application drivers, the conformance groups and every corpus input")

    def build(gen, compiler, out, target=TARGET, source=src, profile="bounded"):
        cmd = [sys.executable, B9 / "bagc_native.py", "build", source, "-o", out, "--target", target,
               "--generation", str(gen), "--profile", profile]
        cmd += ["--backend", "c", "--bagc", bagc0, "--cc", a.cc] if compiler is None else ["--compiler", compiler]
        t0 = time.monotonic()
        r = run(cmd)
        dt = time.monotonic() - t0
        man = pathlib.Path(str(out) + ".manifest.json")
        info = json.loads(man.read_text()) if man.is_file() else {}
        if r.returncode != 0:
            fail(f"build of {pathlib.Path(out).name}: exit {r.returncode}: {r.stdout[-300:]!r} {r.stderr[-300:]!r}")
            return None
        return dt, info

    # ---- seed phase
    gens = {1: work / f"bagc-native1{EXE}"}
    res = build("seed", None, gens[1], profile=COMPILER_PROFILE)
    if res is None:
        return finish(a, log, ok, bagc0)
    note(f"SEED  bagc-native1 = bagc0 build (C11 + `{a.cc}`), sha256 {sha(gens[1])}, {gens[1].stat().st_size} bytes, {res[0]:.1f} s")

    # ---- qualified phase: native code generation only
    for g in (1, 2, 3):
        out = work / f"bagc-native{g + 1}{EXE}"
        res = build(g + 1, gens[g], out, profile=COMPILER_PROFILE)
        if res is None:
            return finish(a, log, ok, bagc0)
        gens[g + 1] = out
        info = res[1]
        note(f"NATIVE bagc-native{g + 1} = bagc-native{g} on native.bag: outcome {info.get('compiler_outcome')!r}, "
             f"{out.stat().st_size} bytes, sha256 {sha(out)}, compile {info.get('elapsed_seconds')} s, "
             f"processes {len(info.get('processes_started', []))}, assembler/linker/C compiler: none")
    if sha(gens[2]) == sha(gens[3]) == sha(gens[4]):
        note("fixed point: bagc-native2 == bagc-native3 == bagc-native4 (whole file, byte-identical)")
    else:
        fail("bagc-native2, -3 and -4 are not identical")
    # The text alone (everything after the headers up to the end of the file) is implied by whole-file equality.

    cross = {}
    for g in (2, 3):
        out = work / f"cross-by-native{g}-{OTHER}"
        if build(f"cross{g}", gens[g], out, target=OTHER, profile=COMPILER_PROFILE) is not None:
            cross[g] = sha(out)
    if len(cross) == 2 and cross[2] == cross[3]:
        note(f"cross target {OTHER}: compiled by native2 and native3, identical, sha256 {cross[2]}")
    else:
        fail(f"cross target {OTHER}: {cross}")

    # ---- validated IR of the compiler's own source
    ir_src = assemble("irgeneral", work / "irgeneral.bag")
    r = run([bagc0, "ir", "--profile", COMPILER_PROFILE, src])
    ref_ir = r.stdout
    note(f"bagc0 ir --profile {COMPILER_PROFILE} on native.bag: exit {r.returncode}, {len(ref_ir)} bytes, "
         f"sha256 {hashlib.sha256(ref_ir).hexdigest()}")
    if r.returncode != 0:
        fail(f"bagc0 ir --profile {COMPILER_PROFILE} on native.bag: exit {r.returncode} (no reference IR)")
    for g in (2, 3):
        ir_exe = work / f"ir-by-native{g}{EXE}"
        if build(f"ir{g}", gens[g], ir_exe, source=ir_src, profile=COMPILER_PROFILE) is None:
            continue
        r = run([ir_exe], input=src.read_bytes())
        if r.returncode == 0 and ref_ir and r.stdout == ref_ir:
            note(f"validated IR: the `ir` driver compiled by native{g} prints bagc0's IR for native.bag (identical)")
        else:
            fail(f"validated IR by native{g}: exit {r.returncode}, {'same' if r.stdout == ref_ir else 'different'} IR")

    # ---- the general profile does not leak: native3 (general-built) on an over-limit BOUNDED program
    over = work / "over-limit-bounded.bag"
    body = b"fn main() -> i64 {\n    return 0;\n}\n"
    over.write_bytes(b"// L009 negative control\n" * ((BOUNDED_SOURCE_LIMIT + 1) // 25 + 1) + body)
    r = run([sys.executable, B9 / "bagc_native.py", "build", over, "-o", work / f"over-limit{EXE}",
             "--target", TARGET, "--generation", "l009", "--compiler", gens[3]])
    if r.returncode == 1 and r.stdout.startswith(b"L009 1:1") and not (work / f"over-limit{EXE}").exists():
        note(f"bounded limit kept: native3 rejects a {over.stat().st_size}-byte bounded program with L009 1:1")
    else:
        fail(f"bounded limit NOT enforced by native3: exit {r.returncode}, {r.stdout[:60]!r}")

    # ---- conformance per generation
    groups = ("b9-spike,b9-runtime,b9-native-seed,b9-native-independent,b9-b3-native-seed,b9-b3-native-independent,"
              "b9-b302-native-seed,b9-b302-native-independent,b9-b8-native-seed,b9-b8-native-independent,"
              "b9-b8-io-failures,b9-native-diff,b9-b3-native-diff,b9-b302-native-diff,b9-b8-native-diff")
    tables = {}
    memo = work / "oracle-memo.tsv"  # the reference outcomes, which do not depend on the compiler generation
    memo.unlink(missing_ok=True)
    if a.skip_corpus:
        note("per-generation conformance: NOT RUN (--skip-corpus)")
    else:
        for g in (1, 2, 3):
            gg = groups + (",b9-vs-c" if a.vs_c and g == 3 else "")
            tsv = work / f"outcomes-native{g}.tsv"
            cmd = [sys.executable, REPO / "tools/b1/conformance.py", "--bageval", REPO / "evaluator/bageval.py",
                   "--native-compiler", gens[g], "--work", work / f"conf{g}", "--groups", gg, "--outcomes", tsv,
                   "--oracle-memo", memo]
            if a.vs_c and g == 3:
                cmd += ["--bagc", bagc0, "--cc", a.cc]
            t0 = time.monotonic()
            r = run(cmd)
            out = r.stdout.decode(errors="replace").strip().splitlines()
            note(f"conformance with bagc-native{g} as the compiler ({time.monotonic() - t0:.0f} s): exit {r.returncode}")
            for line in out:
                note("    " + line)
            if r.returncode != 0:
                fail(f"conformance with bagc-native{g}")
            # The b9-vs-c rows (native3 only) are compared against the C backend, not across generations.
            rows = [l for l in tsv.read_text(encoding="utf-8").splitlines() if not l.startswith("b9-vs-c")] if tsv.is_file() else []
            tables[g] = rows
        if tables.get(1) and tables.get(1) == tables.get(2) == tables.get(3):
            note(f"outcome tables identical across native1, native2, native3: {len(tables[1]) - 1} rows "
                 "(outcome, exit status, executable sha256)")
        else:
            fail("outcome tables differ across generations")

    # ---- representative applications: the B8 compiler, compiled natively
    if not a.skip_corpus:
        for driver, mode in (("emit", "emit-c"), ("parse", "parse"), ("check", "check"), ("ir", "ir")):
            s = assemble(driver, work / f"app-{driver}.bag")
            exe = work / f"app-{driver}-by-native3{EXE}"
            if build(f"app-{driver}", gens[3], exe, source=s, profile="bounded") is None:
                continue
            t0 = time.monotonic()
            r = run([sys.executable, REPO / "tools/selfhost/diff_selfhost.py", mode, bagc0, exe, "--show", "5"])
            last = (r.stdout.decode(errors="replace").strip().splitlines() or ["(no output)"])[-1]
            if r.returncode == 0:
                note(f"application: B8 `{driver}` driver compiled by native3 vs bagc0 {mode}: PASS: {last} ({time.monotonic() - t0:.0f} s)")
            else:
                fail(f"application `{driver}` by native3: {last}")

    # ---- no-C audit
    r = run([sys.executable, B9 / "audit_no_c.py", "static", gens[2], gens[3], gens[4]])
    for line in r.stdout.decode(errors="replace").strip().splitlines():
        note("    audit " + line)
    if r.returncode != 0:
        fail("static audit")
    inp = work / "native-input.txt"
    inp.write_bytes(f"target {TARGET}\nprofile {COMPILER_PROFILE}\n".encode() + src.read_bytes())
    r = run([sys.executable, B9 / "audit_no_c.py", "dynamic", gens[3], inp, gens[4]])
    for line in r.stdout.decode(errors="replace").strip().splitlines():
        note("    audit " + line)
    if r.returncode != 0:
        fail("dynamic audit")
    return finish(a, log, ok, bagc0)


def finish(a, log, ok, bagc0):
    # A-03: a check that could not run is never folded silently into PASS.
    unrun = sorted({l.strip() for l in log if "NOT RUN" in l or l.strip().startswith("SKIP")})
    verdict = ("PASS" + (f", with {len(unrun)} check(s) NOT RUN or SKIP (not passes): " + " | ".join(unrun) if unrun else "")
               if ok[0] else "FAIL")
    print(f"result: {verdict}", flush=True)
    log.append(f"result: {verdict}")
    if a.report:
        cc = run([*a.cc.split(), "--version"]).stdout.decode(errors="replace").splitlines()
        lines = [f"# B9-05 native bootstrap evidence: {platform.system()} {platform.machine()}", "",
                 f"Generated by `tools/b9/bootstrap_native.py` on {datetime.datetime.now(datetime.timezone.utc):%Y-%m-%d %H:%M} UTC.", "",
                 "| Item | Value |", "|---|---|",
                 f"| Commit | `{git_head()}` |",
                 f"| Host | {platform.platform()} |",
                 f"| Python | {platform.python_version()} |",
                 f"| Seed C compiler (seed phase only) | `{a.cc}`: {cc[0] if cc else 'unknown'} |",
                 f"| bagc0 | `{bagc0}`, sha256 `{sha(bagc0)}` |",
                 f"| Compiler-source profile | `{COMPILER_PROFILE}` (OD-TC-01); bounded elsewhere |",
                 f"| Result | **{'PASS' if ok[0] else 'FAIL'}**" + (f" ({len(unrun)} NOT RUN/SKIP, see the log)" if ok[0] and unrun else "") + " |", "", "## Log", "", "```", *log, "```", ""]
        pathlib.Path(a.report).write_text("\n".join(lines), encoding="utf-8")
    return 0 if ok[0] else 1


if __name__ == "__main__":
    sys.exit(main())
