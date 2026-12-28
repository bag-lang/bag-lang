#!/usr/bin/env python3
"""B8-05: the three-generation bootstrap of the self-hosted compiler.

  bagc0 (C++)  builds  bagc1  from selfhost/ (the `emit` driver, assembled)
  bagc1        emits   c1.c   for the same source; CC builds bagc2 from it
  bagc2        emits   c2.c;  CC builds bagc3
  bagc3        emits   c3.c

Required, else exit 1:
  * every generation exits normally (`return 0`) on its own source;
  * c1.c == c2.c == c3.c, and all equal `bagc0 emit-c` on the same source;
  * bagc1, bagc2 and bagc3 each reproduce `bagc0 emit-c` on every corpus
    input (tools/selfhost/diff_selfhost.py; listed heap-limited inputs are
    reported, never counted as passes).

Reported: SHA-256 of the source, of each C file and of each executable.
bagc2 and bagc3 are compiled from identical C by the same command in the same
directory, so equal executables are also expected from a deterministic C
compiler. No step reuses a previous generation's output: each C file is
written by the executable of the generation before it.

With --sanitize, c1.c is also built with ASan and UBSan (GCC/Clang flags),
and that executable must emit c1.c again for its own source and pass the
corpus differential, with any sanitizer report forced to a distinct exit
status (99) so it cannot pass as a diagnostic.

Usage: bootstrap.py BAGC0 WORK [--cc CC] [--cflags FLAGS] [--report FILE] [--skip-corpus] [--sanitize]
"""
import argparse, datetime, hashlib, os, pathlib, platform, shlex, shutil, subprocess, sys

REPO = pathlib.Path(__file__).resolve().parents[2]
EXE = ".exe" if os.name == "nt" else ""


def sha(p):
    return hashlib.sha256(pathlib.Path(p).read_bytes()).hexdigest()


def run(cmd, **kw):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kw)


def git_head():
    r = run(["git", "-C", str(REPO), "rev-parse", "HEAD"])
    dirty = run(["git", "-C", str(REPO), "status", "--porcelain", "--untracked-files=no"]).stdout.strip()
    return r.stdout.decode().strip() + (" (with uncommitted changes)" if dirty else "")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("bagc0")
    ap.add_argument("work")
    ap.add_argument("--cc", default=os.environ.get("CC", "cc"))
    ap.add_argument("--cflags", default="-O2")
    ap.add_argument("--report", help="write a Markdown evidence summary here")
    ap.add_argument("--skip-corpus", action="store_true", help="only the fixed-point checks (not a full run)")
    ap.add_argument("--sanitize", action="store_true", help="also check an ASan+UBSan build of generation 2")
    a = ap.parse_args()
    bagc0 = str(pathlib.Path(a.bagc0).resolve())
    work = pathlib.Path(a.work).resolve()
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    log = []
    ok = True

    def note(line):
        print(line, flush=True)
        log.append(line)

    def fail(line):
        nonlocal ok
        ok = False
        note("FAIL " + line)

    # The assembly of build_selfhost.sh (src/*.bag in name order, then the driver), done here so that no
    # shell is needed on Windows.
    src = work / "selfhost-emit.bag"
    parts = sorted((REPO / "selfhost/src").glob("*.bag")) + [REPO / "selfhost/drivers/emit.bag"]
    src.write_bytes(b"".join(p.read_bytes() for p in parts))
    note(f"source: selfhost-emit.bag, {src.stat().st_size} bytes, sha256 {sha(src)}")

    # bagc0's own C for the source, under the name every generation prints ("stdin").
    ref_dir = work / "ref"
    ref_dir.mkdir()
    shutil.copyfile(src, ref_dir / "stdin")
    r = run([bagc0, "emit-c", "stdin"], cwd=ref_dir)
    if r.returncode != 0:
        fail(f"bagc0 emit-c on the source: exit {r.returncode}")
        return 1
    (work / "c0.c").write_bytes(r.stdout)
    note(f"bagc0 emit-c: c0.c sha256 {sha(work / 'c0.c')}")

    gens = {}
    exe1 = work / ("bagc1" + EXE)
    r = run([bagc0, "build", str(src), "-o", str(exe1), "--cc", a.cc, "--cflags", a.cflags])
    if r.returncode != 0:
        fail("bagc0 build of bagc1: " + r.stderr.decode(errors="replace")[-400:])
        return 1
    gens[1] = exe1
    note(f"bagc1: built by bagc0 build (--cc {a.cc} --cflags {a.cflags!r}), sha256 {sha(exe1)}")

    cc_dir = work / "cc"  # bagc2 and bagc3 are compiled here, from the same file name
    cc_dir.mkdir()
    cfiles = {}
    for g in (1, 2, 3):
        r = run([str(gens[g])], input=src.read_bytes())
        c = work / f"c{g}.c"
        c.write_bytes(r.stdout)
        cfiles[g] = c
        outcome = r.stderr.decode(errors="replace").strip().splitlines()
        outcome = outcome[-1] if outcome else ""
        if r.returncode != 0 or outcome != "return 0":
            fail(f"bagc{g} on its own source: exit {r.returncode}, outcome {outcome!r}")
            return 1
        note(f"bagc{g} emits c{g}.c: {len(r.stdout)} bytes, sha256 {sha(c)}")
        if g == 3:
            break
        shutil.copyfile(c, cc_dir / "compiler.c")
        out = cc_dir / ("compiler" + EXE)
        cmd = shlex.split(a.cc) + ["-std=c11"] + shlex.split(a.cflags) + ["compiler.c", "-o", "compiler" + EXE]
        r = run(cmd, cwd=cc_dir)
        if r.returncode != 0:
            fail(f"{' '.join(cmd)}: " + r.stderr.decode(errors="replace")[-400:])
            return 1
        nxt = work / (f"bagc{g + 1}" + EXE)
        shutil.copyfile(out, nxt)
        os.chmod(nxt, 0o755)
        gens[g + 1] = nxt
        note(f"bagc{g + 1}: `{' '.join(cmd)}` on c{g}.c, sha256 {sha(nxt)}")

    c0 = (work / "c0.c").read_bytes()
    for g in (1, 2, 3):
        if cfiles[g].read_bytes() != c0:
            fail(f"c{g}.c differs from bagc0 emit-c")
    if ok:
        note("fixed point: c1.c == c2.c == c3.c == bagc0 emit-c (byte-identical)")
    same_exe = sha(gens[2]) == sha(gens[3])
    note(f"bagc2 and bagc3 executables {'identical' if same_exe else 'DIFFER'} (same C, same command and directory)")

    corpus = {}
    if a.skip_corpus:
        note("corpus differential per generation: NOT RUN (--skip-corpus)")
    else:
        for g in (1, 2, 3):
            r = run([sys.executable, str(REPO / "tools/selfhost/diff_selfhost.py"), "emit-c", bagc0, str(gens[g])])
            summary = r.stdout.decode(errors="replace").strip().splitlines()
            corpus[g] = summary[-1] if summary else "(no output)"
            if r.returncode != 0:
                fail(f"bagc{g} corpus differential: {corpus[g]}")
                for line in summary[:20]:
                    note("    " + line)
            else:
                note(f"bagc{g} corpus differential: PASS: {corpus[g]}")

    if a.sanitize:
        san_dir = work / "sanitize"
        san_dir.mkdir()
        shutil.copyfile(cfiles[1], san_dir / "compiler.c")
        cmd = shlex.split(a.cc) + ["-std=c11", "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
               "-fno-omit-frame-pointer", "compiler.c", "-o", "compiler" + EXE]
        r = run(cmd, cwd=san_dir)
        if r.returncode != 0:
            fail(f"{' '.join(cmd)}: " + r.stderr.decode(errors="replace")[-400:])
        else:
            env = dict(os.environ, ASAN_OPTIONS="exitcode=99:detect_leaks=1",
                       UBSAN_OPTIONS="halt_on_error=1:exitcode=99:print_stacktrace=1")
            exe = str(san_dir / ("compiler" + EXE))
            r = run([exe], input=src.read_bytes(), env=env)
            if r.returncode != 0 or r.stdout != cfiles[1].read_bytes():
                fail(f"sanitized generation on its own source: exit {r.returncode}, "
                     f"{'same' if r.stdout == cfiles[1].read_bytes() else 'different'} C; "
                     + r.stderr.decode(errors='replace')[-400:])
            else:
                note(f"sanitized generation (`{' '.join(cmd)}`): emits c1.c again for its own source, no report")
            if not a.skip_corpus:
                r = run([sys.executable, str(REPO / "tools/selfhost/diff_selfhost.py"), "emit-c", bagc0, exe], env=env)
                summary = r.stdout.decode(errors="replace").strip().splitlines()
                last = summary[-1] if summary else "(no output)"
                if r.returncode != 0:
                    fail(f"sanitized generation corpus differential: {last}")
                else:
                    note(f"sanitized generation corpus differential: PASS: {last}")

    cc_version = run(shlex.split(a.cc) + ["--version"]).stdout.decode(errors="replace").splitlines()
    note(f"result: {'PASS' if ok else 'FAIL'}")
    if a.report:
        lines = [
            f"# B8-05 bootstrap evidence: {platform.system()} {platform.machine()}",
            "",
            f"Generated by `tools/selfhost/bootstrap.py` on {datetime.datetime.now(datetime.timezone.utc):%Y-%m-%d %H:%M} UTC.",
            "",
            "| Item | Value |",
            "|---|---|",
            f"| Commit | `{git_head()}` |",
            f"| Host | {platform.platform()} |",
            f"| Python | {platform.python_version()} |",
            f"| C compiler | `{a.cc}`: {cc_version[0] if cc_version else 'unknown'} |",
            f"| C flags | `-std=c11 {a.cflags}` |",
            f"| bagc0 | `{a.bagc0}`, sha256 `{sha(bagc0)}` |",
            f"| Result | **{'PASS' if ok else 'FAIL'}** |",
            "",
            "## Log",
            "",
            "```",
            *log,
            "```",
            "",
        ]
        pathlib.Path(a.report).write_text("\n".join(lines))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
