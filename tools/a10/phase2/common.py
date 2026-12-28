"""Shared helpers for the A10 Phase II harnesses."""
from __future__ import annotations

import os
import re
import subprocess
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]


def _git_dir_args() -> list[str]:
    """This worktree's .git is a file naming a Windows gitdir (C:/...). Git under WSL cannot follow it (FAILURE-LOG H-06),
    so on Linux the gitdir is translated to its /mnt/<drive>/ form and passed explicitly."""
    dotgit = REPO / ".git"
    if os.name == "nt" or not dotgit.is_file():
        return []
    m = re.match(r"gitdir:\s*([A-Za-z]):[\\/](.*)", dotgit.read_text().strip())
    if not m:
        return []
    gitdir = f"/mnt/{m.group(1).lower()}/{m.group(2).replace(chr(92), '/')}"
    return ["--git-dir", gitdir, "--work-tree", str(REPO)]


def git(*args: str) -> str:
    """Run git for this repository; raise if it fails, so evidence never records an empty source identity."""
    p = subprocess.run(["git", *_git_dir_args(), "-C", str(REPO), *args], capture_output=True, text=True)
    out = p.stdout.strip()
    if p.returncode != 0 or not out:
        raise RuntimeError(f"git {' '.join(args)} failed: {p.stderr.strip()[:300]}")
    return out


def source_identity() -> dict:
    """Commit, tree and lib tree of the checkout, plus whether it has uncommitted changes (listed)."""
    status = subprocess.run(["git", *_git_dir_args(), "-C", str(REPO), "status", "--porcelain"],
                            capture_output=True, text=True).stdout.splitlines()
    return {"head": git("rev-parse", "HEAD"), "tree": git("rev-parse", "HEAD^{tree}"),
            "lib_tree": git("rev-parse", "HEAD:lib"), "uncommitted_paths": [l for l in status if l.strip()]}
