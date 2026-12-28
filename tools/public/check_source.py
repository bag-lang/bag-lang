#!/usr/bin/env python3
"""Build the public Bag-Lang source from nothing and test it.

    check_source.py --work DIR [--cc CC] [--quick] [--window] [--jobs N]

1. Every file must have the SHA-256 that PUBLIC-EXPORT.json gives, and no file may be missing.
2. CMake builds the C++ compiler, and its unit tests run.
3. tools/b9/bootstrap_native.py builds the Bag-Lang compiler with it, then lets that compiler build itself three times.
4. The results, and the -O3 builds, for Windows and Linux, must be the files whose SHA-256 PUBLIC-EXPORT.json gives:
   the released compilers.
5. Without --quick: the conformance, module, host-service, library, example and documentation tests.

CC is the C11 compiler for the tests of the C back end (default: cc; on Windows `zig cc -mcpu=baseline`). With a Zig CC,
Zig builds the C++ compiler too. The window tests open windows, so they run only with --window.
Each step's output is in DIR/logs. A check that was not run is named, and is never a pass. Exit status 0: nothing failed.
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
import pathlib
import shutil
import subprocess
import sys
import time

REPO = pathlib.Path(__file__).resolve().parents[2]
WIN = os.name == "nt"
EXE = ".exe" if WIN else ""
HOST, OTHER = ("x86_64-windows", "x86_64-linux") if WIN else ("x86_64-linux", "x86_64-windows")
DRIVER = REPO / "tools/b9/bagc_native.py"
BAGEVAL = REPO / "evaluator/bageval.py"
RESULTS = []


def sha(p):
    return hashlib.sha256(pathlib.Path(p).read_bytes()).hexdigest() if pathlib.Path(p).is_file() else None


def result(name, verdict, detail=""):
    RESULTS.append((name, verdict))
    print(f"{verdict:7} {name}{': ' + detail if detail else ''}", flush=True)
    return verdict == "PASS"


class Work:
    def __init__(self, a):
        self.dir = pathlib.Path(a.work).resolve()
        self.logs = self.dir / "logs"
        self.cc, self.jobs = a.cc, a.jobs
        self.bagc = None

    def step(self, name, *argv, **kw):
        """Run one command, keep its output, report it. Lines that say NOT RUN or SKIP are counted, not hidden."""
        t0 = time.monotonic()
        try:
            r = subprocess.run([str(x) for x in argv], capture_output=True, cwd=kw.get("cwd", REPO))
            rc, out = r.returncode, (r.stdout + r.stderr).decode("utf-8", "replace")
        except OSError as ex:
            rc, out = None, str(ex)
        log = self.logs / f"{name}.log"
        log.write_text(out, encoding="utf-8")
        skipped = sum(1 for l in out.splitlines() if l.strip().startswith(("SKIP", "NOT RUN")))
        detail = f"{time.monotonic() - t0:.0f} s" + (f", {skipped} lines say SKIP or NOT RUN" if skipped else "") + ("" if rc == 0 else f", exit {rc}, see {log}")
        return result(name, "PASS" if rc == 0 else "FAIL", detail)


def check_files(man):
    differ = [p for p, h in man["files"].items() if sha(REPO / p) != h]
    return result("source files", "FAIL" if differ else "PASS",
                  f"{len(differ)} missing or changed: {', '.join(differ[:5])}" if differ else f"{len(man['files'])} files as exported")


def build_cpp(w):
    b = w.dir / "build"
    zig = w.cc.split()[0] == "zig" or pathlib.Path(w.cc.split()[0]).stem == "zig"
    flags = ["-G", "Ninja", f"-DCMAKE_TOOLCHAIN_FILE={(REPO / 'tools/ci/zig-toolchain.cmake').as_posix()}"] if zig else []
    if not (w.step("cmake-configure", "cmake", "-S", REPO / "compiler", "-B", b, "-DCMAKE_BUILD_TYPE=Release", *flags)
            and w.step("cmake-build", "cmake", "--build", b, "--config", "Release", "--parallel", w.jobs)):
        return False
    at = next((d for d in (b, b / "Release") if (d / f"bagc{EXE}").is_file()), b)
    w.bagc = at / f"bagc{EXE}"
    return all([w.step(t, at / f"{t}{EXE}") for t in ("ir_tests", "analysis_tests", "build_tests")])


def bootstrap(w, man):
    b9 = w.dir / "bootstrap"
    done = w.step("bootstrap", sys.executable, REPO / "tools/b9/bootstrap_native.py", w.bagc, b9, "--cc", w.cc, "--skip-corpus")
    n3 = b9 / f"bagc-native3{EXE}"
    if not n3.is_file():
        return None
    made = {(HOST, "O0"): n3, (OTHER, "O0"): b9 / f"cross-by-native3-{OTHER}"}
    for target in (HOST, OTHER):
        made[target, "O3"] = w.dir / f"bagc-o3-{target}{'.exe' if 'windows' in target else ''}"
        w.step(f"build-o3-{target}", sys.executable, DRIVER, "build", b9 / "native.bag", "-o", made[target, "O3"], "--compiler", n3,
               "--profile", "general", "-O", "3", "--target", target)
    for (target, level), path in sorted(made.items()):
        want = man["compilers"].get(target, {}).get(level)
        result(f"compiler {target} {level}", "PASS" if want and sha(path) == want else "FAIL", f"sha256 {sha(path)}" + ("" if sha(path) == want else f", released {want}"))
    return made if done else None


def library_test(w, name, compiler, label, level, services):
    """A test of lib/std: its output must be the reference evaluator's, or for host services the fixed line."""
    d = w.dir / f"stdlib-{name}-{label}-O{level}"
    shutil.rmtree(d, ignore_errors=True)
    d.mkdir()
    src, exe = REPO / f"tests/stdlib/{name}.bag", d / f"{name}{EXE}"
    b = subprocess.run([sys.executable, str(DRIVER), "build", str(src), "-o", str(exe), "--compiler", str(compiler), "--module-path",
                        str(REPO / "lib"), "-O", level, *(["--allow", services] if services else [])], capture_output=True)
    if b.returncode:
        return f"{name}: build: {(b.stdout + b.stderr)[-200:]!r}"
    r = subprocess.run([str(exe)], cwd=d, capture_output=True, stdin=subprocess.DEVNULL)
    if services:
        want = b"LAYER2_SYS PASS\n"
    else:
        e = subprocess.run([sys.executable, str(BAGEVAL), "--module-path", str(REPO / "lib"), str(src)], capture_output=True, stdin=subprocess.DEVNULL)
        lines = e.stdout.replace(b"\r\n", b"\n").split(b"\n")
        want = b"\n".join(l for l in lines if not l.startswith(b"return ")).rstrip(b"\n") + b"\n"
        if e.returncode:
            return f"{name}: the evaluator: exit {e.returncode}"
    got = r.stdout.replace(b"\r\n", b"\n")
    return None if r.returncode == 0 and got == want else f"{name}: {label} -O{level}: exit {r.returncode}, output {got[-120:]!r}, expected {want[-120:]!r}"


def library(w, made):
    names = sorted(p.stem for p in (REPO / "tests/stdlib").glob("test_*.bag"))
    rows = [(w, n, made[HOST, c], c, lv, "files,clock" if n == "test_layer2_sys" else None) for n in names for c in ("O0", "O3") for lv in ("0", "3")]
    with concurrent.futures.ThreadPoolExecutor(2) as pool:
        bad = [x for x in pool.map(lambda r: library_test(*r), rows) if x]
    (w.logs / "stdlib.log").write_text("\n".join(bad), encoding="utf-8")
    result("stdlib", "PASS" if rows and not bad else "FAIL", f"{len(rows)} runs, {len(bad)} failed" + (f", see {w.logs / 'stdlib.log'}" if bad else ""))


def tests(w, made, window):
    py, n3 = sys.executable, made[HOST, "O0"]
    sys.path.insert(0, str(REPO / "tools/b9"))
    import bagc_native
    # Both now: bagc_native.py keeps one per compiler in the temporary folder, and on Windows two builds that start together
    # cannot both write it.
    elaborator, _ = (bagc_native.built_elaborator(argparse.Namespace(compiler=str(made[HOST, c]))) for c in ("O0", "O3"))
    both = ["--native", n3, "--c", w.bagc, "--cc", w.cc, "--eval", BAGEVAL]
    # The longest first. It repeats the bootstrap, and then compares every generation of the compiler on every test case.
    jobs = [("generations", py, REPO / "tools/b9/bootstrap_native.py", w.bagc, w.dir / "generations", "--cc", w.cc, "--vs-c"),
            ("conformance", py, REPO / "tools/b1/conformance.py", "--bagc", w.bagc, "--bageval", BAGEVAL, "--work", w.dir / "conformance", "--cc", w.cc),
            ("general-profile", py, REPO / "tools/b10/b10_qualify.py", "--bagc", w.bagc, "--native", n3, "--cc", w.cc, "--work", w.dir / "b10"),
            ("modules", py, REPO / "tools/modules/conformance.py", "--bagc", w.bagc, "--elaborator", elaborator, "--cc", w.cc, "--native", n3, "--fuzz", "2000", "--seed", "1"),
            ("c-bootstrap", py, REPO / "tools/selfhost/bootstrap.py", w.bagc, w.dir / "c-bootstrap", "--cc", w.cc),
            ("host-services", py, REPO / "tools/io/sys_conformance.py", "--work", w.dir / "sys", *both),
            ("bagsum", py, REPO / "tools/io/consumer_bagsum.py", "--work", w.dir / "bagsum", *both),
            ("documentation", py, REPO / "tools/dev/check_docs.py", "--work", w.dir / "docs", *both)]
    if WIN:
        jobs.append(("pe-relocatable", py, REPO / "tools/b9/test_pe_relocatable.py", "--compiler", n3, "--work", w.dir / "pe"))
    if window:
        jobs.append(("window", py, REPO / "tools/io/window_conformance.py", "--work", w.dir / "window", *both))
    else:
        result("window", "NOT RUN", "it opens windows; give --window")
    if shutil.which(os.environ.get("BAG_PINNED_ZIG") or "zig"):
        jobs.append(("language-server", py, REPO / "tools/package/build_installed_lsp.py", "--o0", n3, "--o3", made[HOST, "O3"], "--work", w.dir / "lsp", "--out", w.dir / "lsp.json"))
    else:
        result("language-server", "NOT RUN", "its build needs the Zig version of tools/ci/windows-toolchain-manifest.json on PATH or in BAG_PINNED_ZIG")
    with concurrent.futures.ThreadPoolExecutor(max(1, min(4, w.jobs // 2))) as pool:
        for f in [pool.submit(w.step, *j) for j in jobs] + [pool.submit(library, w, made)]:
            f.result()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--work", required=True)
    ap.add_argument("--cc", default="zig cc -mcpu=baseline" if WIN else "cc")
    ap.add_argument("--quick", action="store_true", help="only the build and the comparison with the released compilers")
    ap.add_argument("--window", action="store_true", help="also the window tests, which open windows on this desktop")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    a = ap.parse_args()
    w = Work(a)
    if w.dir == REPO or REPO in w.dir.parents:
        ap.error("--work must be outside the source folder")
    w.logs.mkdir(parents=True, exist_ok=True)
    man = json.loads((REPO / "PUBLIC-EXPORT.json").read_text(encoding="utf-8"))
    print(f"Bag-Lang {man['version']}, source revision {man['source_revision']}, {HOST}", flush=True)
    check_files(man)
    made = bootstrap(w, man) if build_cpp(w) else None
    if made and not a.quick:
        tests(w, made, a.window)
    elif not a.quick:
        result("tests", "NOT RUN", "the build failed")
    for d in man["tests_left_out"]:
        result(d, "NOT RUN", "these cases are not part of the public source")
    count = {v: sum(1 for _, x in RESULTS if x == v) for v in ("PASS", "FAIL", "NOT RUN")}
    print(f"result: {'FAIL' if count['FAIL'] else 'PASS'} ({count['PASS']} passed, {count['FAIL']} failed, {count['NOT RUN']} not run{'; --quick: the tests were not run' if a.quick else ''})")
    return 1 if count["FAIL"] else 0


if __name__ == "__main__":
    sys.exit(main())
