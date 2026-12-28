#!/usr/bin/env python3
"""A10 Phase II Slice C: build and freeze the native LSP images for one host.

    lsp_build.py --o0 COMPILER --o3 COMPILER --work DIR --out JSON [--a9-lsp EXE]

Source: selfhost/src/*.bag, selfhost/modules/*.bag, selfhost/lsp/*.bag, selfhost/drivers/lsp.bag (the order of
tools/a8/lsp_preserve.py). lib/sys (00-sys, files) is appended by tools/b9/bagc_native.py for `--allow files`.

Matrix: compiler {o0-built, o3-built} x profile {general, bounded} x LSP optimization {O0, O3}. For each image: hash,
size, the driver manifest (optimization level and pass summary, so an O3 image cannot be a silent O0 fallback) and a
protocol smoke (initialize, didOpen valid and invalid documents, documentSymbol, shutdown, exit) whose responses must be
byte-identical across all images of one profile.

Recorded, not assumed: whether the O0-built and O3-built compilers emit byte-identical LSP images (decision P2-D08:
the qualified images are those of the O3-built package-candidate compiler; the O0-built images are its equivalence
control). The A8 direct-header recipe (lsp_preserve.lsp_source() + header) is rebuilt for general O0 as a parity check.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import common  # noqa: E402

REPO = common.REPO
sys.path.insert(0, str(REPO / "tools/a8"))
import lsp_preserve  # noqa: E402

EXE = ".exe" if os.name == "nt" else ""
TARGET = "x86_64-windows" if os.name == "nt" else "x86_64-linux"
DRIVER = REPO / "tools/b9/bagc_native.py"


def sha(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def lsp_parts() -> list[Path]:
    return (sorted((REPO / "selfhost/src").glob("*.bag")) + sorted((REPO / "selfhost/modules").glob("*.bag"))
            + sorted((REPO / "selfhost/lsp").glob("*.bag")) + [REPO / "selfhost/drivers/lsp.bag"])


def build(compiler: Path, src: Path, out: Path, profile: str, level: int) -> dict:
    cmd = [sys.executable, str(DRIVER), "build", str(src), "-o", str(out), "--backend", "native", "--target", TARGET,
           "--compiler", str(compiler), "--profile", profile, "--allow", "files", "-O", str(level)]
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=900)
    rec = {"rc": p.returncode, "stderr_tail": p.stderr[-400:]}
    man = out.with_name(out.name + ".manifest.json")
    if p.returncode == 0 and out.is_file() and man.is_file():
        m = json.loads(man.read_text(encoding="utf-8"))
        rec.update(sha256=sha(out.read_bytes()), bytes=out.stat().st_size, optimization=m.get("optimization"),
                   manifest_compiler_sha256=m.get("compiler_sha256"), execution_profile=m.get("execution_profile"),
                   allowed_services=m.get("allowed_services"))
    return rec


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--o0", type=Path, required=True, help="O0-built compiler")
    ap.add_argument("--o3", type=Path, required=True, help="O3-built compiler (package candidate)")
    ap.add_argument("--work", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--a9-lsp", type=Path, help="A9 internal package LSP for this host (identity comparison only)")
    a = ap.parse_args()
    a.work = a.work.resolve()
    a.work.mkdir(parents=True, exist_ok=True)
    comps = {"o0-built": a.o0.resolve(), "o3-built": a.o3.resolve()}
    parts = lsp_parts()
    src_bytes = b"".join(p.read_bytes() for p in parts)
    src = a.work / "lsp-src.bag"
    src.write_bytes(src_bytes)

    images, problems = [], []
    for cname, comp in comps.items():
        for profile in ("general", "bounded"):
            for level in (0, 3):
                out = a.work / cname / f"bag-lsp-{profile}-O{level}{EXE}"
                out.parent.mkdir(parents=True, exist_ok=True)
                rec = {"compiler": cname, "compiler_sha256": sha(comp.read_bytes()), "profile": profile, "level": level,
                       "path": str(out), **build(comp, src, out, profile, level)}
                opt = rec.get("optimization") or {}
                if rec["rc"] != 0 or "sha256" not in rec:
                    problems.append(f"{cname} {profile} O{level}: build failed")
                elif opt.get("level") != f"O{level}" or (level > 0 and not opt.get("summary")):
                    problems.append(f"{cname} {profile} O{level}: manifest optimization {opt}")
                # The driver records execution_profile only for the general profile; absent means bounded.
                elif (rec["execution_profile"] or "bounded") != profile or rec["manifest_compiler_sha256"] != rec["compiler_sha256"]:
                    problems.append(f"{cname} {profile} O{level}: manifest identity mismatch")
                else:
                    rc, so = lsp_preserve.smoke(out)
                    rec["smoke"] = {"rc": rc, "stdout_sha256": sha(so), "stdout_bytes": len(so),
                                    "responses": so.count(b"Content-Length:")}
                    if rc != 0 or rec["smoke"]["responses"] < 4:
                        problems.append(f"{cname} {profile} O{level}: smoke rc={rc} responses={rec['smoke']['responses']}")
                images.append(rec)
                print(cname, profile, f"O{level}", rec.get("sha256", "")[:12], rec.get("bytes"), (rec.get("smoke") or {}).get("rc"))

    def img(c, p, l):
        return next(i for i in images if i["compiler"] == c and i["profile"] == p and i["level"] == l)

    identity = {}
    for profile in ("general", "bounded"):
        for level in (0, 3):
            x, y = img("o0-built", profile, level), img("o3-built", profile, level)
            identity[f"{profile}-O{level}"] = bool(x.get("sha256")) and x.get("sha256") == y.get("sha256")
        smokes = {(i["compiler"], i["level"]): (i.get("smoke") or {}).get("stdout_sha256") for i in images if i["profile"] == profile}
        if len(set(smokes.values())) != 1:
            problems.append(f"{profile}: smoke responses differ across images {smokes}")

    # Canonical qualified images: the O3-built compiler's (P2-D08).
    canon = {}
    for profile in ("general", "bounded"):
        for level in (0, 3):
            i = img("o3-built", profile, level)
            if "sha256" in i:
                dst = a.work / f"bag-lsp-{profile}-O{level}{EXE}"
                shutil.copyfile(i["path"], dst)
                canon[f"{profile}-O{level}"] = {"path": str(dst), "sha256": i["sha256"], "bytes": i["bytes"]}

    # A8 direct-header recipe parity (general O0).
    hdr = f"target {TARGET}\nprofile general\nallow files\noptimize none\n".encode()
    p = subprocess.run([str(comps["o3-built"])], input=hdr + lsp_preserve.lsp_source(), capture_output=True, timeout=900)
    direct = {"rc": p.returncode, "sha256": sha(p.stdout) if p.stdout else None}
    direct["equals_driver_general_O0"] = direct["sha256"] == img("o3-built", "general", 0).get("sha256")
    hdr_hist = f"target {TARGET}\nprofile general\nallow files\n".encode()
    p2 = subprocess.run([str(comps["o3-built"])], input=hdr_hist + lsp_preserve.lsp_source(), capture_output=True, timeout=900)
    direct["historical_header_sha256"] = sha(p2.stdout) if p2.stdout else None
    direct["historical_header_equals_driver_general_O0"] = direct["historical_header_sha256"] == img("o3-built", "general", 0).get("sha256")

    a9 = None
    if a.a9_lsp and a.a9_lsp.is_file():
        h = sha(a.a9_lsp.read_bytes())
        a9 = {"path": str(a.a9_lsp), "sha256": h, "equals_general_O0": h == img("o3-built", "general", 0).get("sha256"),
              "equals_historical_header_build": h == direct["historical_header_sha256"]}

    rec = {
        "schema": "a10-p2-lsp-images/1", "gate_inputs": ["D01-D12", "E02"], "host": platform.platform(), "target": TARGET,
        "repo_head": common.git("rev-parse", "HEAD"), "source_identity": common.source_identity(),
        "harness_sha256": sha(Path(__file__).read_bytes()), "driver_sha256": sha(DRIVER.read_bytes()),
        "lsp_source": {"parts": [str(p.relative_to(REPO)).replace("\\", "/") for p in parts], "sha256": sha(src_bytes),
                       "lib_sys_appended_by_driver": ["lib/sys/00-sys.bag", "lib/sys/files.bag"]},
        "compilers": {k: {"path": str(v), "sha256": sha(v.read_bytes())} for k, v in comps.items()},
        "images": images, "compiler_output_identity": identity, "canonical_images": canon,
        "a8_direct_recipe": direct, "a9_package_lsp": a9, "problems": problems, "all_pass": not problems,
    }
    a.out.parent.mkdir(parents=True, exist_ok=True)
    a.out.write_text(json.dumps(rec, indent=1) + "\n", encoding="utf-8", newline="\n")
    print("identity", identity, "direct", direct, "a9", a9)
    print("problems", problems, "all_pass", not problems)
    return 0 if not problems else 1


if __name__ == "__main__":
    sys.exit(main())
