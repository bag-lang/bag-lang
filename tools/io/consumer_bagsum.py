#!/usr/bin/env python3
"""B-03 consumer check: examples/sys/bagsum.bag, a program unrelated to BagDoom, on the host services.

    consumer_bagsum.py --work DIR [--native COMPILER] [--c BAGC --cc CC] [--eval BAGEVAL]

Prepares files (empty, small, 3 MiB + 7 bytes, a directory, a missing name),
asks bagsum for each checksum and two copies, and compares its stdout with an
oracle computed here (zlib.adler32, file sizes, the copies' bytes). Every
implementation must match the oracle exactly, and the exit status is the
number of failed requests (2: the directory and the missing file).
"""
import argparse, os, pathlib, subprocess, sys, zlib

REPO = pathlib.Path(__file__).resolve().parents[2]
HOST_TARGET = "x86_64-windows" if os.name == "nt" else "x86_64-linux"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--work", required=True)
    ap.add_argument("--native")
    ap.add_argument("--c", dest="bagc")
    ap.add_argument("--cc", default="cc")
    ap.add_argument("--eval", dest="bageval")
    a = ap.parse_args()
    work = pathlib.Path(a.work).resolve()
    fx = work / "files"
    fx.mkdir(parents=True, exist_ok=True)
    files = {"empty.bin": b"", "small.txt": b"Bag-Lang host services\n",
             "large.bin": bytes((k * 31 + k // 7) % 256 for k in range(3 * 1048576 + 7))}
    for n, data in files.items():
        (fx / n).write_bytes(data)
    (fx / "adir").mkdir(exist_ok=True)
    reqs, want = [], []
    for n, data in files.items():
        reqs.append(f"sum {fx / n}")
        want.append(f"{zlib.adler32(data)} {len(data)} {fx / n}")
    reqs.append(f"sum {fx / 'adir'}")
    want.append(f"error 4 {fx / 'adir'}")
    reqs.append(f"sum {fx / 'missing.bin'}")
    want.append(f"error 1 {fx / 'missing.bin'}")
    impls = ([("native", ["--backend", "native", "--compiler", a.native])] if a.native else []) + \
            ([("c", ["--backend", "c", "--bagc", a.bagc, "--cc", a.cc])] if a.bagc else [])
    runs = []
    for name, opts in impls:
        exe = work / (f"bagsum-{name}" + (".exe" if os.name == "nt" else ""))
        b = subprocess.run([sys.executable, str(REPO / "tools/b9/bagc_native.py"), "build", str(REPO / "examples/sys/bagsum.bag"),
                            "-o", str(exe), "--target", HOST_TARGET, "--allow", "files,clock",
                            # CI-R2 (WP-C1; A10-P1 FAILURE-LOG H-04): bagsum imports lib/std since A7.7 (fca09ec).
                            # The build tree has no root of its own; an installed tool appends lib/ (MODULES 3.2).
                            "--module-path", str(REPO / "lib")] + opts, capture_output=True, text=True)
        if b.returncode != 0:
            print(f"FAIL {name}: build: {(b.stdout + b.stderr)[-300:]}")
            return 1
        runs.append((name, [str(exe)]))
    if a.bageval:
        sys.path.insert(0, str(REPO / "tools/b9"))
        import bagc_native
        full = work / "bagsum-eval.bag"
        # The evaluator reads one text: give it bagsum's module-elaborated flat text (docs/spec/MODULES.md, the
        # same route as consumer_bagdoom.py), then the lib/sys services, as before A7.7.
        flat = work / "bagsum-flat.bag"
        fl = subprocess.run([sys.executable, str(REPO / "tools/b9/bagc_native.py"), "flat", str(REPO / "examples/sys/bagsum.bag"),
                             "-o", str(flat), "--compiler", a.native or "", "--module-path", str(REPO / "lib")],
                            capture_output=True, text=True)
        if fl.returncode != 0 or not a.native:
            print(f"FAIL eval: flat text: {(fl.stdout + fl.stderr)[-300:] or 'needs --native'}")
            return 1
        full.write_bytes(bagc_native.with_library(flat.read_bytes(), ["files", "clock"]))
        runs.append(("eval", [sys.executable, a.bageval, "--allow", "files,clock", str(full)]))
    ok = True
    for name, argv in runs:
        copies = [fx / f"copy-{name}-small.txt", fx / f"copy-{name}-large.bin"]
        script = reqs + [f"copy {fx / 'small.txt'} {copies[0]}", f"copy {fx / 'large.bin'} {copies[1]}"]
        expect = want + [f"copied {len(files['small.txt'])} {copies[0]}", f"copied {len(files['large.bin'])} {copies[1]}"]
        p = subprocess.run(argv, input=("\n".join(script) + "\n").encode(), capture_output=True, timeout=3600)
        got = p.stdout.decode(errors="replace").splitlines()
        problems = []
        if got != expect:
            problems.append(f"stdout differs: {got[:3]} ...")
        if p.returncode != 1 or not p.stderr.decode(errors="replace").rstrip().endswith("return 2"):
            problems.append(f"exit {p.returncode}, stderr {p.stderr[-80:]!r}: expected `return 2`, exit 1")
        for c, src in zip(copies, ("small.txt", "large.bin")):
            if not c.exists() or c.read_bytes() != files[src]:
                problems.append(f"copy {c.name} differs")
        ok = ok and not problems
        print(f"{'PASS' if not problems else 'FAIL'} {name:6} bagsum: {len(script)} requests"
              + (f"; {'; '.join(problems)}" if problems else f", oracle matched ({p.stderr.decode().splitlines()[0]})"))
    print("result:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
