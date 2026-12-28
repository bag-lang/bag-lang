#!/usr/bin/env python3
"""Fetch and verify the pinned Zig for Linux (R51-F03). Only the installed language server is built with it.

    linux_toolchain.py --dest DIR [--archive FILE] [--github-env]

Prints the path of the verified `zig`. Give it to a qualification run as BAG_PINNED_ZIG; --github-env does that for
the later steps of a GitHub job. It is not put on PATH: the other Linux tests keep the compiler they are given.

The rules are those of windows-toolchain.ps1. The manifest in the repository is the only authority. An installed tree is
used again only if its recomputed digest matches and it holds no link. Otherwise the archive (--archive, or a download)
is checked, unpacked beside it and checked again, and only then takes its place. A failure leaves the old tree alone.
"""
import argparse
import hashlib
import json
import os
import pathlib
import shutil
import sys
import tarfile
import tempfile
import urllib.request

MANIFEST = pathlib.Path(__file__).resolve().parent / "linux-toolchain-manifest.json"


class ToolchainError(Exception):
    pass


def file_sha(path):
    with open(path, "rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def tree_digest(root):
    """SHA-256 over '<relative path> <sha256>' lines in ordinal path order."""
    root = pathlib.Path(root)
    paths = list(root.rglob("*"))
    for p in [root, *paths]:
        if p.is_symlink() or not (p.is_file() or p.is_dir()):
            raise ToolchainError(f"not a plain file or directory: {p}")
    files = sorted((p.relative_to(root).as_posix(), p) for p in paths if p.is_file())
    return hashlib.sha256("".join(f"{r} {file_sha(p)}\n" for r, p in files).encode("utf-8")).hexdigest()


def verified(root, tool):
    try:
        return root.is_dir() and tree_digest(root) == tool["extracted_tree_sha256"]
    except (OSError, ToolchainError):
        return False


def install(tool, dest, archive=None):
    """Path of the tool's program under `dest`, fetched only if no verified tree is there."""
    dest = pathlib.Path(dest).resolve()
    dest.mkdir(parents=True, exist_ok=True)
    final = dest / tool["name"]
    if not verified(final, tool):
        with tempfile.TemporaryDirectory(dir=dest, prefix=".staging-") as td:
            td = pathlib.Path(td)
            if archive is None:
                archive = td / "archive"
                with urllib.request.urlopen(tool["url"], timeout=60) as r, open(archive, "wb") as f:
                    shutil.copyfileobj(r, f)
            got = file_sha(archive)
            if got != tool["archive_sha256"]:
                raise ToolchainError(f"archive SHA-256 is {got}, expected {tool['archive_sha256']}")
            tree = td / "tree"
            with tarfile.open(archive, "r:xz") as t:
                t.extractall(tree, filter="data")
            got = tree_digest(tree)
            if got != tool["extracted_tree_sha256"]:
                raise ToolchainError(f"extracted tree SHA-256 is {got}, expected {tool['extracted_tree_sha256']}")
            if final.exists() or final.is_symlink():
                os.replace(final, td / "old")
            os.replace(tree, final)
    return final / tool["bin"]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--dest", required=True)
    ap.add_argument("--archive", type=pathlib.Path)
    ap.add_argument("--github-env", action="store_true")
    a = ap.parse_args(argv)
    m = json.loads(MANIFEST.read_text(encoding="utf-8"))
    if m.get("schema") != "bag-lang-linux-toolchain-manifest/1" or m.get("platform") != "linux" or len(m["tools"]) != 1:
        raise ToolchainError("not the Linux toolchain manifest")
    zig = install(m["tools"][0], a.dest, a.archive)
    if a.github_env:
        with open(os.environ["GITHUB_ENV"], "a", encoding="utf-8") as f:
            f.write(f"BAG_PINNED_ZIG={zig}\n")
    print(zig)


if __name__ == "__main__":
    try:
        main()
    except (ToolchainError, OSError, tarfile.TarError) as ex:
        sys.exit(f"linux_toolchain: {ex}")
