#!/usr/bin/env python3
# Copyright (C) 2026 ANYRAID-PROBE contributors
# This file may be distributed under the terms of the GNU GPLv3 license.
"""Reject foreign file types and broken local Markdown links in tracked sources."""
from pathlib import Path
import re
import subprocess
import sys
from urllib.parse import unquote, urlsplit

ROOT = Path(__file__).resolve().parents[1]
NAMES = {".gitattributes", ".gitignore", "COPYING", "Kconfig", "Makefile"}
EXTENSIONS = {".c", ".h", ".md", ".py", ".patch", ".config", ".cfg", ".yml"}
LINK = re.compile(r"\[[^\]\n]*\]\(([^)\s]+)\)")


def main():
    files = subprocess.check_output(["git", "ls-files", "-z"], cwd=ROOT)
    tracked = {ROOT / f for f in files.decode("utf-8").split("\0") if f}
    dirs = {p for path in tracked for p in path.parents if ROOT in p.parents}
    errors = []
    links = 0
    for path in sorted(tracked):
        name = path.relative_to(ROOT)
        if (path.is_symlink() or not path.is_file()
                or (path.name not in NAMES and path.suffix not in EXTENSIONS)):
            errors.append(f"{name}: expected a regular source or documentation file")
            continue
        data = path.read_bytes()
        if b"\0" in data or not data.endswith(b"\n") or b"\r" in data:
            errors.append(f"{name}: expected UTF-8 text with LF endings")
            continue
        text = data.decode("utf-8")
        if path.suffix != ".md":
            continue
        for link in LINK.findall(text):
            url = urlsplit(link)
            if url.scheme or not url.path:
                continue
            target = (path.parent / unquote(url.path)).resolve()
            links += 1
            if target not in tracked and target not in dirs and target != ROOT:
                errors.append(f"{name}: missing tracked target {link}")
    if errors:
        sys.exit("\n".join(errors))
    print(f"Checked {len(tracked)} text files and {links} local links")


if __name__ == "__main__":
    main()
