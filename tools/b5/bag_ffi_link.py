#!/usr/bin/env python3
"""Explicit opt-in Bag-Lang B5 FFI archive, foreign-link, and fail-closed
provenance manifest tool (A2.10 E3 / E5, PROPOSED ABI 0x000100A2).

Ordinary `bagc build` never invokes an external archiver, linker, or C compiler.
This standalone stdlib-only helper is invoked ONLY when the user explicitly opts
into archiving a Bag-Lang FFI object or linking foreign C code, and records/verifies
a complete fail-closed build provenance manifest (`bagffi-manifest-1`).

Subcommands:
  archive  --object OBJ [--object-manifest JSON] [--header HDR] --archiver PATH
           --target TRIPLE --out ARCHIVE --manifest OUT_JSON
           [--allow-test-fault-injection]
  link     (--object OBJ | --archive ARC)... [--input-manifest JSON]...
           [--foreign-dep PATH]... --linker PATH [--linker-arg ARG]...
           --target TRIPLE --out EXE --manifest OUT_JSON
           [--allow-test-fault-injection]
  verify   MANIFEST [--require-production]
"""
from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
from pathlib import Path

MANIFEST_VERSION = "bagffi-manifest-1"
ABI_VERSION = "0x000100A2"
VALID_TARGETS = {"x86_64-windows", "x86_64-linux"}
FOREIGN_DISCLOSURE = (
    "Foreign C code executes natively in the host address space without sandboxing; "
    "pointer validity, const-buffer immutability, lifetime non-retention, and cross-library "
    "borrow aliasing remain trusted C caller obligations."
)
DEBUG_HOOK_SUFFIXES = ("_debug_state", "_debug_inject_fault")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def detect_object_format(path: Path) -> str:
    data = path.read_bytes()[:8]
    if data[:4] == b"\x7fELF":
        return "elf64"
    if len(data) >= 2 and struct.unpack_from("<H", data, 0)[0] == 0x8664:
        return "coff-amd64"
    if data[:8] == b"!<arch>\n":
        return "archive"
    if data[:2] == b"MZ":
        return "pe64"
    return "unknown"


def extract_object_symbols(path: Path) -> tuple[set[str], set[str]]:
    """Stdlib-only ELF64 / COFF AMD64 symbol reader -> (defined_globals, undefined_imports)."""
    data = path.read_bytes()
    defined: set[str] = set()
    undefined: set[str] = set()
    if data[:4] == b"\x7fELF":
        # ELF64 little-endian
        e_shoff = struct.unpack_from("<Q", data, 40)[0]
        e_shentsize, e_shnum = struct.unpack_from("<HH", data, 58)
        shdrs = []
        for i in range(e_shnum):
            off = e_shoff + i * e_shentsize
            sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link, sh_info, sh_addralign, sh_entsize = (
                struct.unpack_from("<IIQQQQIIQQ", data, off)
            )
            shdrs.append((sh_type, sh_offset, sh_size, sh_link, sh_entsize))
        for sh_type, sh_offset, sh_size, sh_link, sh_entsize in shdrs:
            if sh_type == 2 and sh_entsize >= 24:  # SHT_SYMTAB
                str_off = shdrs[sh_link][1]
                str_sz = shdrs[sh_link][2]
                strtab = data[str_off : str_off + str_sz]
                count = sh_size // sh_entsize
                for k in range(count):
                    st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from(
                        "<IBBHQQ", data, sh_offset + k * sh_entsize
                    )
                    if st_name == 0:
                        continue
                    end = strtab.find(b"\x00", st_name)
                    name = strtab[st_name : end if end != -1 else len(strtab)].decode("utf-8", errors="replace")
                    bind = st_info >> 4
                    if bind in (1, 2):  # STB_GLOBAL, STB_WEAK
                        if st_shndx == 0:
                            undefined.add(name)
                        else:
                            defined.add(name)
    elif len(data) >= 20 and struct.unpack_from("<H", data, 0)[0] == 0x8664:
        # COFF AMD64 header: Machine(H), NumSec(H), TimeDateStamp(I), PtrSym(I), NumSyms(I), OptHdr(H), Chars(H)
        _, _, _, ptr_sym, nsyms, _, _ = struct.unpack_from("<HHIIIHH", data, 0)
        if ptr_sym and nsyms:
            strtab_off = ptr_sym + nsyms * 18
            strtab = data[strtab_off:]
            i = 0
            while i < nsyms:
                off = ptr_sym + i * 18
                raw_name = data[off : off + 8]
                val, sec_num, sym_type, sclass, naux = struct.unpack_from("<ihHBB", data, off + 8)
                if raw_name[:4] == b"\x00\x00\x00\x00":
                    soff = struct.unpack_from("<I", raw_name, 4)[0]
                    end = strtab.find(b"\x00", soff)
                    name = strtab[soff : end if end != -1 else len(strtab)].decode("utf-8", errors="replace")
                else:
                    name = raw_name.split(b"\x00", 1)[0].decode("utf-8", errors="replace")
                if sclass == 2:  # IMAGE_SYM_CLASS_EXTERNAL
                    if sec_num == 0:
                        undefined.add(name)
                    else:
                        defined.add(name)
                i += 1 + naux
    return defined, undefined


def probe_tool_version(tool_path: str) -> dict:
    """Record explicit external tool path, resolved file SHA-256 (if regular file), and version banner."""
    p = Path(tool_path)
    resolved = str(p.resolve()) if p.exists() else tool_path
    tool_sha = sha256_file(p) if p.is_file() else None
    banner = ""
    for flag in ("--version", "/?"):
        try:
            r = subprocess.run([tool_path, flag], capture_output=True, timeout=15)
            txt = (r.stdout + r.stderr).decode("utf-8", errors="replace").strip()
            lines = [ln.strip() for ln in txt.splitlines() if ln.strip()]
            if lines:
                banner = lines[0][:240]
                break
        except OSError:
            continue
    return {"tool": tool_path, "resolved_path": resolved, "sha256": tool_sha, "version": banner or "unknown"}


def load_json_manifest(path: Path) -> dict:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ValueError(f"cannot read manifest {path}: {exc}") from exc
    if not isinstance(data, dict):
        raise ValueError(f"manifest {path} root must be a JSON object")
    return data


def normalize_input_manifest(obj_path: Path, man_path: Path | None) -> dict:
    """Validate an upstream bagc / bagc_native / bag-ffi-link manifest against its artifact."""
    if man_path is None:
        cand = Path(str(obj_path) + ".manifest.json")
        if cand.is_file():
            man_path = cand
    if man_path is None or not man_path.is_file():
        raise ValueError(f"missing upstream manifest for {obj_path}")
    m = load_json_manifest(man_path)
    actual_sha = sha256_file(obj_path)
    recorded_sha = m.get("output_sha256")
    if recorded_sha != actual_sha:
        raise ValueError(
            f"object/archive hash mismatch for {obj_path}: manifest has {recorded_sha!r}, disk has {actual_sha!r}"
        )
    return {"path": str(obj_path), "manifest_path": str(man_path), "sha256": actual_sha, "manifest": m}


def check_header_prefix(hdr_path: Path, lib_prefix: str) -> list[str]:
    errs = []
    txt = hdr_path.read_text(encoding="utf-8", errors="replace")
    want_abi = f"#define {lib_prefix}_ABI_VERSION {ABI_VERSION}u"
    if want_abi not in txt:
        errs.append(f"header {hdr_path} missing expected '{want_abi}'")
    if f"int32_t {lib_prefix}_init(void);" not in txt:
        errs.append(f"header {hdr_path} missing '{lib_prefix}_init(void)' prototype")
    return errs


def cmd_archive(args) -> int:
    obj = Path(args.object).resolve()
    if not obj.is_file():
        print(f"bag-ffi-link: missing object {obj}", file=sys.stderr)
        return 2
    out = Path(args.out).resolve()
    man_out = Path(args.manifest).resolve() if args.manifest else Path(str(out) + ".manifest.json")
    try:
        up = normalize_input_manifest(obj, Path(args.object_manifest).resolve() if args.object_manifest else None)
    except ValueError as exc:
        print(f"bag-ffi-link: {exc}", file=sys.stderr)
        return 1

    um = up["manifest"]
    target = args.target or um.get("target")
    if target not in VALID_TARGETS:
        print(f"bag-ffi-link: invalid target {target!r}", file=sys.stderr)
        return 1
    if um.get("target") and um.get("target") != target:
        print(f"bag-ffi-link: target mismatch: --target={target} vs object manifest={um.get('target')}", file=sys.stderr)
        return 1

    fmt = detect_object_format(obj)
    expected_fmt = "coff-amd64" if target == "x86_64-windows" else "elf64"
    if fmt != expected_fmt:
        print(f"bag-ffi-link: object format {fmt} does not match target {target} (expected {expected_fmt})", file=sys.stderr)
        return 1

    defined, undefined = extract_object_symbols(obj)
    has_debug_hooks = any(s.endswith(DEBUG_HOOK_SUFFIXES) for s in defined)
    fault_in_manifest = bool(um.get("fault_injection"))
    is_fault_build = has_debug_hooks or fault_in_manifest
    if is_fault_build and not args.allow_test_fault_injection:
        print("bag-ffi-link: refusing fault-injection test object in production archive (pass --allow-test-fault-injection for test builds)", file=sys.stderr)
        return 1

    lib_prefix = um.get("lib_prefix") or ""
    hdr_rec = None
    if args.header:
        hdr = Path(args.header).resolve()
        if not hdr.is_file():
            print(f"bag-ffi-link: missing header {hdr}", file=sys.stderr)
            return 2
        if lib_prefix:
            herrs = check_header_prefix(hdr, lib_prefix)
            if herrs:
                for e in herrs:
                    print(f"bag-ffi-link: {e}", file=sys.stderr)
                return 1
        hdr_rec = {"path": str(hdr), "sha256": sha256_file(hdr), "bytes": hdr.stat().st_size}

    archiver_info = probe_tool_version(args.archiver)
    archiver_name = Path(args.archiver).name.lower()
    if "lib" in archiver_name and "llvm-ar" not in archiver_name and not archiver_name.startswith("ar"):
        argv = [args.archiver, "/nologo", f"/OUT:{out}", str(obj)]
    else:
        if out.exists():
            out.unlink()
        argv = [args.archiver, "rcsD", str(out), str(obj)]

    r = subprocess.run(argv, capture_output=True)
    if r.returncode != 0 or not out.is_file():
        print(f"bag-ffi-link: archiver failed (rc={r.returncode}): {(r.stdout + r.stderr).decode(errors='replace')[-600:]}", file=sys.stderr)
        return 5

    ffi_allow = list(um.get("ffi_allow") or [])
    foreign_used = ("foreign" in (um.get("allow") or um.get("allowed_services") or [])) or bool(um.get("foreign_effects")) or bool(ffi_allow)
    profile = um.get("profile") or um.get("execution_profile") or "bounded"
    record = {
        "manifest_version": MANIFEST_VERSION,
        "kind": "archive",
        "abi_version": ABI_VERSION,
        "target": target,
        "profile": profile,
        "library": bool(um.get("library", False)),
        "lib_prefix": lib_prefix,
        "source_sha256": um.get("source_sha256"),
        "compiler_sha256": um.get("compiler_sha256"),
        "ffi_allow": ffi_allow,
        "foreign_effects": foreign_used,
        "foreign_effects_disclosure": FOREIGN_DISCLOSURE if foreign_used else "no_foreign_imports_declared",
        "fault_injection": is_fault_build,
        "object": {"path": str(obj), "sha256": up["sha256"], "format": fmt, "manifest_path": up["manifest_path"]},
        "header": hdr_rec,
        "foreign_dependencies": [],
        "external_tool": {
            "role": "archiver",
            **archiver_info,
            "argv": argv,
            "options": argv[1:],
        },
        "output": str(out),
        "output_sha256": sha256_file(out),
        "output_bytes": out.stat().st_size,
        "time_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    }
    man_out.write_text(json.dumps(record, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return 0


LINK_INPUT_EXTS = (".obj", ".o", ".a", ".lib", ".so", ".dll", ".dylib", ".res", ".lo")
# R4-F13/R4-F16: DEFAULT-DENY option policy. Only options that cannot introduce a link input or
# change where inputs are searched for are allowed. Anything else (/LIBPATH, /WHOLEARCHIVE,
# /DEFAULTLIB:<path>, -L, -T, -Wl,..., -Xlinker, -B, --sysroot, -l:..., @file, ...) is refused.
# Exact option NAMES (the part before ':'), not prefixes (R4 re-verification observation).
WIN_ALLOWED_OPTS = frozenset({"/nologo", "/out", "/cetcompat", "/subsystem", "/entry", "/machine", "/opt", "/incremental",
                              "/debug", "/release", "/dynamicbase", "/nxcompat", "/highentropyva", "/largeaddressaware",
                              "/fixed", "/stack", "/heap", "/guard", "/nodefaultlib", "/defaultlib", "/verbose", "/wx",
                              "/ignore", "/align", "/filealign"})
GNU_ALLOWED_FLAGS = {"-static", "-no-pie", "-pie", "-pthread", "-nostdlib", "-nostartfiles", "-nodefaultlibs", "-s",
                     "-g", "-m64", "-rdynamic", "--gc-sections", "-O0", "-O1", "-O2", "-O3", "-Os"}
GNU_VALUE_FLAGS = {"-o", "-z", "-e", "--entry"}  # the value is a name or keyword, never an input
# Environment variables through which a linker reads extra inputs, options or search paths.
LINKER_ENV_REMOVED = ("LINK", "_LINK_", "LIBRARY_PATH", "COMPILER_PATH", "GCC_EXEC_PREFIX", "LD_RUN_PATH",
                      "LD_PRELOAD", "LDFLAGS", "GCC_COMPARE_DEBUG")


def _as_path(tok: str, cwd: Path) -> Path:
    p = Path(tok)
    return p if p.is_absolute() else cwd / p


def reconcile_link_argv(target: str, largs: list[str], recorded: dict[str, str], out: Path,
                        cwd: Path | None = None) -> tuple[list[str], list[str]]:
    """R4-F13/F16: bind the recorded inputs and --out to the linker command that is executed.

    Returns (errors, system_libraries). Options are default-deny (allowlists above). Every token
    naming an existing file must be a recorded input, and every recorded input must appear.
    Exactly one output, equal to --out. Bare library names (kernel32.lib, -lm) are system
    libraries resolved by the linker's default search path; they are recorded by name and are
    refused if a file of that name exists in the link directory. Relative tokens resolve against
    `cwd`, the recorded link directory."""
    cwd = (cwd or Path.cwd()).resolve()
    errs: list[str] = []
    system_libs: list[str] = []
    seen: set[str] = set()
    outputs: list[str] = []
    win = target == "x86_64-windows"

    def file_token(tok: str) -> None:
        p = _as_path(tok, cwd)
        low = tok.lower()
        if p.is_file():
            key = str(p.resolve())
            if key in recorded:
                seen.add(key)
            elif key != str(out):
                errs.append(f"linker input {tok!r} is an unrecorded file (pass it as --object/--archive/--foreign-dep)")
        elif low.endswith(LINK_INPUT_EXTS) and ("/" in tok or "\\" in tok):
            errs.append(f"linker input {tok!r} does not exist")
        elif win and low.endswith(".lib") and "/" not in tok and "\\" not in tok:
            system_libs.append(tok)
        elif low.endswith(LINK_INPUT_EXTS):
            errs.append(f"linker input {tok!r} is not a recorded file; only bare '.lib' system library names are searched")
        else:
            errs.append(f"linker token {tok!r} is neither a recorded input nor a system library name")

    i = 0
    while i < len(largs):
        tok = largs[i]
        low = tok.lower()
        if tok.startswith("@"):
            errs.append(f"linker response file {tok!r} cannot be reconciled with the manifest")
        elif win and (tok.startswith("/") or tok.startswith("-")):
            norm = "/" + low[1:]
            name = norm.split(":", 1)[0]
            if name not in WIN_ALLOWED_OPTS:
                errs.append(f"linker option {tok!r} is not allowed in a bound link")
            elif name == "/out":
                outputs.append(tok[5:])
            elif name == "/defaultlib":
                v = tok.split(":", 1)[1] if ":" in tok else ""
                if v and "." not in Path(v).name:
                    v = v + ".lib"  # link.exe appends .lib itself
                if not v or "/" in v or "\\" in v or not v.lower().endswith(".lib"):
                    errs.append(f"{tok!r}: /DEFAULTLIB must name a bare '.lib' system library")
                else:
                    system_libs.append(v)
        elif not win and tok.startswith("-"):
            if tok in GNU_VALUE_FLAGS:
                if i + 1 >= len(largs):
                    errs.append(f"{tok!r} needs a value")
                else:
                    v = largs[i + 1]
                    if tok == "-o":
                        outputs.append(v)
                    elif _as_path(v, cwd).is_file():
                        errs.append(f"value {v!r} of {tok!r} names a file")
                    i += 1
            elif tok.startswith("-o") and len(tok) > 2:
                outputs.append(tok[2:])
            elif tok.startswith("-l") and len(tok) > 2 and ":" not in tok and "/" not in tok:
                system_libs.append(tok)
            elif tok not in GNU_ALLOWED_FLAGS:
                errs.append(f"linker option {tok!r} is not allowed in a bound link")
        else:
            file_token(tok)
        i += 1
    for key, kind in recorded.items():
        if key not in seen:
            errs.append(f"recorded {kind} {key} does not appear in the linker command")
    if len(outputs) != 1:
        errs.append(f"linker command must name exactly one output (found {len(outputs)})")
    elif _as_path(outputs[0], cwd).resolve() != out:
        errs.append(f"linker output {outputs[0]!r} is not --out {str(out)!r}")
    for name in system_libs:
        if (cwd / name).is_file():
            errs.append(f"system library name {name!r} also exists as a file in the link directory")
    return errs, system_libs


def lib_search_errors(linker: str, lib_env: str | None) -> list[str]:
    """R4 re-verification T2-T4: on Windows, link.exe resolves bare library and object names
    through LIB. Every LIB directory must lie inside the linker's own MSVC toolset root or a
    Windows SDK ("Windows Kits") root; otherwise a bare name could resolve to an arbitrary file."""
    errs: list[str] = []
    if not lib_env:
        return errs
    lp = Path(linker).resolve()
    roots = [lp.parents[3]] if len(lp.parents) > 3 and lp.parents[2].name.lower() == "bin" else []
    for d in [x for x in lib_env.split(";") if x.strip()]:
        dp = Path(d).resolve()
        if any(dp == r or r in dp.parents for r in roots):
            continue
        if "windows kits" in str(dp).lower():
            continue
        errs.append(f"LIB directory {d!r} is outside the MSVC toolset and Windows SDK roots")
    return errs


def linker_environment() -> tuple[dict, list[str]]:
    env = dict(os.environ)
    removed = [k for k in LINKER_ENV_REMOVED if k in env]
    for k in removed:
        env.pop(k)
    return env, removed


def cmd_link(args) -> int:
    out = Path(args.out).resolve()
    man_out = Path(args.manifest).resolve() if args.manifest else Path(str(out) + ".manifest.json")
    target = args.target
    if target not in VALID_TARGETS:
        print(f"bag-ffi-link: invalid target {target!r}", file=sys.stderr)
        return 2

    bag_inputs = []
    manifests_by_idx = args.input_manifest or []
    all_raw_inputs = [("object", Path(p).resolve()) for p in (args.object or [])] + [
        ("archive", Path(p).resolve()) for p in (args.archive or [])
    ]
    if not all_raw_inputs:
        print("bag-ffi-link: link requires at least one --object or --archive", file=sys.stderr)
        return 2

    all_ffi_allow: list[str] = []
    lib_prefixes: list[str] = []
    source_shas: list[str] = []
    compiler_shas: list[str] = []
    profiles: set[str] = set()
    any_fault = False
    any_foreign = False
    headers = []

    for idx, (kind, p) in enumerate(all_raw_inputs):
        mp = Path(manifests_by_idx[idx]).resolve() if idx < len(manifests_by_idx) else None
        try:
            up = normalize_input_manifest(p, mp)
        except ValueError as exc:
            print(f"bag-ffi-link: {exc}", file=sys.stderr)
            return 1
        um = up["manifest"]
        if um.get("target") != target:
            print(f"bag-ffi-link: input {p} target {um.get('target')!r} != --target {target!r}", file=sys.stderr)
            return 1
        if um.get("abi_version") and um.get("abi_version") != ABI_VERSION:
            print(f"bag-ffi-link: input {p} abi_version {um.get('abi_version')!r} != {ABI_VERSION}", file=sys.stderr)
            return 1
        if kind == "object":
            fmt = detect_object_format(p)
            want_fmt = "coff-amd64" if target == "x86_64-windows" else "elf64"
            if fmt != want_fmt:
                print(f"bag-ffi-link: object {p} format {fmt} != {want_fmt}", file=sys.stderr)
                return 1
            defined, _ = extract_object_symbols(p)
            if any(s.endswith(DEBUG_HOOK_SUFFIXES) for s in defined):
                any_fault = True
        if um.get("fault_injection"):
            any_fault = True
        if any_fault and not args.allow_test_fault_injection:
            print(f"bag-ffi-link: refusing fault-injection test input {p} in production link", file=sys.stderr)
            return 1
        for s in um.get("ffi_allow") or []:
            if s not in all_ffi_allow:
                all_ffi_allow.append(s)
        if ("foreign" in (um.get("allow") or um.get("allowed_services") or [])) or um.get("foreign_effects") or um.get("ffi_allow"):
            any_foreign = True
        if um.get("lib_prefix"):
            lib_prefixes.append(um["lib_prefix"])
        if um.get("source_sha256"):
            source_shas.append(um["source_sha256"])
        if um.get("compiler_sha256"):
            compiler_shas.append(um["compiler_sha256"])
        profiles.add(um.get("profile") or um.get("execution_profile") or "bounded")
        if um.get("header"):
            headers.append(um["header"])
        bag_inputs.append({"kind": kind, "path": str(p), "sha256": up["sha256"], "manifest_path": up["manifest_path"]})

    foreign_deps = []
    for dp in args.foreign_dep or []:
        fp = Path(dp).resolve()
        if not fp.is_file():
            print(f"bag-ffi-link: missing foreign dependency {fp}", file=sys.stderr)
            return 2
        foreign_deps.append({"path": str(fp), "sha256": sha256_file(fp), "bytes": fp.stat().st_size, "format": detect_object_format(fp)})
        any_foreign = True

    linker_info = probe_tool_version(args.linker)
    extra = list(args.extra_args or [])
    if extra and extra[0] == "--":
        extra = extra[1:]
    largs = list(args.linker_arg or []) + extra
    argv = [args.linker] + largs
    recorded = {b["path"]: b["kind"] for b in bag_inputs}
    recorded.update({d["path"]: "foreign dependency" for d in foreign_deps})
    link_cwd = Path.cwd().resolve()
    bind_errs, system_libs = reconcile_link_argv(target, largs, recorded, out, link_cwd)
    if target == "x86_64-windows":
        bind_errs += lib_search_errors(args.linker, os.environ.get("LIB"))
    if bind_errs:
        for e in bind_errs:
            print(f"bag-ffi-link: {e}", file=sys.stderr)
        return 1
    # A stale output from an earlier build must never be recorded as this link's result.
    if out.exists():
        try:
            out.unlink()
        except OSError as exc:
            print(f"bag-ffi-link: cannot remove pre-existing output {out}: {exc}", file=sys.stderr)
            return 1
    link_env, env_removed = linker_environment()
    r = subprocess.run(argv, capture_output=True, env=link_env, cwd=link_cwd)
    if r.returncode != 0 or not out.is_file():
        print(f"bag-ffi-link: linker failed (rc={r.returncode}): {(r.stdout + r.stderr).decode(errors='replace')[-600:]}", file=sys.stderr)
        return 5
    # Inputs are re-hashed after linking: a change while the linker ran is a failure.
    for rec in bag_inputs + foreign_deps:
        if sha256_file(Path(rec["path"])) != rec["sha256"]:
            print(f"bag-ffi-link: input {rec['path']} changed while linking", file=sys.stderr)
            return 1

    record = {
        "manifest_version": MANIFEST_VERSION,
        "kind": "link",
        "abi_version": ABI_VERSION,
        "target": target,
        "profile": sorted(profiles)[0] if len(profiles) == 1 else "mixed",
        "profiles": sorted(profiles),
        "lib_prefix": lib_prefixes[0] if len(lib_prefixes) == 1 else "",
        "lib_prefixes": lib_prefixes,
        "source_sha256": source_shas[0] if len(source_shas) == 1 else None,
        "source_sha256s": source_shas,
        "compiler_sha256": compiler_shas[0] if len(compiler_shas) == 1 else None,
        "compiler_sha256s": compiler_shas,
        "ffi_allow": all_ffi_allow,
        "foreign_effects": any_foreign,
        "foreign_effects_disclosure": FOREIGN_DISCLOSURE if any_foreign else "no_foreign_dependencies_linked",
        "fault_injection": any_fault,
        "bag_inputs": bag_inputs,
        "headers": headers,
        "foreign_dependencies": foreign_deps,
        "system_libraries": system_libs,
        "argv_bound_to_inputs": True,
        "linker_cwd": str(link_cwd),
        "linker_env_removed": env_removed,
        "linker_lib_search_env": os.environ.get("LIB") if target == "x86_64-windows" else None,
        "external_tool": {
            "role": "linker",
            **linker_info,
            "argv": argv,
            "options": largs,
        },
        "output": str(out),
        "output_sha256": sha256_file(out),
        "output_bytes": out.stat().st_size,
        "time_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    }
    man_out.write_text(json.dumps(record, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return 0


def verify_manifest(man_path: Path, require_production: bool = True) -> list[str]:
    errs: list[str] = []
    try:
        m = load_json_manifest(man_path)
    except ValueError as exc:
        return [str(exc)]

    if m.get("manifest_version") != MANIFEST_VERSION:
        errs.append(f"invalid manifest_version {m.get('manifest_version')!r} (expected {MANIFEST_VERSION!r})")
    if m.get("abi_version") != ABI_VERSION:
        errs.append(f"invalid abi_version {m.get('abi_version')!r} (expected {ABI_VERSION!r})")
    kind = m.get("kind")
    if kind not in {"archive", "link"}:
        errs.append(f"invalid kind {kind!r}")
    target = m.get("target")
    if target not in VALID_TARGETS:
        errs.append(f"invalid target {target!r}")
    for req in ("profile", "compiler_sha256", "foreign_effects_disclosure", "external_tool", "output", "output_sha256"):
        if req not in m or m[req] in (None, ""):
            if req == "compiler_sha256" and m.get("compiler_sha256s"):
                continue
            errs.append(f"missing required field '{req}'")
    if m.get("foreign_effects") and "unsandboxed" not in str(m.get("foreign_effects_disclosure", "")).lower() and "without sandboxing" not in str(m.get("foreign_effects_disclosure", "")).lower():
        errs.append("foreign_effects=true requires explicit non-sandboxing foreign_effects_disclosure")

    if require_production and m.get("fault_injection"):
        errs.append("fault_injection=true artifact rejected as production build")

    # Verify external tool attribution
    et = m.get("external_tool")
    if not isinstance(et, dict):
        errs.append("external_tool must be an object")
    else:
        want_role = "archiver" if kind == "archive" else "linker"
        if et.get("role") != want_role:
            errs.append(f"external_tool.role {et.get('role')!r} != {want_role!r}")
        if not et.get("tool") or not et.get("version") or not isinstance(et.get("argv"), list) or not et["argv"]:
            errs.append("external_tool missing tool/version/argv attribution")
        elif et["argv"][0] != et["tool"]:
            errs.append(f"external_tool.argv[0] {et['argv'][0]!r} does not match external_tool.tool {et['tool']!r}")
        elif kind == "link" and target in VALID_TARGETS:
            # R4-F13: the recorded inputs and output must be exactly those the recorded linker argv used.
            if m.get("argv_bound_to_inputs") is not True:
                errs.append("link manifest does not record argv-to-input binding (argv_bound_to_inputs)")
            rec = {str(Path(b.get("path", "")).resolve()): b.get("kind", "input") for b in (m.get("bag_inputs") or [])}
            rec.update({str(Path(d.get("path", "")).resolve()): "foreign dependency" for d in (m.get("foreign_dependencies") or [])})
            lcwd = Path(m["linker_cwd"]) if m.get("linker_cwd") else None
            if lcwd is None:
                errs.append("link manifest does not record linker_cwd")
            if not isinstance(m.get("linker_env_removed"), list):
                errs.append("link manifest does not record linker environment sanitisation")
            berrs, _ = reconcile_link_argv(target, list(et["argv"][1:]), rec, Path(str(m.get("output", ""))).resolve(), lcwd)
            if target == "x86_64-windows":
                berrs += lib_search_errors(et["tool"], m.get("linker_lib_search_env"))
            errs.extend(f"argv binding: {e}" for e in berrs)
        rp = et.get("resolved_path")
        if et.get("sha256") and rp and Path(rp).is_file():
            disk_tool_sha = sha256_file(Path(rp))
            if disk_tool_sha != et["sha256"]:
                errs.append(f"external_tool binary hash changed on disk for {rp}")

    # Verify output hash on disk
    out_p = Path(m["output"]) if m.get("output") else None
    if out_p is None or not out_p.is_file():
        errs.append(f"output artifact missing on disk: {out_p}")
    else:
        disk_out = sha256_file(out_p)
        if disk_out != m.get("output_sha256"):
            errs.append(f"stale manifest: output {out_p} hash {disk_out} != manifest {m.get('output_sha256')}")

    # Verify object / bag_inputs / header / foreign dependencies
    want_obj_fmt = "coff-amd64" if target == "x86_64-windows" else "elf64"
    allow_set = set(m.get("ffi_allow") or [])
    known_rt_imports = {"VirtualAlloc", "VirtualFree", "VirtualQuery", "GetCurrentThreadId", "GetStdHandle", "WriteFile", "ReadFile", "ExitProcess"}

    def check_obj_file(p: Path, recorded_sha: str, label: str):
        if not p.is_file():
            errs.append(f"{label} missing on disk: {p}")
            return
        dsha = sha256_file(p)
        if dsha != recorded_sha:
            errs.append(f"{label} hash mismatch for {p}: disk={dsha}, manifest={recorded_sha}")
        fmt = detect_object_format(p)
        if fmt != want_obj_fmt:
            errs.append(f"{label} format {fmt} mismatches target {target} (expected {want_obj_fmt})")
        defined, undefined = extract_object_symbols(p)
        if require_production and any(s.endswith(DEBUG_HOOK_SUFFIXES) for s in defined):
            errs.append(f"{label} {p} contains debug/fault-injection hooks in production artifact")
        # Every non-Windows-IAT undefined symbol in a Bag object must be in ffi_allow
        for sym in sorted(undefined):
            if sym.startswith("__imp_") or sym in known_rt_imports:
                continue
            if sym not in allow_set:
                errs.append(f"{label} {p} imports unauthorized symbol '{sym}' not in manifest ffi_allow")

    if kind == "archive":
        obj_rec = m.get("object")
        if not isinstance(obj_rec, dict) or not obj_rec.get("path") or not obj_rec.get("sha256"):
            errs.append("archive manifest missing object record")
        else:
            check_obj_file(Path(obj_rec["path"]), obj_rec["sha256"], "object")
        hdr = m.get("header")
        if hdr is not None:
            hp = Path(hdr["path"])
            if not hp.is_file():
                errs.append(f"header missing on disk: {hp}")
            else:
                if sha256_file(hp) != hdr.get("sha256"):
                    errs.append(f"header hash mismatch for {hp}")
                if m.get("lib_prefix"):
                    errs.extend(check_header_prefix(hp, m["lib_prefix"]))
    elif kind == "link":
        for bi in m.get("bag_inputs") or []:
            bp = Path(bi["path"])
            if bi.get("kind") == "object":
                check_obj_file(bp, bi["sha256"], "bag_input.object")
            else:
                if not bp.is_file():
                    errs.append(f"bag_input.archive missing on disk: {bp}")
                elif sha256_file(bp) != bi["sha256"]:
                    errs.append(f"bag_input.archive hash mismatch for {bp}")
        for hdr in m.get("headers") or []:
            hp = Path(hdr["path"])
            if not hp.is_file() or sha256_file(hp) != hdr.get("sha256"):
                errs.append(f"linked header hash mismatch or missing: {hp}")

    for dep in m.get("foreign_dependencies") or []:
        dp = Path(dep["path"])
        if not dp.is_file():
            errs.append(f"foreign dependency missing on disk: {dp}")
        else:
            dsha = sha256_file(dp)
            if dsha != dep.get("sha256"):
                errs.append(f"foreign dependency changed after hashing: {dp} disk={dsha} manifest={dep.get('sha256')}")

    return errs


def cmd_verify(args) -> int:
    errs = verify_manifest(Path(args.manifest).resolve(), require_production=args.require_production)
    if errs:
        for e in errs:
            print(f"FAIL: {e}", file=sys.stderr)
        return 1
    print(f"OK: verified {args.manifest}")
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="Bag-Lang explicit opt-in FFI archive/link/manifest tool")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_arc = sub.add_parser("archive")
    p_arc.add_argument("--object", required=True)
    p_arc.add_argument("--object-manifest")
    p_arc.add_argument("--header")
    p_arc.add_argument("--archiver", required=True)
    p_arc.add_argument("--target", choices=sorted(VALID_TARGETS))
    p_arc.add_argument("--out", required=True)
    p_arc.add_argument("--manifest")
    p_arc.add_argument("--allow-test-fault-injection", action="store_true")

    p_lnk = sub.add_parser("link")
    p_lnk.add_argument("--object", action="append", default=[])
    p_lnk.add_argument("--archive", action="append", default=[])
    p_lnk.add_argument("--input-manifest", action="append", default=[])
    p_lnk.add_argument("--foreign-dep", action="append", default=[])
    p_lnk.add_argument("--linker", required=True)
    p_lnk.add_argument("--linker-arg", action="append", default=[])
    p_lnk.add_argument("--target", required=True, choices=sorted(VALID_TARGETS))
    p_lnk.add_argument("--out", required=True)
    p_lnk.add_argument("--manifest")
    p_lnk.add_argument("--allow-test-fault-injection", action="store_true")
    p_lnk.add_argument("extra_args", nargs=argparse.REMAINDER)

    p_ver = sub.add_parser("verify")
    p_ver.add_argument("manifest")
    p_ver.add_argument("--require-production", action="store_true", default=True)
    p_ver.add_argument("--allow-test-fault-injection", dest="require_production", action="store_false")

    args = ap.parse_args(argv)
    if args.cmd == "archive":
        return cmd_archive(args)
    if args.cmd == "link":
        return cmd_link(args)
    return cmd_verify(args)


if __name__ == "__main__":
    sys.exit(main())
