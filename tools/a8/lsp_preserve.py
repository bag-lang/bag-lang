#!/usr/bin/env python3
"""A8 Phase I native LSP preservation (#148).

    lsp_preserve.py --frozen-lsp EXE --frozen DIR --new DIR [--out JSON]

Rebuilds selfhost/drivers/lsp.bag (profile general, allow files, lib/sys appended, as the
A6P3 package) with the frozen compiler and with the A8 compiler at default, O0 and O1, and
checks: frozen rebuild == packaged bag-lsp; A8 default == O0 == frozen (byte identity); O1
size and eliminated functions; and an O0/O1 protocol smoke (initialize, didOpen of a valid
and an invalid document, shutdown, exit) with identical responses.
"""
import argparse, json, pathlib, subprocess, sys
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from common import *  # noqa


def lsp_source():
    parts = sorted((REPO / "selfhost/src").glob("*.bag")) + sorted((REPO / "selfhost/modules").glob("*.bag")) + \
        sorted((REPO / "selfhost/lsp").glob("*.bag")) + [REPO / "selfhost/drivers/lsp.bag"]
    src = b"".join(p.read_bytes() for p in parts)
    for p in (REPO / "lib/sys/00-sys.bag", REPO / "lib/sys/files.bag"):
        if not src.endswith(b"\n"):
            src += b"\n"
        src += p.read_bytes()
    return src


def frame(obj):
    body = json.dumps(obj).encode()
    return b"Content-Length: %d\r\n\r\n" % len(body) + body


def smoke(exe):
    msgs = [
        {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"processId": None, "rootUri": None, "capabilities": {}}},
        {"jsonrpc": "2.0", "method": "initialized", "params": {}},
        {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {
            "uri": "file:///a8/ok.bag", "languageId": "bag", "version": 1, "text": "fn main() -> i64 { return 0; }\n"}}},
        {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {
            "uri": "file:///a8/bad.bag", "languageId": "bag", "version": 1, "text": "fn main() -> i64 { return true; }\n"}}},
        {"jsonrpc": "2.0", "id": 2, "method": "textDocument/documentSymbol", "params": {"textDocument": {"uri": "file:///a8/ok.bag"}}},
        {"jsonrpc": "2.0", "id": 3, "method": "shutdown", "params": None},
        {"jsonrpc": "2.0", "method": "exit", "params": None},
    ]
    p = subprocess.run([str(exe)], input=b"".join(frame(m) for m in msgs), capture_output=True, timeout=120)
    return p.returncode, p.stdout


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--frozen-lsp", type=pathlib.Path, required=True)
    ap.add_argument("--frozen", type=pathlib.Path, required=True)
    ap.add_argument("--new", type=pathlib.Path, required=True)
    ap.add_argument("--out", type=pathlib.Path)
    a = ap.parse_args()
    src = lsp_source()
    h = lambda opt=None: header_for(general=True, allow=("files",), opt=opt, report=opt == "reach")
    res = {"compiler": sha_file(a.new / f"bagc-native{EXE}"), "source_sha256": sha(src), "packaged_frozen_lsp": sha_file(a.frozen_lsp)}
    imgs = {}
    for lane, comp, opt in (("frozen", a.frozen / f"bagc-native{EXE}", None), ("default", a.new / f"bagc-native{EXE}", None),
                            ("O0", a.new / f"bagc-native{EXE}", "none"), ("O1", a.new / f"bagc-native{EXE}", "reach")):
        rc, so, se = run_compiler(comp, h(opt), src)
        imgs[lane] = so
        res[lane] = {"rc": rc, "sha256": sha(so), "bytes": len(so)}
        if lane == "O1":
            res["O1"]["summary"], _ = parse_report(se)
    res["frozen rebuild == packaged bag-lsp"] = res["frozen"]["sha256"] == res["packaged_frozen_lsp"]
    res["default == O0 == frozen"] = res["frozen"]["sha256"] == res["default"]["sha256"] == res["O0"]["sha256"]
    out = WORK / "lsp"
    out.mkdir(parents=True, exist_ok=True)
    runs = {}
    for lane in ("O0", "O1"):
        exe = out / f"bag-lsp-{lane}{EXE}"
        exe.write_bytes(imgs[lane])
        if os.name != "nt":
            os.chmod(exe, 0o755)
        try:
            runs[lane] = smoke(exe)
        except OSError as exc:
            if not blocked_by_host_scanner(exc):  # review R-03: only F-03 is environmental
                raise
            runs[lane] = ("env", str(exc))
    res["smoke_rc"] = {k: v[0] for k, v in runs.items()}
    res["smoke_O0_response_sha256"] = sha(runs["O0"][1]) if runs["O0"][0] != "env" else None
    res["O0/O1 protocol responses identical"] = runs["O0"] == runs["O1"]
    res["smoke_has_diagnostic"] = b"publishDiagnostics" in (runs["O0"][1] if runs["O0"][0] != "env" else b"")
    for k, v in res.items():
        print(k, v)
    if a.out:
        dump(a.out, res)


if __name__ == "__main__":
    main()
