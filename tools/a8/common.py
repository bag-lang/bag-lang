"""A8 Phase I (#148) qualification helpers: compiler builds, PE/ELF section inventories, hashing.

Orchestration only: every image is produced by the Bag-Lang native compiler.
"""
import hashlib, json, os, pathlib, struct, subprocess, sys

REPO = pathlib.Path(__file__).resolve().parents[2]
WORK = pathlib.Path(os.environ.get("A8_WORK", REPO.parent / "a8-work"))
HOST_TARGET = "x86_64-windows" if os.name == "nt" else "x86_64-linux"
EXE = ".exe" if os.name == "nt" else ""
BAGC = REPO / "tools/b9/bagc_native.py"


def sha(data):
    return hashlib.sha256(data).hexdigest()


def read_retry(p, tries=20):
    """Read a just-written image; a host scanner may briefly hold it open (EINVAL/EACCES on Windows)."""
    import time
    for k in range(tries):
        try:
            return pathlib.Path(p).read_bytes()
        except OSError:
            if k == tries - 1:
                raise
            time.sleep(0.25)


def _scanner_detected(path):
    """Read-only query of the host scanner's own detection log (Windows Defender, Get-MpThreatDetection):
    does it name this file? Nothing is changed in the scanner's configuration."""
    import time
    want = str(pathlib.Path(path).resolve()).lower()
    for _ in range(3):
        try:
            q = subprocess.run(["powershell", "-NoProfile", "-Command",
                                "Get-MpThreatDetection | ForEach-Object { $_.Resources }"],
                               capture_output=True, text=True, timeout=60)
        except (OSError, subprocess.TimeoutExpired):
            return False
        if any(want in line.lower() for line in q.stdout.splitlines()):
            return True
        time.sleep(1.0)
    return False


def blocked_by_host_scanner(exc, path=None):
    """True only when the host security software refused the file (A8-P1-FAILURE-LOG F-03):
    executing it gives Windows ERROR_VIRUS_INFECTED (225); reading it gives EINVAL (22) with no
    Windows error code, which counts only if the scanner's detection log names that exact file.
    Any other failure (for example a malformed image, WinError 193/216) is a failure of the image,
    never environmental (review R-03)."""
    if getattr(exc, "winerror", None) == 225:
        return True
    if os.name == "nt" and path is not None and getattr(exc, "errno", None) == 22 and getattr(exc, "winerror", None) is None:
        return _scanner_detected(path)
    return False


def sha_file(p):
    return sha(read_retry(p))


def native_env():
    if os.name == "nt":
        return {"SYSTEMROOT": os.environ["SYSTEMROOT"]}
    return {}


def assemble(driver="native", repo=REPO):
    """The concatenated compiler source for a driver (tools/selfhost/build_selfhost.sh order)."""
    parts = sorted((repo / "selfhost/src").glob("*.bag"))
    if driver == "native":
        parts += sorted((repo / "selfhost/native").glob("*.bag"))
    return b"".join(p.read_bytes() for p in parts) + (repo / f"selfhost/drivers/{driver}.bag").read_bytes()


def run_compiler(compiler, header, source, timeout=1800):
    """(returncode, stdout, stderr) of one native-compiler process with an empty environment."""
    p = subprocess.run([str(compiler)], input=header.encode() + source, capture_output=True,
                       env=native_env(), timeout=timeout)
    return p.returncode, p.stdout, p.stderr


def header_for(target=HOST_TARGET, general=False, allow=(), opt=None, report=False):
    h = f"target {target}\n"
    if general:
        h += "profile general\n"
    if allow:
        h += "allow " + " ".join(allow) + "\n"
    if opt is not None:
        h += "optimize " + opt + "\n"
        if report:
            h += "optreport\n"
    return h


def parse_report(stderr):
    """The `optreport` lines: summary dict and {name: (index, disposition)}."""
    summary, fns = None, {}
    for line in stderr.decode(errors="replace").splitlines():
        if line.startswith("opt pass reach "):
            w = line.split()
            summary = {w[i]: int(w[i + 1]) for i in range(3, len(w) - 1, 2)}
        elif line.startswith("opt fn "):
            _, _, idx, disp, name = line.split(" ", 4)
            fns[name] = (int(idx), disp)
    return summary, fns


def pe_sections(data):
    """PE section inventory: name -> (virtual_size, raw_size); plus headers size and import count."""
    if data[:2] != b"MZ":
        return None
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    nsec = struct.unpack_from("<H", data, pe + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe + 20)[0]
    opt = pe + 24
    hdr_size = struct.unpack_from("<I", data, opt + 60)[0]
    sec = opt + opt_size
    out = {"headers": hdr_size, "sections": {}}
    for k in range(nsec):
        b = sec + 40 * k
        name = data[b:b + 8].rstrip(b"\0").decode()
        vsize, va, rsize, rptr = struct.unpack_from("<IIII", data, b + 8)
        out["sections"][name] = {"virtual_size": vsize, "raw_size": rsize}
    return out


def elf_sections(data):
    """ELF program-header inventory (the native images have segments, no section table)."""
    if data[:4] != b"\x7fELF":
        return None
    phoff = struct.unpack_from("<Q", data, 0x20)[0]
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    segs = []
    for k in range(phnum):
        b = phoff + k * phentsize
        ptype, flags, off, va, pa, filesz, memsz = struct.unpack_from("<IIQQQQQ", data, b)
        segs.append({"type": ptype, "flags": flags, "filesz": filesz, "memsz": memsz})
    return {"segments": segs}


def image_inventory(data):
    inv = {"bytes": len(data), "sha256": sha(data)}
    pe = pe_sections(data)
    if pe:
        inv["pe"] = pe
    el = elf_sections(data)
    if el:
        inv["elf"] = el
    return inv


def dump(path, obj):
    path = pathlib.Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    import time
    for k in range(20):  # a host scanner may briefly hold a just-written file open (EINVAL on Windows)
        try:
            path.write_text(json.dumps(obj, indent=2, sort_keys=False) + "\n", encoding="utf-8")
            return
        except OSError:
            if k == 19:
                raise
            time.sleep(0.5)
