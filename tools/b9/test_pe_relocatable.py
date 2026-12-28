#!/usr/bin/env python3
"""Q1-01: native PEs run when Windows moves them, and under mandatory ASLR with required relocations.

    test_pe_relocatable.py --compiler NATIVE_COMPILER --work DIR [--report FILE]

The original failure: `WinError 623` ({Illegal System DLL Relocation}) from CreateProcess, for every
native image, whenever the process-creation policy
PROCESS_CREATION_MITIGATION_POLICY_FORCE_RELOCATE_IMAGES_ALWAYS_ON_REQ_RELOCS applied, because the
header said IMAGE_FILE_RELOCS_STRIPPED. Exploit Protection can apply that policy to any program.

Checks, on this host's images (nothing here is judged by the compiler's own report):
  negative control  the same image with RELOCS_STRIPPED set back is refused with 623, so the policy
                    is really in force and the original failure is what this guards
  header            RELOCS_STRIPPED clear, base 0x140000000, DYNAMIC_BASE clear
  placement         no policy: loaded at the preferred base; policy: loaded elsewhere (read from the PEB)
  behaviour         each program gives the same stdout, stderr, exit status under both
  self              the compiler itself, moved, compiles its own source to the same bytes

Exit status: 0 all pass; 1 a failure; 2 NOT RUN (not a Windows host). NOT RUN is never a pass.
"""
import argparse
import ctypes
import hashlib
import json
import msvcrt
import os
import pathlib
import struct
import subprocess
import sys
import tempfile

REPO = pathlib.Path(__file__).resolve().parents[2]
PREFERRED = 0x140000000
REQ_RELOCS = 0x3 << 8
ROWS = []


def row(name, ok, detail=""):
    ROWS.append(dict(check=name, result="PASS" if ok else "FAIL", detail=detail))
    print(f"{'PASS' if ok else 'FAIL'} {name} {detail}"[:220], flush=True)


def start(exe, policy, stdin_path=None, cwd=None, timeout_ms=600000, stdout_path=None):
    """stdout_path: a file for the output, which others may read while the program runs."""
    from ctypes import wintypes as w
    k = ctypes.WinDLL("kernel32", use_last_error=True)
    nt = ctypes.WinDLL("ntdll")

    class SI(ctypes.Structure):
        _fields_ = [("cb", w.DWORD), ("r", w.LPWSTR), ("d", w.LPWSTR), ("t", w.LPWSTR), ("x", w.DWORD * 7), ("flags", w.DWORD), ("show", w.WORD), ("c", w.WORD), ("r2", ctypes.c_void_p), ("hi", w.HANDLE), ("ho", w.HANDLE), ("he", w.HANDLE)]

    class SIX(ctypes.Structure):
        _fields_ = [("si", SI), ("attrs", ctypes.c_void_p)]

    class PI(ctypes.Structure):
        _fields_ = [("hp", w.HANDLE), ("ht", w.HANDLE), ("pid", w.DWORD), ("tid", w.DWORD)]

    class PBI(ctypes.Structure):
        _fields_ = [("r1", ctypes.c_void_p), ("Peb", ctypes.c_void_p), ("r2", ctypes.c_void_p * 2), ("pid", ctypes.c_void_p), ("r3", ctypes.c_void_p)]

    k.CreateProcessW.argtypes = [w.LPCWSTR, w.LPWSTR, ctypes.c_void_p, ctypes.c_void_p, w.BOOL, w.DWORD, ctypes.c_void_p, w.LPCWSTR, ctypes.POINTER(SIX), ctypes.POINTER(PI)]
    k.InitializeProcThreadAttributeList.argtypes = [ctypes.c_void_p, w.DWORD, w.DWORD, ctypes.POINTER(ctypes.c_size_t)]
    k.UpdateProcThreadAttribute.argtypes = [ctypes.c_void_p, w.DWORD, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_void_p]
    k.ReadProcessMemory.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
    k.SetHandleInformation.argtypes = [w.HANDLE, w.DWORD, w.DWORD]
    k.WaitForSingleObject.argtypes = [w.HANDLE, w.DWORD]
    k.GetExitCodeProcess.argtypes = [w.HANDLE, ctypes.POINTER(w.DWORD)]
    k.ResumeThread.argtypes = [w.HANDLE]
    k.TerminateProcess.argtypes = [w.HANDLE, w.UINT]
    k.CloseHandle.argtypes = [w.HANDLE]
    nt.NtQueryInformationProcess.argtypes = [w.HANDLE, ctypes.c_ulong, ctypes.c_void_p, ctypes.c_ulong, ctypes.c_void_p]

    six = SIX()
    six.si.cb = ctypes.sizeof(SIX)
    flags = 0x4 | 0x08000000  # CREATE_SUSPENDED | CREATE_NO_WINDOW
    keep = []
    if policy:
        size = ctypes.c_size_t(0)
        k.InitializeProcThreadAttributeList(None, 1, 0, ctypes.byref(size))
        buf = ctypes.create_string_buffer(size.value)
        k.InitializeProcThreadAttributeList(buf, 1, 0, ctypes.byref(size))
        val = ctypes.c_uint64(policy)
        keep += [buf, val]
        if not k.UpdateProcThreadAttribute(buf, 0, 0x00020007, ctypes.byref(val), 8, None, None):
            raise ctypes.WinError(ctypes.get_last_error())
        six.attrs = ctypes.cast(buf, ctypes.c_void_p)
        flags |= 0x00080000
    out, err = open(stdout_path, "w+b") if stdout_path else tempfile.TemporaryFile(), tempfile.TemporaryFile()
    inp = open(stdin_path or os.devnull, "rb")
    hs = [msvcrt.get_osfhandle(f.fileno()) for f in (inp, out, err)]
    for h in hs:
        k.SetHandleInformation(h, 1, 1)
    six.si.flags = 0x100
    six.si.hi, six.si.ho, six.si.he = hs
    pi = PI()
    if not k.CreateProcessW(str(exe), ctypes.create_unicode_buffer(f'"{exe}"'), None, None, True, flags, None, str(cwd) if cwd else None, ctypes.byref(six), ctypes.byref(pi)):
        return dict(created=False, winerror=ctypes.get_last_error())
    pbi = PBI()
    nt.NtQueryInformationProcess(pi.hp, 0, ctypes.byref(pbi), ctypes.sizeof(pbi), None)
    base = ctypes.c_uint64()
    k.ReadProcessMemory(pi.hp, ctypes.c_void_p(pbi.Peb + 0x10), ctypes.byref(base), 8, None)
    k.ResumeThread(pi.ht)
    if k.WaitForSingleObject(pi.hp, timeout_ms) != 0:
        k.TerminateProcess(pi.hp, 9)
    code = w.DWORD()
    k.GetExitCodeProcess(pi.hp, ctypes.byref(code))
    k.CloseHandle(pi.hp)
    k.CloseHandle(pi.ht)
    out.seek(0)
    err.seek(0)
    return dict(created=True, base=base.value, exit=code.value, stdout=out.read(), stderr=err.read())


def header(path):
    b = pathlib.Path(path).read_bytes()
    pe = struct.unpack_from("<I", b, 0x3c)[0]
    opt = pe + 24
    return dict(characteristics=struct.unpack_from("<H", b, pe + 22)[0], base=struct.unpack_from("<Q", b, opt + 24)[0], dll=struct.unpack_from("<H", b, opt + 70)[0], offset=pe + 22)


def build(compiler, src, out, allow=""):
    argv = [sys.executable, str(REPO / "tools/b9/bagc_native.py"), "build", str(src), "-o", str(out), "--compiler", str(compiler)]
    if allow:
        argv += ["--allow", allow]
    return subprocess.run(argv, capture_output=True, text=True).returncode == 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--compiler", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--report")
    a = ap.parse_args()
    if os.name != "nt":
        print("NOT RUN: PE load policy exists only on Windows")
        return 2
    work = pathlib.Path(a.work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    ex = REPO / "examples/dev"
    hello = work / "hello.exe"
    ok = build(a.compiler, ex / "01-hello.bag", hello)
    row("builds a program", ok)
    if not ok:
        return 1
    h = header(hello)
    row("header: RELOCS_STRIPPED clear", not h["characteristics"] & 1, hex(h["characteristics"]))
    row("header: preferred base unchanged", h["base"] == PREFERRED, hex(h["base"]))
    row("header: DYNAMIC_BASE clear (ordinary loads stay at the base)", not h["dll"] & 0x40, hex(h["dll"]))
    # The original failure, kept alive as a control.
    b = bytearray(hello.read_bytes())
    b[h["offset"]] |= 1
    stripped = work / "hello-stripped.exe"
    stripped.write_bytes(b)
    r = start(stripped, REQ_RELOCS)
    row("negative control: RELOCS_STRIPPED under the policy is refused with 623", not r["created"] and r.get("winerror") == 623, str(r.get("winerror")))
    plain = start(stripped, 0)
    row("negative control: the same image runs with no policy", plain.get("exit") == 0)
    # Programs that cover the frame stack, owned buffers, standard streams, traps and services.
    cases = 0
    for line in (ex / "EXPECTED.tsv").read_text(encoding="utf8").splitlines():
        if line.startswith("#") or not line.strip():
            continue
        f = line.split("\t")
        name, sources, flags, stdin, cls = f[0], f[1], f[2], f[3], f[7] if len(f) > 7 else ""
        if ";" in sources or "general" in flags:
            continue
        allow = ""
        if "--allow" in flags:
            allow = flags.split("--allow", 1)[1].strip().split()[0]
        exe = work / f"{name}.exe"
        if not build(a.compiler, ex / sources, exe, allow):
            continue
        d = work / f"run-{name}"
        d.mkdir(exist_ok=True)
        stdin_path = ex / stdin if stdin else None
        p = start(exe, 0, stdin_path, d)
        m = start(exe, REQ_RELOCS, stdin_path, d)
        same = p["created"] and m["created"] and all(p[k] == m[k] for k in ("exit", "stdout", "stderr"))
        moved = m.get("base") != PREFERRED and p.get("base") == PREFERRED
        row(f"moved and identical: {name}", same and moved, f"plain {hex(p.get('base', 0))} moved {hex(m.get('base', 0))} exit {m.get('exit')}")
        cases += 1
    row("enough programs ran", cases >= 8, f"{cases} programs")
    # The compiler, moved, on its own source.
    src = work / "native.bag"
    parts = sorted((REPO / "selfhost/src").glob("*.bag")) + sorted((REPO / "selfhost/native").glob("*.bag")) + [REPO / "selfhost/drivers/native.bag"]
    inp = work / "native.in"
    inp.write_bytes(b"target x86_64-windows\nprofile general\n" + b"".join(p.read_bytes() for p in parts))
    p = start(a.compiler, 0, inp)
    m = start(a.compiler, REQ_RELOCS, inp)
    same = p["created"] and m["created"] and p["exit"] == 0 and m["exit"] == 0 and p["stdout"] == m["stdout"]
    row("the moved compiler compiles itself to the same bytes", same and m["base"] != PREFERRED, f"moved {hex(m.get('base', 0))} sha256 {hashlib.sha256(m.get('stdout', b'')).hexdigest()[:16]}")
    failed = [x for x in ROWS if x["result"] != "PASS"]
    print(f"result: {'FAIL' if failed else 'PASS'} ({len(ROWS)} rows, {len(failed)} failed)")
    if a.report:
        pathlib.Path(a.report).write_text(json.dumps(ROWS, indent=1), encoding="utf8")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
