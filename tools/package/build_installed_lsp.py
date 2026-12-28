"""Build and compare installed native servers using both accepted compilers."""
import argparse
import json
import os
import platform
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/a10/phase2"))
from lsp_build import DRIVER, EXE, TARGET, common, lsp_parts, lsp_preserve, sha


def run(*cmd, **kw):
    subprocess.run(cmd, check=True, **kw)


STUB = b"fn rc_install(dst: []mut u8) -> i64 { return 0; }"
HOOK = b'extern "C" fn rc_install(dst: []mut u8) -> i64;'
HELPER = ROOT / "tools/package/lsp_install.c"


IMPORTS = ROOT / "tools/package/kernel32.def"
# The C helper and the final link use only the pinned Zig, so a server is the same file on every machine (R51-F03).
# These are the files it makes. A wrong compiler, or a changed helper without a new entry here, stops the build.
HELPER_OBJECT_SHA256 = {"x86_64-windows": "e0edcda021f6c3c6f0315d69e31b20d160015593dfe9db1c0eedebc3fe1996db",
                        "x86_64-linux": "5a3da773fd9cfd3481073b32bfde588b34e21fe831760ed80ea9c1ee066bdb5f"}
IMPORT_LIBRARY_SHA256 = "333b82215a194ab83ac0a6de407aaeeebc01e6a83123b96abb467dc0772f5e45"
_zig = None


def pinned_zig():
    """The pinned Zig: BAG_PINNED_ZIG (tools/ci/linux_toolchain.py), else `zig` on PATH. Any other version is refused."""
    global _zig
    if _zig is None:
        tools = json.loads((ROOT / "tools/ci/windows-toolchain-manifest.json").read_text(encoding="utf-8"))["tools"]
        want = next(t["version"] for t in tools if t["name"] == "zig")
        zig = os.environ.get("BAG_PINNED_ZIG") or shutil.which("zig")
        if not zig:
            raise RuntimeError(f"Zig {want} is needed: put it on PATH, or on Linux run tools/ci/linux_toolchain.py and set BAG_PINNED_ZIG")
        got = subprocess.run([zig, "version"], capture_output=True, text=True, check=True).stdout.strip()
        if got != want:
            raise RuntimeError(f"{zig} is Zig {got}, not the pinned {want}")
        _zig = zig
    return _zig


def expect(path, want):
    got = sha(path.read_bytes())
    if got != want:
        raise RuntimeError(f"{path.name} is {got}, expected {want}: not the pinned compiler, or a changed input")


def build_helper(d):
    c = d / "install.o"
    windows = TARGET == "x86_64-windows"
    # The object would otherwise hold the name of a temporary file.
    name = ["-Xclang", "-object-file-name=lsp_install.o"] if windows else []
    run(pinned_zig(), "cc", "-target", TARGET + ("-gnu" if windows else "-musl"), "-mcpu=baseline", "-O2", "-g0", *name,
        "-c", HELPER, "-o", c)
    expect(c, HELPER_OBJECT_SHA256[TARGET])
    if windows:
        lib = c.with_name("kernel32.lib")
        run(pinned_zig(), "dlltool", "-m", "i386:x86-64", "-d", IMPORTS, "-l", lib)
        expect(lib, IMPORT_LIBRARY_SHA256)
    return c


def build_image(compiler, bag, obj, helper_obj, out, profile, level, **kw):
    """One server image. Returns the compiler's record of what it optimized."""
    run(sys.executable, DRIVER, "build", bag, "-o", obj, "--backend", "native",
        "--compiler", compiler.resolve(), "--profile", profile, "--target", TARGET,
        "--allow", "files,foreign", "--emit", "object", "--ffi-allow", "rc_install", "-O", level, **kw)
    opt = json.loads(Path(str(obj) + ".manifest.json").read_bytes())["optimization"]
    if opt["level"] != "O" + level or (level == "3" and not opt.get("summary")):
        raise ValueError(opt)
    if EXE:
        run(pinned_zig(), "lld-link", "/timestamp:0", "/entry:bag_start", "/subsystem:console",
            "/stack:67108864", "/out:" + str(out), obj, helper_obj, helper_obj.with_name("kernel32.lib"), **kw)
    else:
        run(pinned_zig(), "ld.lld", "-static", "--build-id=none", "-z", "noexecstack", "-e", "bag_start",
            obj, helper_obj, "-o", out, **kw)
    return opt


def main():
    ap = argparse.ArgumentParser()
    for arg in ("o0", "o3", "work", "out"):
        ap.add_argument("--" + arg, required=True, type=Path)
    a = ap.parse_args()
    w = a.work.resolve()
    w.mkdir(parents=True, exist_ok=True)
    src = b"".join(p.read_bytes() for p in lsp_parts())
    if src.count(STUB) != 1:
        raise ValueError("installation hook missing or ambiguous")
    bag = w / "installed.bag"
    bag.write_bytes(src.replace(STUB, HOOK))
    # REL-07: the public source has no history; its manifest names the revision and every file.
    exported = ROOT / "PUBLIC-EXPORT.json"
    identity = dict(public_export_sha256=sha(exported.read_bytes())) if exported.is_file() else common.source_identity()
    record = dict(source_identity=identity, host=platform.platform(), target=TARGET,
                  helper_sha256=sha(HELPER.read_bytes()), source_sha256=sha(bag.read_bytes()),
                  driver_sha256=sha(DRIVER.read_bytes()),
                  toolchain=dict(zig_version=subprocess.run([pinned_zig(), "version"], capture_output=True, text=True, check=True).stdout.strip(),
                                 zig_sha256=sha(Path(pinned_zig()).read_bytes()), helper_object_sha256=HELPER_OBJECT_SHA256[TARGET],
                                 imports_sha256=sha(IMPORTS.read_bytes())),
                  images=[], canonical_images={})
    for label, compiler in (("o0", a.o0), ("o3", a.o3)):
        d = w / label
        d.mkdir(exist_ok=True)
        c = build_helper(d)
        for profile in ("general", "bounded"):
            for level in ("0", "3"):
                key = profile + "-O" + level
                obj = d / (key + ".o")
                out = d / ("bag-lsp-" + key + EXE)
                opt = build_image(compiler, bag, obj, c, out, profile, level)
                rc, so = lsp_preserve.smoke(out)
                if rc or so.count(b"Content-Length:") < 4:
                    raise RuntimeError((key, rc, so[:200]))
                row = dict(path=str(out), sha256=sha(out.read_bytes()), bytes=out.stat().st_size,
                           compiler_sha256=sha(compiler.read_bytes()), object_sha256=sha(obj.read_bytes()),
                           smoke_sha256=sha(so), optimization=opt)
                record["images"].append(row)
                canon = record["canonical_images"]
                if label == "o3" and canon[key]["sha256"] != row["sha256"]:
                    raise ValueError("image mismatch " + key)
                canon[key] = row
                print(key, row["sha256"], flush=True)
    a.out.write_text(json.dumps(record, indent=1) + "\n", encoding="utf8")


if __name__ == "__main__":
    main()
