#!/usr/bin/env python3
"""Q1-02: the Windows dynamic audit does not depend on the environment it was started from, and is not blind.

    test_audit_environment.py --native NATIVE_COMPILER --seed C_BUILT_COMPILER [--report FILE]

The original failure: run from a process tree carrying __COMPAT_LAYER (Windows sets it, for example
`DetectorsAdminProtection Installer`, on an elevated launch), the audit reported
C:\\Windows\\System32\\apphelp.dll for the compiler, though the same image shows no such module in an
empty environment, and an unrelated C-free control and Microsoft's own findstr.exe show it under the
variable too.

  1. parent with __COMPAT_LAYER: audit PASS on the native compiler, positive control PASS
  2. parent without it: audit PASS, same modules
  3. the C-built seed, parent without it: audit must still FAIL (the C runtime is detected)

Exit status: 0 all pass; 1 a failure; 2 NOT RUN (not a Windows host).
"""
import argparse
import json
import os
import pathlib
import subprocess
import sys
import tempfile

REPO = pathlib.Path(__file__).resolve().parents[2]
AUDIT = REPO / "tools/b9/audit_no_c.py"
ROWS = []


def row(name, ok, detail=""):
    ROWS.append(dict(check=name, result="PASS" if ok else "FAIL", detail=detail))
    print(f"{'PASS' if ok else 'FAIL'} {name} {detail}"[:240], flush=True)


def audit(exe, inp, expected, env):
    return subprocess.run([sys.executable, str(AUDIT), "dynamic", str(exe), str(inp), str(expected)], capture_output=True, text=True, env=env)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", required=True)
    ap.add_argument("--seed", required=True)
    ap.add_argument("--report")
    ap.add_argument("--cc", help="C compiler command for the control that loads apphelp.dll itself")
    a = ap.parse_args()
    if os.name != "nt":
        print("NOT RUN: the loaded-module audit under test is Windows only")
        return 2
    with tempfile.TemporaryDirectory() as t:
        t = pathlib.Path(t)
        inp = t / "in"
        parts = sorted((REPO / "selfhost/src").glob("*.bag")) + sorted((REPO / "selfhost/native").glob("*.bag")) + [REPO / "selfhost/drivers/native.bag"]
        # The compiler's own source needs the general profile (OD-TC-01), as bootstrap_native.py passes it. Without
        # that line the compiler stops at 1:1 (L009) and the audit watches almost nothing run.
        inp.write_bytes(b"target x86_64-windows\nprofile general\n" + b"".join(p.read_bytes() for p in parts))
        expected = t / "expected"
        clean = {k: v for k, v in os.environ.items() if k != "__COMPAT_LAYER"}
        r = subprocess.run([a.native], stdin=inp.open("rb"), capture_output=True, env={"SystemRoot": os.environ.get("SystemRoot", r"C:\Windows")})
        expected.write_bytes(r.stdout)
        row("the audited run compiles the whole compiler", r.returncode == 0 and r.stdout[:2] == b"MZ", f"exit {r.returncode}, {len(r.stdout)} bytes")
        with_layer = audit(a.native, inp, expected, dict(clean, __COMPAT_LAYER="DetectorsAdminProtection Installer"))
        row("native, parent has __COMPAT_LAYER: audit passes", with_layer.returncode == 0 and "PASS     loaded modules" in with_layer.stdout, with_layer.stdout[-300:])
        row("native, parent has __COMPAT_LAYER: says so", "NOTE     this audit's own environment has __COMPAT_LAYER" in with_layer.stdout)
        row("positive control sees apphelp.dll", "PASS     module observer positive control" in with_layer.stdout and "apphelp.dll" in with_layer.stdout)
        without = audit(a.native, inp, expected, clean)
        row("native, parent has no __COMPAT_LAYER: audit passes", without.returncode == 0 and "PASS     loaded modules" in without.stdout)
        seed = audit(a.seed, inp, expected, clean)
        row("negative control: the C-built seed still fails the module check", seed.returncode != 0 and "FAIL     loaded modules" in seed.stdout and "ucrtbase" in seed.stdout.lower(), seed.stdout[-240:])
        # R4-F20: Windows loads apphelp.dll into the first launch of a program it has not seen recently.
        fresh = t / f"fresh-{os.urandom(4).hex()}.exe"
        fresh.write_bytes(pathlib.Path(a.native).read_bytes())
        new = audit(fresh, inp, expected, clean)
        row("native, a copy never launched before: audit passes", new.returncode == 0 and "PASS     loaded modules" in new.stdout, new.stdout[-300:])
        row("native, a copy never launched before: the first launch is reported", "PASS     first launch: Windows loaded apphelp.dll" in new.stdout, new.stdout[-300:])
        row("negative control: the C-built seed still fails the first-launch check", "FAIL     first launch" in seed.stdout and "ucrtbase" in seed.stdout.lower(), seed.stdout[-240:])
        if a.cc:
            src, exe = t / "loads.c", t / "loads.exe"
            src.write_text('#include <windows.h>\nint main(void){return LoadLibraryA("apphelp.dll")?0:3;}\n', encoding="utf8")
            subprocess.run([*a.cc.split(), "-O1", str(src), "-o", str(exe)], check=True)
            own = audit(exe, inp, expected, clean)
            line = [x for x in own.stdout.splitlines() if "FAIL     loaded modules" in x]
            row("negative control: a program that loads apphelp.dll itself still fails", own.returncode != 0 and line and "apphelp" in line[0].lower(), own.stdout[-300:])
        else:
            print("NOT RUN: a program that loads apphelp.dll itself (no --cc)")
    failed = [x for x in ROWS if x["result"] != "PASS"]
    print(f"result: {'FAIL' if failed else 'PASS'} ({len(ROWS)} rows, {len(failed)} failed)")
    if a.report:
        pathlib.Path(a.report).write_text(json.dumps(ROWS, indent=1), encoding="utf8")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
