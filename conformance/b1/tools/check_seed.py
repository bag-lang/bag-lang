#!/usr/bin/env python3
"""Structural check of the B1 conformance seed (B0-04).

This does NOT run any Baglang program: no lexer, parser, checker or evaluator
exists. It checks that the seed is well-formed and consistent with the draft
spec, so that a future implementation can be judged against it:

- every case has the 4-line header (case id, expect, spec, ---);
- ids are b1-NNN, unique, sequential and match the file name;
- `expect` is `return <i64>`, `trap <KIND>` or `reject <CODE>`;
- every cited section exists in docs/spec/B1-CORE.md;
- every reject code is defined in the spec's diagnostics table (§8);
- every diagnostic code (except the size limit L009) and every trap kind is
  exercised by at least one case;
- cases stay under 64 KiB (spec §1.4).

Usage: check_seed.py [CASES_DIR [SPEC]]   exit 0 iff every check passes.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
CASES = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "conformance/b1/cases"
SPEC = Path(sys.argv[2]) if len(sys.argv) > 2 else ROOT / "docs/spec/B1-CORE.md"

TRAPS = {"OVERFLOW", "DIV_ZERO", "STACK_LIMIT"}
I64_MIN, I64_MAX = -(2**63), 2**63 - 1
UNEXERCISED_OK = {"L009"}  # implementation size limit; not testable in a small seed

errors = []


def err(where, msg):
    errors.append(f"{where}: {msg}")


spec = SPEC.read_text(encoding="utf-8")
sections = set(re.findall(r"^- §(\d+(?:\.\d+)?)\b", spec, re.M)) | set(re.findall(r"^## §(\d+)\b", spec, re.M))
table = spec[spec.index("## §8") :]
codes = set(re.findall(r"^\| ([LPT]\d{3}) \|", table, re.M))
if not codes:
    err(SPEC, "no diagnostic codes found in §8 table")

files = sorted(CASES.glob("*.case"))
if not files:
    err(CASES, "no .case files")

seen_ids, used_codes, used_traps = set(), set(), set()
counts = {"return": 0, "trap": 0, "reject": 0}
for idx, f in enumerate(files, 1):
    data = f.read_bytes()
    if len(data) >= 64 * 1024:
        err(f.name, "case is 64 KiB or larger")
    lines = re.split(rb"\r?\n", data, maxsplit=4)
    if len(lines) < 5:
        err(f.name, "missing header")
        continue
    try:
        h = [line.decode("utf-8") for line in lines[:4]]
    except UnicodeDecodeError:
        err(f.name, "header is not UTF-8")
        continue
    m = re.fullmatch(r"// case: (b1-(\d{3}))", h[0])
    if not m:
        err(f.name, f"bad case line: {h[0]!r}")
        continue
    cid, num = m.group(1), int(m.group(2))
    if num != idx or not f.name.startswith(f"{num:03d}-"):
        err(f.name, f"id {cid} is not sequential or does not match the file name")
    if cid in seen_ids:
        err(f.name, f"duplicate id {cid}")
    seen_ids.add(cid)

    e = re.fullmatch(r"// expect: (return (-?\d+)|trap ([A-Z_]+)|reject ([LPT]\d{3}))", h[1])
    if not e:
        err(f.name, f"bad expect line: {h[1]!r}")
    elif e.group(2) is not None:
        counts["return"] += 1
        if not I64_MIN <= int(e.group(2)) <= I64_MAX:
            err(f.name, "return value outside i64")
    elif e.group(3) is not None:
        counts["trap"] += 1
        if e.group(3) not in TRAPS:
            err(f.name, f"unknown trap kind {e.group(3)}")
        used_traps.add(e.group(3))
    else:
        counts["reject"] += 1
        if e.group(4) not in codes:
            err(f.name, f"code {e.group(4)} is not in the spec's §8 table")
        used_codes.add(e.group(4))

    s = re.fullmatch(r"// spec:((?: §\d+(?:\.\d+)?)+)", h[2])
    if not s:
        err(f.name, f"bad spec line: {h[2]!r}")
    else:
        for ref in s.group(1).split():
            if ref[1:] not in sections:
                err(f.name, f"cites {ref}, which the spec does not define")
    if h[3] != "// ---":
        err(f.name, "fourth header line must be '// ---'")

for code in sorted(codes - used_codes - UNEXERCISED_OK):
    err("seed", f"diagnostic {code} is defined but never exercised")
for kind in sorted(TRAPS - used_traps):
    err("seed", f"trap {kind} is never exercised")

for line in errors:
    print("FAIL", line)
print(f"b1 seed: {len(files)} cases ({counts['return']} return, {counts['trap']} trap, {counts['reject']} reject); "
      f"{len(used_codes)}/{len(codes)} codes exercised; {len(errors)} problems")
sys.exit(1 if errors or not files else 0)
