#!/usr/bin/env python3
"""B8-03: differential test of a self-hosted compiler driver against bagc.

For every source file in the repository's corpora, runs `bagc MODE FILE` and
the self-hosted driver with the file on standard input, and requires identical
standard output and exit status (0 for success, 1 for a diagnostic). For the
emit-c mode, bagc is run on a copy named `stdin` so that the generated header
comment names the same source as the self-hosted compiler's.

Inputs listed for MODE in heap_limited.txt must instead make the driver fail
with Alloc exhaustion (empty stdout, `return 2` on stderr); they are reported
as HEAP-LIMITED, never as agreeing.

Usage: diff_selfhost.py MODE BAGC DRIVER_EXE [--list FILE] [--jobs N] [--show N]
Exit 0 iff every input agrees or is a listed heap-limited failure.
"""
import argparse, concurrent.futures, os, pathlib, shutil, subprocess, sys, tempfile

REPO = pathlib.Path(__file__).resolve().parents[2]
CORPORA = ["conformance", "examples", "workloads/packet-v0/baglang", "research", "selfhost", "tools/research"]
SUFFIXES = {".case", ".in", ".bag", ".bagsrc"}
# Module programs: the drivers read one text on standard input, and bagc elaborates what they do not.
# Their flat text is ordinary input, and tools/modules/conformance.py compares the elaborators.
MODULE_PROGRAMS = ("conformance/modules/", "conformance/io/framed/peer.bag", "examples/dev/18-modules.bag",
                   # CI-R2 WP-B2 (P4-2): module programs and modules that entered the corpus after the list above
                   # was written. Each is an exact path, never a directory, so a later non-module file beside them
                   # is still compared. Dispositions and evidence: docs/qualification/v010/ci-r2/CI-R2-B8-CORPUS-AUDIT.md.
                   # tools/selfhost/test_module_corpus.py requires this set to equal the corpus inputs with module
                   # syntax, both ways. Their behaviour is qualified by tools/a9/run_spec_examples.py (examples/spec),
                   # tools/stdlib/qualify_a7.py (examples/stdlib), tools/a10/phase2/apps_matrix.py (bagsum) and
                   # tools/modules/conformance.py (elaboration).
                   "examples/spec/10_modules_main.bag",        # A9.4 536aeb3: `use mod_helper as mh;`
                   "examples/spec/11_stdlib_bytes_num.bag",    # A9.4 536aeb3: `use std::...` (needs lib/ search root)
                   "examples/spec/14_module_private_reject.bag",  # A9.4 536aeb3: M005 negative example
                   "examples/spec/mod_helper.bag",             # A9.4 536aeb3: a module (`pub fn`), not a program
                   "examples/stdlib/01_text_json.bag",         # A7.8 108d302: `use std::...`
                   "examples/stdlib/02_collections_algo.bag",  # A7.8 108d302: `use std::...`
                   "examples/sys/bagsum.bag")                  # A7.7 fca09ec: migrated to `use std::...`


def excluded(rel, programs=None):
    """A directory entry (ending in '/') excludes what is under it; a file entry excludes exactly that file
    (CI-R2 review A-07: a prefix match would also hide e.g. `bagsum.bag.case`)."""
    programs = MODULE_PROGRAMS if programs is None else programs
    return any(rel.startswith(e) if e.endswith("/") else rel == e for e in programs)


def corpus():
    files = []
    for root in CORPORA:
        base = REPO / root
        if not base.exists():
            continue
        for p in base.rglob("*"):
            if p.is_file() and p.suffix in SUFFIXES and not excluded(p.relative_to(REPO).as_posix()):
                files.append(p)
    return sorted(files)


def run(cmd, stdin_bytes=None, cwd=None, timeout=120):
    try:
        r = subprocess.run(cmd, input=stdin_bytes, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           cwd=cwd, timeout=timeout)
        return r.returncode, r.stdout, r.stderr
    except subprocess.TimeoutExpired:
        return "timeout", b"", b""


def heap_limited(mode):
    out = set()
    for line in (REPO / "tools/selfhost/heap_limited.txt").read_text().splitlines():
        line = line.split("#", 1)[0].split()
        if len(line) == 2 and line[0] == mode:
            out.add((REPO / line[1]).resolve())
    return out


def one(mode, bagc, exe, path, tmp):
    data = path.read_bytes()
    if mode == "emit-c":
        d = tempfile.mkdtemp(dir=tmp)
        shutil.copyfile(path, os.path.join(d, "stdin"))
        want = run([bagc, mode, "stdin"], cwd=d)
        shutil.rmtree(d, ignore_errors=True)
    else:
        want = run([bagc, mode, str(path)])
    got = run([exe], stdin_bytes=data)
    return path, want, got


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mode")
    ap.add_argument("bagc")
    ap.add_argument("exe")
    ap.add_argument("--list", help="file of input paths, one per line (default: the repository corpora)")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    ap.add_argument("--show", type=int, default=10)
    a = ap.parse_args()
    files = [pathlib.Path(l.strip()) for l in open(a.list)] if a.list else corpus()
    limited = heap_limited(a.mode)
    bad = []
    capped = []
    with tempfile.TemporaryDirectory() as tmp, concurrent.futures.ThreadPoolExecutor(a.jobs) as pool:
        for path, want, got in pool.map(lambda p: one(a.mode, a.bagc, a.exe, p, tmp), files):
            if path.resolve() in limited:
                if got[1] == b"" and got[2].strip().endswith(b"return 2"):
                    capped.append(path)
                    continue
                bad.append((path, want, got))
            elif want[:2] != got[:2]:
                bad.append((path, want, got))
    for path in capped:
        print(f"HEAP-LIMITED {path.relative_to(REPO) if path.is_absolute() else path}: driver ran out of heap, as listed")
    for path, want, got in bad[: a.show]:
        print(f"DIFF {path.relative_to(REPO) if path.is_absolute() else path}: bagc rc={want[0]} driver rc={got[0]}")
        w = want[1].decode("latin-1").splitlines()
        g = got[1].decode("latin-1").splitlines()
        for k in range(max(len(w), len(g))):
            lw = w[k] if k < len(w) else "<none>"
            lg = g[k] if k < len(g) else "<none>"
            if lw != lg:
                print(f"  line {k + 1}:\n    bagc:   {lw[:300]}\n    driver: {lg[:300]}")
                break
    extra = f", {len(capped)} heap-limited (listed)" if capped else ""
    print(f"selfhost {a.mode} vs bagc {a.mode}: {len(files)} inputs, {len(bad)} differ{extra}")
    return 0 if not bad else 1


if __name__ == "__main__":
    sys.exit(main())
