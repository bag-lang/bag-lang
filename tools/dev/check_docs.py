#!/usr/bin/env python3
"""C-03: every claim in docs/dev that can run, runs, on the frozen compiler.

    check_docs.py --native COMPILER --work DIR [--c BAGC --cc CC] [--eval BAGEVAL] [--report FILE]

- Every ```bag block in docs/dev/*.md must carry a mode: `run` (a whole program, default
  outcome `return 0`), `body` (statements wrapped in main), `items` (top-level items with an
  empty main), each optionally with reject=CODE [at=L:C]. A block without one fails this check.
  Options: outcome="...", stdout="..." (escapes as in Bag-Lang), allow=..., profile=...
  CI-R2: file=NAME.bag writes the block under that name, so a later block can `use` it; mode `module`
  (a module, no main) is only written, and is checked through the block that imports it.
- Every example in examples/dev/EXPECTED.tsv builds, runs, and gives its exact stdout, exit
  status and outcome line, on the native compiler, and on the C back end and bageval if given.
- Every diagnostic code the compiler can emit has a section in DIAGNOSTICS.md and a line in
  diagnostics.tsv, and each code in those is real; codes with no block get a generated case.
- Every example FEATURES.md cites exists. FEATURES.md's and EXAMPLES.md's example names agree
  with EXPECTED.tsv.
- Every number in RESOURCES-ERRORS.md's limits table is checked at and beyond the limit.
- Pages describe modules as experimental and proposed; they do not claim stable or accepted module semantics.

Exit status: 0 all good; 1 otherwise.
"""
import argparse
import os
import pathlib
import re
import shlex
import shutil
import subprocess
import sys

REPO = pathlib.Path(__file__).resolve().parents[2]
DOCS = REPO / "docs/dev"
EX = REPO / "examples/dev"
WIN = os.name == "nt"
EXE = ".exe" if WIN else ""
TARGET = "x86_64-windows" if WIN else "x86_64-linux"
ROWS = []


def row(group, name, ok, detail=""):
    ROWS.append((group, name, "PASS" if ok else "FAIL", detail))
    if not ok or group not in ("block", "reject"):
        print(f"{'ok ' if ok else 'BAD'} {group:9} {name:48} {'PASS' if ok else 'FAIL'} {detail}"[:260].replace("\n", " "), flush=True)


def unescape(s):
    return s.replace("\\n", "\n").replace("\\t", "\t").encode()


class Tool:
    def __init__(self, a, work):
        self.native = str(pathlib.Path(a.native).resolve())
        self.bagc, self.cc, self.bageval = a.bagc, a.cc, a.bageval
        self.work = work

    def build(self, src, out, flags=(), impl="native"):
        # lib/ is on the search list, as the package's bagc has it (COMPOSITION).
        argv = [sys.executable, str(REPO / "tools/b9/bagc_native.py"), "build", str(src), "-o", str(out), "--target", TARGET,
                "--module-path", str(REPO / "lib")] + list(flags)
        # The native compiler is also the module elaborator for both backends.
        # In particular, the C backend consumes the same flat text as native.
        argv += ["--compiler", self.native]
        if impl != "native":
            argv += ["--backend", "c", "--bagc", self.bagc, "--cc", self.cc]
        r = subprocess.run(argv, capture_output=True, text=True, timeout=600)
        m = re.search(r"^([LPTMF]\d{3}) (\d+):(\d+)(?: \S+)?$", r.stdout, re.M)
        return r.returncode, (m.group(1), f"{m.group(2)}:{m.group(3)}") if m else None, r.stdout + r.stderr


def run_exe(argv, stdin=b"", cwd=None, env=None):
    r = subprocess.run(argv, input=stdin, capture_output=True, timeout=300, cwd=cwd, env=env)
    return r.returncode, r.stdout, r.stderr


def outcome_of(out, err):
    """An I/O program's outcome is the last line of stderr; a program with no I/O prints it on stdout."""
    lines = err.decode(errors="replace").strip().splitlines()
    if lines and re.match(r"(return|trap) ", lines[-1]):
        return lines[-1]
    lines = out.decode(errors="replace").strip().splitlines()
    return lines[-1] if lines else ""


FENCE = re.compile(r"^```(\S*)[ \t]*(.*?)\n(.*?)^```[ \t]*$", re.S | re.M)


def blocks(path):
    text = path.read_text(encoding="utf-8")
    for m in FENCE.finditer(text):
        line = text.count("\n", 0, m.start()) + 1
        yield m.group(1), m.group(2), m.group(3), line


def wrapped(mode, body):
    if mode == "body":
        inner = "".join("    " + l + "\n" for l in body.splitlines())
        return "fn main() -> i64 {\n" + inner + "    return 0;\n}\n"
    if mode == "items":
        return body + "\nfn main() -> i64 {\n    return 0;\n}\n"
    return body


def check_blocks(tool):
    n = 0
    codes_shown = {}
    for page in sorted(DOCS.glob("*.md")):
        for lang, info, body, line in blocks(page):
            if lang != "bag":
                if lang not in ("text", "bash", "powershell", ""):
                    row("block", f"{page.name}:{line}", False, f"fence language {lang!r}")
                continue
            n += 1
            try:
                words = shlex.split(info)
            except ValueError as exc:
                row("block", f"{page.name}:{line}", False, f"bad info string: {exc}")
                continue
            opt = dict(w.split("=", 1) for w in words if "=" in w)
            modes = [w for w in words if "=" not in w]
            if len(modes) == 0 and "reject" in opt:
                modes = ["run"]
            if len(modes) != 1 or modes[0] not in ("run", "body", "items", "module"):
                row("block", f"{page.name}:{line}", False, f"needs a mode: {info!r}")
                continue
            name = f"{page.stem}-{line}"
            src = tool.work / f"{name}.bag"
            if "file" in opt:
                if not re.fullmatch(r"[a-z0-9_]+\.bag", opt["file"]):
                    row("block", f"{page.name}:{line}", False, f"bad file name {opt['file']!r}")
                    continue
                src = tool.work / opt["file"]
            elif modes[0] == "module":
                row("block", f"{page.name}:{line}", False, "a module block needs file=NAME.bag")
                continue
            src.write_bytes(wrapped(modes[0], body).encode())
            if modes[0] == "module":
                continue
            out = tool.work / f"{name}{EXE}"
            flags = []
            if "allow" in opt:
                flags += ["--allow", opt["allow"]]
            if "profile" in opt:
                flags += ["--profile", opt["profile"]]
            rc, diag, text = tool.build(src, out, flags)
            where = f"{page.name}:{line}"
            if "reject" in opt:
                want = opt["reject"]
                good = rc == 1 and diag is not None and diag[0] == want and ("at" not in opt or diag[1] == opt["at"])
                row("reject", where, good, f"wanted {want} {opt.get('at', '')}, got {diag}, exit {rc}")
                codes_shown[want] = where
                continue
            if rc != 0:
                row("block", where, False, f"does not compile: {text[-200:]}")
                continue
            code, o, e = run_exe([str(out)], unescape(opt.get("stdin", "")), cwd=tool.work)
            want_out = opt.get("outcome", "return 0")
            good = outcome_of(o, e) == want_out
            if "stdout" in opt:
                good = good and o == unescape(opt["stdout"])
            row("block", where, good, f"outcome {outcome_of(o, e)!r}, wanted {want_out!r}; stdout {o[:60]!r}")
    row("block", "blocks in docs/dev", n > 0, f"{n} blocks")
    return codes_shown


def compiler_codes():
    text = ""
    for p in list((REPO / "compiler/src").glob("*.cpp")):
        text += p.read_text(encoding="utf-8", errors="replace")
    return set(re.findall(r'"([LPTMF]\d{3})"', text))


def lsp_codes():
    text = ""
    for p in [REPO / "compiler/src/lsp.cpp", REPO / "selfhost/drivers/lsp.bag"]:
        if p.exists():
            text += p.read_text(encoding="utf-8", errors="replace")
    return set(re.findall(r'(BAGLSP\d{4})', text))


def check_code_coverage(tool, shown):
    real = compiler_codes()
    all_codes = real | lsp_codes()
    tsv = {l.split("\t")[0] for l in (DOCS / "diagnostics.tsv").read_text(encoding="utf-8").splitlines() if l}
    page = (DOCS / "DIAGNOSTICS.md").read_text(encoding="utf-8")
    sections = set(re.findall(r"^### ((?:[LPTMF]\d{3})|(?:BAGLSP\d{4}))$", page, re.M))
    row("codes", "diagnostics.tsv covers the compiler and LSP codes", tsv == all_codes, f"{len(all_codes)} codes; missing {sorted(all_codes - tsv)}; extra {sorted(tsv - all_codes)}")
    row("codes", "DIAGNOSTICS.md covers the compiler and LSP codes", sections == all_codes, f"missing {sorted(all_codes - sections)}; extra {sorted(sections - all_codes)}")
    # R3-F03: verify B5-C-ABI.md §11 F-series diagnostic table agrees with diagnostics.tsv and compilers.
    b5_spec = REPO / "docs/spec/B5-C-ABI.md"
    if b5_spec.exists():
        b5_text = b5_spec.read_text(encoding="utf-8")
        b5_table = dict(re.findall(r"^\|\s*`(F\d{3})`\s*\|\s*(.+?)\s*\|$", b5_text, re.M))
        f_codes = {c for c in real if c.startswith("F")}
        row("codes", "B5-C-ABI.md §11 covers all F-series codes", set(b5_table) == f_codes,
            f"spec={sorted(b5_table)} real={sorted(f_codes)}")
        # Check semantic correspondence for each F001..F009 against diagnostics.tsv keywords.
        expected_kw = {
            "F001": "abi", "F002": "reserved", "F003": "duplicate", "F004": "type",
            "F005": "error", "F006": "12", "F007": "--allow foreign", "F008": "--ffi-allow", "F009": "library",
        }
        tsv_map = {l.split("\t")[0]: (l.split("\t")[1] + " " + l.split("\t")[2]).lower()
                   for l in (DOCS / "diagnostics.tsv").read_text(encoding="utf-8").splitlines() if l}
        bad_b5 = [c for c, kw in expected_kw.items()
                  if kw not in b5_table.get(c, "").lower() or kw not in tsv_map.get(c, "")]
        row("codes", "B5-C-ABI.md §11 F-code meanings match diagnostics.tsv", not bad_b5, f"mismatched={bad_b5}")
    for f in (DOCS / "diagnostics.tsv").read_text(encoding="utf-8").splitlines():
        if len(f.split("\t")) != 3:
            row("codes", "diagnostics.tsv line", False, f)
    generated = dict(generated_cases())
    # These need files or CLI flags a page's single program cannot bring: conformance suites run them.
    multi_file = {"M007", "M008", "M009", "F008", "F009"}
    missing = sorted(real - set(shown) - set(generated) - multi_file)
    row("codes", "each code has a program that triggers it", not missing, f"missing {missing}")
    for code, src in generated.items():
        p = tool.work / f"gen-{code}.bag"
        p.write_bytes(src)
        rc, diag, text = tool.build(p, tool.work / f"gen-{code}{EXE}")
        row("reject", f"generated {code}", rc == 1 and diag is not None and diag[0] == code, f"got {diag}, exit {rc}")


def generated_cases():
    """Programs a page cannot show."""
    main = b"fn main() -> i64 {\n    return 0;\n}\n"
    yield "L002", b"fn main() -> i64 {\r    return 0;\n}\n"
    yield "L008", b'fn main() -> i64 {\n    write_stdout("' + b"x" * 65537 + b'");\n    return 0;\n}\n'
    yield "L009", main + b"// pad\n" * (1048576 // 7 + 1)
    yield "P004", b"fn main() -> i64 {\n    return " + b"(" * 300 + b"1" + b")" * 300 + b";\n}\n"


def limit_case(tool, name, src, want):
    p = tool.work / f"limit-{name}.bag"
    p.write_bytes(src)
    out = tool.work / f"limit-{name}{EXE}"
    rc, diag, text = tool.build(p, out)
    if want is None:
        good = rc == 0
        got = diag or text[-120:]
    else:
        good = diag is not None and diag[0] == want
        got = diag
    row("limit", name, good, f"wanted {want or 'accepted'}, got {got}")


def check_limits(tool):
    m = b"fn main() -> i64 {\n"
    e = b"    return 0;\n}\n"

    def arr(n):
        return m + b"    let a: [%d]u8 = [0; %d];\n    return a[0] as i64;\n}\n" % (n, n)

    def rec_prog(depth):
        return (b"fn r(n: i64) -> i64 {\n    if n == 0 { return 0; }\n    return 1 + r(n - 1);\n}\nfn main() -> i64 {\n    return r(%d) - %d;\n}\n" % (depth, depth))
    limit_case(tool, "array 65536 accepted", arr(65536), None)
    limit_case(tool, "array 65537 rejected", arr(65537), "T018")
    limit_case(tool, "local array of 524288 bytes accepted", m + b"    let a: [65536]u64 = [0; 65536];\n    return (a[0] as i64);\n}\n", None)
    limit_case(tool, "local array over 524288 bytes rejected", b"struct P { a: u64, b: u64 }\n" + m + b"    let a: [65536]P = [P { a: 0, b: 0 }; 65536];\n    return a[0].a as i64;\n}\n", "T018")
    limit_case(tool, "string 65536 accepted", m + b'    write_stdout("' + b"x" * 65536 + b'");\n' + e, None)
    limit_case(tool, "expression depth 256 accepted", m + b"    return " + b"(" * 255 + b"1" + b")" * 255 + b";\n}\n", None)
    limit_case(tool, "expression depth 257 rejected", m + b"    return " + b"(" * 256 + b"1" + b")" * 256 + b";\n}\n", "P004")
    limit_case(tool, "block nesting 128 accepted", m + b"{" * 127 + b"}" * 127 + b"\n" + e, None)
    limit_case(tool, "block nesting 129 rejected", m + b"{" * 128 + b"}" * 128 + b"\n" + e, "P004")
    params = b", ".join(b"a%d: i64" % i for i in range(127))
    limit_case(tool, "127 parameters accepted", b"fn f(" + params + b") -> i64 {\n    return 0;\n}\n" + m + e, None)
    limit_case(tool, "128 parameters rejected", b"fn f(" + params + b", z: i64) -> i64 {\n    return 0;\n}\n" + m + e, "P004")
    limit_case(tool, "1023 fields accepted", b"struct S { " + b", ".join(b"f%d: u8" % i for i in range(1023)) + b" }\n" + m + e, None)
    limit_case(tool, "1024 fields rejected", b"struct S { " + b", ".join(b"f%d: u8" % i for i in range(1024)) + b" }\n" + m + e, "P004")
    limit_case(tool, "struct over 65536 bytes rejected", b"struct A { " + b", ".join(b"f%d: u64" % i for i in range(1000)) + b" }\nstruct B { " + b", ".join(b"g%d: A" % i for i in range(9)) + b" }\n" + m + e, "T025")
    limit_case(tool, "source at 1048576 bytes accepted", (m + e).ljust(1048576 - 1, b" ") + b"\n", None)
    limit_case(tool, "source at 1048577 bytes rejected", (m + e).ljust(1048577 - 1, b" ") + b"\n", "L009")

    def depth(n, want):
        p = tool.work / f"depth-{n}.bag"
        p.write_bytes(rec_prog(n))
        out = tool.work / f"depth-{n}{EXE}"
        rc, diag, text = tool.build(p, out)
        code, o, er = run_exe([str(out)])
        row("limit", f"call depth: recursion {n}", outcome_of(o, er) == want, f"{outcome_of(o, er)}, wanted {want}")
    depth(998, "return 0")
    depth(999, "trap STACK_LIMIT")


def with_services(data, flags):
    f = shlex.split(flags)
    if "--allow" not in f:
        return data
    names = f[f.index("--allow") + 1].split(",")
    out = data
    for n in ["00-sys"] + [s for s in ("files", "clock", "console", "window") if s in names]:
        out += (REPO / "lib/sys" / f"{n}.bag").read_bytes()
    return out


def check_examples(tool):
    rows = []
    for l in (EX / "EXPECTED.tsv").read_text(encoding="utf-8").splitlines():
        if l and not l.startswith("#"):
            rows.append(l.split("\t"))
    impls = [("native", tool.native)]
    if tool.bagc:
        impls.append(("c", tool.bagc))
    for f in rows:
        id_, sources, flags, stdin, ex, outcome, stdout_name, cls = f
        data = b""
        for s in sources.split(";"):
            part = (REPO / "lib" / s[4:]) if s.startswith("LIB/") else (EX / s)
            b = part.read_bytes()
            data += b + (b"" if b.endswith(b"\n") else b"\n")
        inp = (EX / stdin).read_bytes() if stdin else b""
        want_out = (EX / "expected" / stdout_name).read_bytes() if stdout_name else None
        src = tool.work / f"ex-{id_}.bag"
        src.write_bytes(data)
        for impl, _ in impls:
            exe = tool.work / f"ex-{id_}-{impl}{EXE}"
            rc, diag, text = tool.build(src, exe, shlex.split(flags), impl)
            if rc != 0:
                row("example", f"{id_} {impl}", False, f"does not build: {text[-200:]}")
                continue
            d = tool.work / f"run-{id_}-{impl}"
            shutil.rmtree(d, ignore_errors=True)
            d.mkdir()
            code, o, e = run_exe([str(exe)], inp, cwd=d)
            problems = []
            if cls == "noio":
                if o.decode().strip() != outcome:
                    problems.append(f"stdout {o!r}, a program with no I/O prints its outcome there")
            elif want_out is not None and o != want_out and not (cls == "window" and o == b"no display: nothing to show\n"):
                problems.append(f"stdout {o[:100]!r}")
            if outcome_of(o, e) != outcome:
                problems.append(f"outcome {outcome_of(o, e)!r}")
            if code != int(ex):
                problems.append(f"exit {code}")
            row("example", f"{id_} {impl}", not problems, "; ".join(problems) or f"exit {code}, {outcome}")
        if tool.bageval and cls in ("plain", "files", "clock", "noio", "noio-output"):
            d = tool.work / f"run-{id_}-eval"
            shutil.rmtree(d, ignore_errors=True)
            d.mkdir()
            argv = [sys.executable, str(pathlib.Path(tool.bageval).resolve())]
            argv += shlex.split(flags) + ["--module-path", str(REPO / "lib")]
            # bageval, like the compiler, gets the library sources from its driver: here, this script.
            esrc = tool.work / f"ex-{id_}-eval.bag"
            esrc.write_bytes(with_services(data, flags))
            code, o, e = run_exe(argv + [str(esrc)], inp, cwd=d)
            problems = []
            if cls == "noio":
                if o.decode().strip() != outcome:
                    problems.append(f"stdout {o!r}")
            elif want_out is not None and o != want_out:
                problems.append(f"stdout {o[:100]!r}")
            if outcome_of(o, e) != outcome:
                problems.append(f"outcome {outcome_of(o, e)!r}")
            row("example", f"{id_} bageval", not problems, "; ".join(problems) or f"{outcome}")
    return rows


def check_pages(rows):
    ids = {r[0] for r in rows}
    bases = {re.sub(r"\.bag$", "", s) for r in rows for s in r[1].split(";")}
    feat = (DOCS / "FEATURES.md").read_text(encoding="utf-8")
    cited = set(re.findall(r"\b(\d\d-[a-z0-9-]+)\b", feat))
    unknown = sorted(c for c in cited if c not in ids and c not in bases and c not in ("32-bit", "64-bit") and not any(b.startswith(c) for b in bases))
    row("pages", "FEATURES.md cites real examples", not unknown, f"unknown {unknown}; {len(cited)} cited")
    supported = [l for l in feat.splitlines() if re.match(r"\| .* \| Supported \|", l) and "|" in l]
    no_ev = [l for l in supported if not re.search(r"\d\d-[a-z]|every example|byte-identical|static ELF|one error per run", l)]
    row("pages", "each Supported row names its evidence", not no_ev, f"{len(supported)} rows; without: {no_ev[:2]}")
    page = (DOCS / "EXAMPLES.md").read_text(encoding="utf-8")
    listed = set(re.findall(r"^\| `(\d\d-[a-z0-9-]+)` \|", page, re.M))
    want = {i for i in ids if not i.startswith("15-bounded")}
    row("pages", "EXAMPLES.md lists every example", listed == want, f"missing {sorted(want - listed)}; extra {sorted(listed - want)}")
    all_text = "\n".join(p.read_text(encoding="utf-8") for p in DOCS.glob("*.md"))
    bad = []
    for pat in (r"\bthere are no modules\b", r"\bno module system\b", r"\bmodules are (accepted|stable|final)\b"):
        if re.search(pat, all_text, re.I):
            bad.append(pat)
    row("pages", "pages say modules exist and are experimental", not bad and "**EXPERIMENTAL.** Modules are proposed" in all_text, str(bad))
    runtime = set(re.findall(r'"(bag runtime: [^"\\]+)', (REPO / "selfhost/native/62-nrt.bag").read_text(encoding="utf-8")))
    missing = sorted(m for m in runtime if m not in all_text)
    row("pages", "every runtime failure message is documented", bool(runtime) and not missing, f"{len(runtime)} messages; missing {missing}")
    links = re.findall(r"\]\(([A-Za-z0-9_-]+\.md)\)", all_text)
    # CI-R2: pages are read in the installed package, where docs/stdlib/README.md is docs/STDLIB.md
    # (tools/package/build_package.py); a link resolves against that layout.
    packaged = {"STDLIB.md": REPO / "docs/stdlib/README.md"}
    dead = sorted({l for l in links if not (DOCS / l).exists() and not (l in packaged and packaged[l].is_file())})
    row("pages", "links between pages resolve", not dead, str(dead))
    tracked = {p.name for p in EX.glob("*.bag")}
    used = {s for r in rows for s in r[1].split(";") if not s.startswith("LIB/")}
    row("pages", "EXPECTED.tsv covers every example source", tracked == used, f"unused {sorted(tracked - used)}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--native", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--c", dest="bagc")
    ap.add_argument("--cc", default="cc")
    ap.add_argument("--eval", dest="bageval")
    ap.add_argument("--report")
    a = ap.parse_args()
    work = pathlib.Path(a.work).resolve()
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    tool = Tool(a, work)
    shown = check_blocks(tool)
    check_code_coverage(tool, shown)
    rows = check_examples(tool)
    check_limits(tool)
    check_pages(rows)
    bad = [r for r in ROWS if r[2] != "PASS"]
    summary = f"result: {'PASS' if not bad else 'FAIL'} ({len(ROWS)} rows, {len(bad)} failed, target {TARGET})"
    print(summary)
    if a.report:
        lines = ["| group | check | result | detail |", "|---|---|---|---|"]
        lines += ["| " + " | ".join(str(x).replace("|", "/").replace("\n", " ") for x in r) + " |" for r in ROWS]
        pathlib.Path(a.report).write_text("\n".join(lines) + "\n\n" + summary + "\n", encoding="utf-8", newline="\n")
    return 0 if not bad else 1


if __name__ == "__main__":
    sys.exit(main())
