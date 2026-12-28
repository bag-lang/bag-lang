#!/usr/bin/env python3
"""Generate complete source-bound Public API Reference (docs/stdlib/README.md) and api-inventory.json."""
import json
import pathlib

REPO = pathlib.Path(__file__).resolve().parents[2]
man = json.loads((REPO / "lib/std/MANIFEST.json").read_text(encoding="utf-8"))
inv = []
md = [
    "# Bag-Lang First-Party Standard Library (`std::*`) — Public API Reference",
    "",
    "- **Version:** `0.1.0-a7`",
    "- **Import:** `use std::<module>;` (packaged `bagc` searches `lib/` automatically; in a checkout pass `--module-path lib`)",
    "- **Stability:** All A7 packages are **Preview** or **Experimental** (owner acceptance required for Stable).",
    "- **Capabilities:** Layer 0 and Layer 1 packages require **zero** `--allow` flags. Only `std::fs` (`--allow files`) and `std::time` (`--allow clock`) wrap existing `lib/sys/*` host services.",
    "",
    "## Ownership, Error & Syntax Notes",
    "- **Caller-backed storage:** Builders and collections separate value-struct state (`BufState`, `VecState`, `RingState`, `MapI64State`, `WriterState`) from caller-owned `[N]T` or `own []T` storage passed as `[]mut T`.",
    "- **Owned returners:** `bytes::alloc_copy`, `collections::vec_i64_grow`, `io::read_all_stdin`, and `fs::read_file_alloc` return `own []T ! Err`; callers own and `drop` the returned slice.",
    "- **Failure atomicity:** Buffer/format/writer ops check capacity before mutating; owned growth helpers leave the caller's original owner untouched on `Alloc.EXHAUSTED`.",
    "- **Bag-Lang syntax reminder:** Use `let x: T = f() else e { ... }` (plain reassignment `x = f() else e` is rejected by the B8-CORE parser).",
    "",
]

for pkg in man["packages"]:
    p = REPO / pkg["file"]
    decls = []
    for line in p.read_text(encoding="utf-8").splitlines():
        s = line.strip()
        if s.startswith(("pub fn ", "pub struct ", "pub enum ", "pub error ")):
            decls.append(s.rstrip("{").strip())
    inv.append({
        "module": pkg["module"],
        "file": pkg["file"],
        "layer": pkg["layer"],
        "stability": pkg["stability"],
        "capabilities": pkg["capabilities"],
        "depends": pkg["depends"],
        "pub_count": len(decls),
        "declarations": decls,
    })
    caps = ", ".join(pkg["capabilities"]) if pkg["capabilities"] else "none (pure)"
    deps = ", ".join(pkg["depends"]) if pkg["depends"] else "none"
    md.append(f"## `{pkg['module']}` (`{pkg['file']}` — {pkg['stability'].title()}, Layer {pkg['layer']})")
    md.append(f"- **Capabilities:** {caps} | **Depends:** {deps}")
    md.append("")
    md.append("```bag")
    md.extend(decls)
    md.append("```")
    md.append("")

(REPO / "docs/stdlib/README.md").write_text("\n".join(md), encoding="utf-8")
ev_p = REPO / "docs/qualification/v010/a7/evidence/api-inventory.json"
ev_p.parent.mkdir(parents=True, exist_ok=True)
ev_p.write_text(json.dumps({
    "version": "0.1.0-a7",
    "total_packages": len(inv),
    "total_pub_declarations": sum(x["pub_count"] for x in inv),
    "packages": inv,
}, indent=2), encoding="utf-8")
print(f"Generated docs/stdlib/README.md and api-inventory.json: {len(inv)} packages, {sum(x['pub_count'] for x in inv)} public declarations")
