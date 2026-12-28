#!/usr/bin/env python3
"""MODULES (ADR-0023): conformance and differential test of the module elaborators.

    conformance.py --bagc BAGC --elaborator BAGC_MODULES [--cc CC] [--native BAGC_NATIVE] [--fuzz N] [--seed S]

Each case is a directory of conformance/modules/cases, written from docs/spec/MODULES.md:
main.bag, its modules, and `expect`, the independent oracle:

    check ok | check CODE line:col [MODULE]     the first diagnostic of `bagc check`
    return N                                    what running the program returns
    stdout TEXT                                 what it writes (with \\n escapes)
    path DIR                                    --module-path DIR, relative to the case (repeatable)
    allow S                                     --allow S

For every case this requires:
  * `check` from bagc and from bageval to equal the expected line;
  * bagc, bageval and the Bag-Lang elaborator (selfhost/modules) to print byte-identical
    flat text and position map, or the same diagnostic;
  * for a valid program: the same result from the evaluator, from hosted C (with --cc) and from
    the native back end (with --native), each compiling the flat text.

A chain of 4 096 modules must elaborate, and one more is M009, in all three: this tests the
current documented implementation resource cap, not an abstract language limit.

--jobs N runs cases in parallel; --fail-fast stops at the first failing case.
--fuzz N also mutates the valid cases N times, by replacing, deleting or duplicating tokens, and
requires all three elaborators to agree on each mutant. Agreement is the only check there: a
mutant has no oracle. Exit status 0 iff everything passes; anything not run is printed NOT RUN.
"""
import argparse, concurrent.futures, os, pathlib, random, re, shutil, subprocess, sys, tempfile, threading

REPO = pathlib.Path(__file__).resolve().parents[2]
CASES = REPO / "conformance/modules/cases"
EVAL = pathlib.Path(os.environ.get("BAG_MODULES_EVALUATOR") or REPO / "evaluator/bageval.py")
EXE = ".exe" if os.name == "nt" else ""
_BAGEVAL_MOD = None
_BAGEVAL_LOCK = threading.Lock()


def _get_inproc_bageval():
    global _BAGEVAL_MOD
    if _BAGEVAL_MOD is not None:
        return _BAGEVAL_MOD
    if EVAL.resolve() != (REPO / "evaluator/bageval.py").resolve():
        return None
    import importlib.util
    spec = importlib.util.spec_from_file_location("_bag_inproc_bageval", EVAL)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    _BAGEVAL_MOD = mod
    return mod


def _bageval_elaborate_inproc(case_dir, paths, what):
    """CI-R4 R4-F10: call evaluator/bageval.py elaborate() in-process during single-threaded fuzzing.

    Always emits LF (matching evaluator/bageval.py's reconfigure(newline='\\n') on Windows) and
    falls back to subprocess on RecursionError/MemoryError or custom BAG_MODULES_EVALUATOR.
    """
    with _BAGEVAL_LOCK:
        mod = _get_inproc_bageval()
        if mod is None:
            return None
        old_cwd = os.getcwd()
        try:
            os.chdir(case_dir)
            try:
                with open("main.bag", "rb") as fh:
                    data = fh.read(mod.MAX_SOURCE + 1)
            except OSError:
                return None
            try:
                program = mod.elaborate("main.bag", data, list(paths))
                if what == "flat":
                    out = bytes(program.flat) if program is not None else data
                else:
                    out = (mod.map_text(program) if program is not None else "").encode("utf-8")
                return 0, out
            except mod.Reject as r:
                return 1, mod.reject_line(r, None).encode("utf-8") + b"\n"
            except (RecursionError, MemoryError):
                return None
        finally:
            os.chdir(old_cwd)


def run(cmd, cwd=None, stdin=None, timeout=120):
    r = subprocess.run(cmd, cwd=cwd, input=stdin, capture_output=True, timeout=timeout)
    return r.returncode, r.stdout, r.stderr


class Tools:
    def __init__(self, a):
        self.bagc = str(pathlib.Path(a.bagc).resolve())
        self.elaborator = str(pathlib.Path(a.elaborator).resolve())
        self.native = str(pathlib.Path(a.native).resolve()) if a.native else None
        self.cc = a.cc

    def elaborators(self, case_dir, paths, what, *, inproc_bageval=False):
        """(status, stdout) of `what` ("flat" or "map") from each implementation, by name."""
        mp = sum((["--module-path", p] for p in paths), [])
        results = {}
        flag = [] if what == "flat" else ["--map"]
        results["bagc"] = run([self.bagc, "modules"] + flag + mp + ["main.bag"], cwd=case_dir)[:2]
        inproc = _bageval_elaborate_inproc(case_dir, paths, what) if inproc_bageval else None
        if inproc is not None:
            results["bageval"] = inproc
        else:
            results["bageval"] = run([sys.executable, str(EVAL)] + mp + ["--flat" if what == "flat" else "--flat-map", "main.bag"],
                                     cwd=case_dir)[:2]
        directives = what + "\nroot \n" + "".join(f"path {p}\n" for p in paths) + "entry main.bag\n"
        results["selfhost"] = run([self.elaborator], cwd=case_dir, stdin=directives.encode())[:2]
        return results


def read_expect(case_dir):
    spec = {"paths": [], "allow": None, "check": None, "return": None, "stdout": None}
    for line in (case_dir / "expect").read_text(encoding="ascii").splitlines():
        key, _, value = line.partition(" ")
        if key == "path":
            spec["paths"].append(value)
        elif key in spec:
            spec[key] = value
    return spec


def agree(results):
    values = list(results.values())
    return all(v == values[0] for v in values)


def show(results):
    return "; ".join(f"{k}: status {v[0]}, {v[1][:90]!r}" for k, v in results.items())


def check_case(tools, case_dir, work):
    failures = []
    spec = read_expect(case_dir)
    mp = sum((["--module-path", p] for p in spec["paths"]), [])
    allow = ["--allow", spec["allow"]] if spec["allow"] else []
    want = spec["check"]

    def judged(name, status, out):
        got = out.decode(errors="replace").strip()
        if got != want:
            failures.append(f"{name}: expected {want!r}, got {got!r} (status {status})")

    # With --allow, the library goes after the flat text: the compilers see the flat text below.
    flat_res = tools.elaborators(case_dir, spec["paths"], "flat")
    if not agree(flat_res):
        failures.append("flat text differs: " + show(flat_res))
    map_res = tools.elaborators(case_dir, spec["paths"], "map")
    if not agree(map_res):
        failures.append("map differs: " + show(map_res))
    if spec["allow"]:
        flat = flat_res["bagc"][1]
        lib = b"".join((REPO / "lib/sys" / f"{s}.bag").read_bytes() for s in ["00-sys"] + spec["allow"].split(","))
        whole = work / "flat-with-lib.bag"
        whole.write_bytes(flat + lib)
        judged("bagc check", *run([tools.bagc, "check"] + allow + [str(whole)])[:2])
        judged("bageval check", *run([sys.executable, str(EVAL)] + allow + ["--check", str(whole)])[:2])
        source = whole
    else:
        judged("bagc check", *run([tools.bagc, "check"] + mp + ["main.bag"], cwd=case_dir)[:2])
        judged("bageval check", *run([sys.executable, str(EVAL)] + mp + ["--check", "main.bag"], cwd=case_dir)[:2])
        source = work / "flat.bag"
        source.write_bytes(flat_res["bagc"][1])
    if want != "ok" or spec["return"] is None:
        return failures, None

    expected = spec["return"]
    stdout = (spec["stdout"] or "").encode().decode("unicode_escape").encode("latin-1") if spec["stdout"] else b""
    results = {}
    st, out, err = run([sys.executable, str(EVAL)] + allow + [str(source)], cwd=work)
    text = (out + err).decode(errors="replace")
    if f"return {expected}" not in text:
        failures.append(f"bageval: expected return {expected}: {text[:200]!r}")
    results["eval"] = out
    variants = []
    if tools.cc:
        variants.append(("c", [tools.bagc, "build", str(source), "-o", str(work / ("c" + EXE)), "--cc", tools.cc] + allow,
                         None))
    if tools.native:
        header = "target x86_64-windows\n" if os.name == "nt" else "target x86_64-linux\n"
        if spec["allow"]:
            header += "allow " + " ".join(spec["allow"].split(",")) + "\n"
        variants.append(("native", None, header))
    for name, cmd, header in variants:
        exe = work / (name + EXE)
        if cmd:
            st, out, err = run(cmd, timeout=300)
            if st != 0:
                failures.append(f"{name} build failed: {(out + err)[:300]!r}")
                continue
        else:
            st, out, err = run([tools.native], stdin=header.encode() + source.read_bytes(), timeout=300)
            if st != 0:
                failures.append(f"{name} build failed: status {st}, {(out + err)[:300]!r}")
                continue
            exe.write_bytes(out)
            exe.chmod(0o755)
        st, out, err = run([str(exe)], cwd=work)
        got = (out + err).decode(errors="replace")
        if f"return {expected}" not in got and st != int(expected):
            failures.append(f"{name}: expected return {expected}: status {st}, {got[:200]!r}")
        results[name] = out
    if stdout and any(v != stdout for v in results.values()):
        failures.append(f"stdout differs from expected {stdout!r}: {results!r}")
    elif not agree({k: (0, v) for k, v in results.items()}):
        failures.append(f"stdout differs between paths: {results!r}")
    return failures, sorted(results)


TOKEN = re.compile(rb"[A-Za-z_][A-Za-z0-9_]*|[0-9]+|::|->|=>|==|\.\.|\S")
REPLACEMENTS = [b"::", b":", b".", b"use", b"pub", b"as", b";", b"{", b"}", b"(", b")", b"fn", b"struct", b"enum", b"error",
                b"main", b"let", b"mut", b"a__b", b"x", b"vec", b"vec::add", b"1", b"module", b"_x", b"x_", b"while"]


def mutate(rng, data):
    tokens = list(TOKEN.finditer(data))
    if not tokens:
        return data
    t = rng.choice(tokens)
    choice = rng.randrange(4)
    if choice == 0:
        return data[:t.start()] + rng.choice(REPLACEMENTS) + data[t.end():]
    if choice == 1:
        return data[:t.start()] + data[t.end():]
    if choice == 2:
        return data[:t.end()] + b" " + t.group(0) + data[t.end():]
    return data[:t.start()] + rng.choice(REPLACEMENTS) + b" " + data[t.start():]


def fuzz(tools, count, seed, work):
    rng = random.Random(seed)
    valid = []
    for case in sorted(CASES.iterdir()):
        if case.is_dir() and read_expect(case)["check"] == "ok" and not read_expect(case)["allow"]:
            valid.append(case)
    bad = 0
    accepted = 0
    for n in range(count):
        source = rng.choice(valid)
        target = work / "fuzz"
        if target.exists():
            shutil.rmtree(target)
        shutil.copytree(source, target)
        files = sorted(p for p in target.rglob("*.bag"))
        victim = rng.choice(files)
        data = victim.read_bytes()
        for _ in range(rng.randrange(1, 3)):
            data = mutate(rng, data)
        victim.write_bytes(data)
        paths = read_expect(source)["paths"]
        for what in ("flat", "map"):
            res = tools.elaborators(target, paths, what, inproc_bageval=True)
            if not agree(res):
                bad += 1
                print(f"FAIL fuzz {n} ({source.name}/{victim.relative_to(target)}, seed {seed}): {what}: {show(res)}")
                keep = work / f"fuzz-fail-{n}"
                if keep.exists():
                    shutil.rmtree(keep)
                shutil.copytree(target, keep)
                break
            if what == "flat" and res["bagc"][0] == 0:
                accepted += 1
    print(f"fuzz: {count} mutants, {accepted} elaborated, {count - accepted} rejected, {bad} disagreements (seed {seed})")
    return bad


def limit(tools, work):
    """§3.5: 4 096 modules in a chain, the root being one; then one more."""
    def chain(count):
        d = work / f"chain-{count}"
        d.mkdir()
        (d / "main.bag").write_bytes(b"use m1;\nfn main() -> i64 { return m1::f(); }\n")
        for k in range(1, count):
            body = f"use m{k + 1};\npub fn f() -> i64 {{ return m{k + 1}::f(); }}\n" if k + 1 < count else "pub fn f() -> i64 { return 0; }\n"
            (d / f"m{k}.bag").write_bytes(body.encode())
        return d

    bad = 0
    res = tools.elaborators(chain(4096), [], "flat")
    if not agree(res) or res["bagc"][0] != 0:
        print(f"FAIL limit: 4096 modules: {show(res)}")
        bad += 1
    else:
        print(f"PASS limit: 4096 modules elaborate, {len(res['bagc'][1])} bytes, in all three")
    res = tools.elaborators(chain(4097), [], "flat")
    want = b"M009 1:5 m4095\n"
    if not agree(res) or res["bagc"][1] != want:
        print(f"FAIL limit: 4097 modules: {show(res)}")
        bad += 1
    else:
        print("PASS limit: 4097 modules are M009, in all three")
    # §5.4: the source limit applies to each file, and to the flat text.
    big = work / "big-file"
    big.mkdir()
    (big / "main.bag").write_bytes(b"use a;\nfn main() -> i64 { return 0; }\n")
    (big / "a.bag").write_bytes(b"// pad\n" * (1048576 // 7 + 1))
    res = tools.elaborators(big, [], "flat")
    if not agree(res) or res["bagc"][1] != b"L009 1:1 a\n":
        print(f"FAIL limit: an oversized module: {show(res)}")
        bad += 1
    else:
        print("PASS limit: an oversized module is L009, in all three")
    whole = work / "big-flat"
    whole.mkdir()
    (whole / "main.bag").write_bytes(b"use a;\nuse b;\nfn main() -> i64 { return 0; }\n")
    (whole / "a.bag").write_bytes(b"// pad\n" * 100000)
    (whole / "b.bag").write_bytes(b"// pad\n" * 100000)
    res = tools.elaborators(whole, [], "flat")
    checks = [run([tools.bagc, "check", "main.bag"], cwd=whole)[1], run([sys.executable, str(EVAL), "--check", "main.bag"], cwd=whole)[1]]
    if not agree(res) or res["bagc"][0] != 0 or checks != [b"L009 1:1\n", b"L009 1:1\n"]:
        print(f"FAIL limit: an oversized flat text: {show(res)}; {checks}")
        bad += 1
    else:
        print("PASS limit: files within the limit, flat text over it: L009 from the compiler, in bagc and bageval")
    return bad


def general_modules(tools, work):
    """B10 profile crosses the module elaboration boundary without a bounded source cap."""
    d = work / "general-module-profile"
    d.mkdir()
    (d / "main.bag").write_text(
        "use m;\nfn main() -> i64 { return m::pick(); }\n", encoding="ascii")
    body = ("// padding\n" * (1048576 // len("// padding\n") + 1)).encode("ascii")
    source = body + b"pub fn pick() -> i64 {\n    let mut values: [2]i64 = [7, 42];\n    let ix: size = 1;\n    if extent(values) != 2 { return 0; }\n    return values[ix];\n}\n"
    (d / "m.bag").write_bytes(source)
    bagc = tools.bagc
    evaluator = [sys.executable, str(EVAL)]
    mp = ["--module-path", str(d)]
    bad = 0

    bounded = [run([bagc, "check"] + mp + ["main.bag"], cwd=d)[:2],
               run(evaluator + mp + ["--check", "main.bag"], cwd=d)[:2]]
    expected_bounded = (1, b"L009 1:1 m\n")
    if any(result != expected_bounded for result in bounded):
        print(f"FAIL general modules: bounded imported module should be L009: {bounded}")
        bad += 1
    else:
        print("PASS general modules: bounded rejects an imported source over 1 MiB as L009")

    general = [run([bagc, "check", "--profile", "general"] + mp + ["main.bag"], cwd=d)[:2],
               run(evaluator + ["--profile", "general"] + mp + ["--check", "main.bag"], cwd=d)[:2]]
    expected_general = (0, b"ok\n")
    if any(result != expected_general for result in general):
        print(f"FAIL general modules: general check: {general}")
        bad += 1
    else:
        print("PASS general modules: imported >1 MiB file and flat program check under general")

    ev = run(evaluator + ["--profile", "general"] + mp + [str(d / "main.bag")])
    if ev[0] != 0 or b"return 42" not in ev[1] + ev[2]:
        print(f"FAIL general modules: evaluator size index: {ev}")
        bad += 1
    else:
        print("PASS general modules: evaluator composes size index through imported module")

    if tools.cc:
        out = work / ("general-module" + EXE)
        build = run([bagc, "build", "main.bag", "-o", str(out), "--cc", tools.cc,
                     "--profile", "general"] + mp, cwd=d, timeout=600)
        if build[0] != 0:
            print(f"FAIL general modules: hosted C build: {(build[1] + build[2])[-400:]!r}")
            bad += 1
        else:
            result = run([str(out)], cwd=d)
            if result[0] != 0 or b"return 42" not in result[1] + result[2]:
                print(f"FAIL general modules: hosted C size index: {result}")
                bad += 1
            else:
                print("PASS general modules: hosted C composes size index through imported module")
    else:
        print("NOT RUN general modules: hosted C (no --cc)")

    if tools.native:
        out = work / ("general-module-native" + EXE)
        cmd = [sys.executable, str(REPO / "tools/b9/bagc_native.py"), "build", str(d / "main.bag"),
               "-o", str(out), "--module-path", str(d), "--profile", "general", "--compiler", tools.native]
        build = run(cmd, cwd=d, timeout=600)
        if build[0] != 0:
            print(f"FAIL general modules: native build: {(build[1] + build[2])[-400:]!r}")
            bad += 1
        else:
            result = run([str(out)], cwd=d)
            if result[0] != 0 or b"return 42" not in result[1] + result[2]:
                print(f"FAIL general modules: native size index: {result}")
                bad += 1
            else:
                print("PASS general modules: native backend composes size index through imported module")
    else:
        print("NOT RUN general modules: native backend (no --native)")

    traversal = work / "module-path-traversal"
    traversal.mkdir()
    (traversal / "main.bag").write_text(
        "use ..::secret;\nfn main() -> i64 { return 0; }\n", encoding="ascii")
    (work / "secret.bag").write_text("pub fn value() -> i64 { return 1; }\n", encoding="ascii")
    result = tools.elaborators(traversal, [], "flat")
    if not agree(result) or result["bagc"] != (1, b"P001 1:5\n"):
        print(f"FAIL module paths: parent traversal is rejected by all elaborators: {show(result)}")
        bad += 1
    else:
        print("PASS module paths: import syntax cannot traverse above its search root")

    case_dir = work / "module-path-case"
    case_dir.mkdir()
    (case_dir / "main.bag").write_text(
        "use lower;\nfn main() -> i64 { return lower::value(); }\n", encoding="ascii")
    (case_dir / "Lower.bag").write_text("pub fn value() -> i64 { return 4; }\n", encoding="ascii")
    result = tools.elaborators(case_dir, [], "flat")
    case_ok = agree(result) and result["bagc"][0] == (0 if os.name == "nt" else 1)
    if not case_ok or (os.name != "nt" and result["bagc"][1] != b"M001 1:5\n"):
        print(f"FAIL module paths: filesystem case behaviour: {show(result)}")
        bad += 1
    else:
        disposition = "case-insensitive lookup documented on this host" if os.name == "nt" else "case mismatch fails on this host"
        print(f"PASS module paths: {disposition}")

    # §3.2 "the first readable file wins": an existing but unreadable candidate is skipped (CI-R3 F-SPEC12-01).
    unreadable = work / "module-path-unreadable"
    (unreadable / "alt").mkdir(parents=True)
    (unreadable / "main.bag").write_text("use lower;\nfn main() -> i64 { return lower::value(); }\n", encoding="ascii")
    (unreadable / "alt" / "lower.bag").write_text("pub fn value() -> i64 { return 5; }\n", encoding="ascii")
    blocked = unreadable / "lower.bag"
    blocked.write_text("pub fn value() -> i64 { return 6; }\n", encoding="ascii")
    blocked.chmod(0)
    try:
        try:
            blocked.open("rb").close()
            can_deny = False
        except OSError:
            can_deny = True
        if not can_deny:
            print("NOT RUN  module paths: unreadable candidate (this user can still read a mode-000 file, "
                  "or the host has no POSIX permission denial)")
        else:
            result = tools.elaborators(unreadable, ["alt"], "flat")
            if not agree(result) or result["bagc"][0] != 0 or b"return 5;" not in result["bagc"][1] \
                    or b"return 6;" in result["bagc"][1]:
                print(f"FAIL module paths: unreadable candidate is skipped by all elaborators: {show(result)}")
                bad += 1
            else:
                print("PASS module paths: unreadable candidate is skipped, the next root wins, in all three")
            result = tools.elaborators(unreadable, ["alt"], "map")
            if not agree(result) or result["bagc"][0] != 0 or b"lower.bag" not in result["bagc"][1]:
                print(f"FAIL module paths: unreadable candidate skipped in the position map by all elaborators: {show(result)}")
                bad += 1
            else:
                print("PASS module paths: unreadable candidate is skipped in the position map, in all three")
            result = tools.elaborators(unreadable, [], "flat")
            if not agree(result) or result["bagc"] != (1, b"M001 1:5\n"):
                print(f"FAIL module paths: unreadable only candidate is M001 in all elaborators: {show(result)}")
                bad += 1
            else:
                print("PASS module paths: unreadable only candidate is M001, in all three")
    finally:
        blocked.chmod(0o644)
    return bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bagc", required=True)
    ap.add_argument("--elaborator", required=True, help="the Bag-Lang elaborator: selfhost/drivers/modules.bag, built")
    ap.add_argument("--cc")
    ap.add_argument("--native")
    ap.add_argument("--fuzz", type=int, default=0)
    ap.add_argument("--seed", type=int, default=136)
    ap.add_argument("--only")
    ap.add_argument("--jobs", type=int, default=1)
    ap.add_argument("--fail-fast", action="store_true")
    ap.add_argument("--no-limit", action="store_true")
    a = ap.parse_args()
    tools = Tools(a)
    if not a.cc:
        print("NOT RUN  hosted C execution (no --cc)")
    if not a.native:
        print("NOT RUN  native execution (no --native)")
    work = pathlib.Path(tempfile.mkdtemp(prefix="modules-"))
    failed = 0
    total = 0
    executed = 0
    selected = [c for c in sorted(CASES.iterdir()) if c.is_dir() and not (a.only and a.only not in c.name)]

    def one(case):
        case_work = work / case.name
        case_work.mkdir()
        return case, check_case(tools, case, case_work)

    with concurrent.futures.ThreadPoolExecutor(max_workers=a.jobs) as pool:
        for case, (failures, paths) in pool.map(one, selected):
            total += 1
            if paths:
                executed += 1
            if failures:
                failed += 1
                print(f"FAIL {case.name}", flush=True)
                for f in failures:
                    print(f"     {f}")
                if a.fail_fast:
                    pool.shutdown(wait=False, cancel_futures=True)
                    break
            else:
                print(f"PASS {case.name}" + (f" ({', '.join(paths)})" if paths else ""), flush=True)
    print(f"cases: {total}, failed {failed}, executed {executed}")
    bad = fuzz(tools, a.fuzz, a.seed, work) if a.fuzz else 0
    if not a.only and not a.no_limit and not (a.fail_fast and failed):
        bad += limit(tools, work)
    if not a.only:
        bad += general_modules(tools, work)
    if failed == 0 and bad == 0:
        shutil.rmtree(work, ignore_errors=True)
    else:
        print(f"work kept: {work}")
    return 1 if failed or bad else 0


if __name__ == "__main__":
    sys.exit(main())
