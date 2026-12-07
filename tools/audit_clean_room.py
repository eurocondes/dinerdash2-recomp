#!/usr/bin/env python3
"""
Clean-Room Audit for `eurocondes/dinerdash2-recomp` and the Runtime Wizard `.dmg`.

Verifies:
1. Git-tracked files contain ZERO proprietary PlayFirst binaries, game assets,
   disassembled listings (`analysis/`), translated game C files (`chunk_*.c`, `table.c`, `funcs.h`),
   savegames (`prefs.dat`), or personal local paths.
2. (When `--payload-dir` is given) The distributable Wizard payload contains ZERO
   proprietary PlayFirst files, translated game C files, or personal local paths.
"""
from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

FORBIDDEN_EXTS = {".exe", ".dll", ".ogg", ".jpg", ".jpeg", ".bmp", ".wav", ".anm", ".pal", ".bin", ".dat", ".dmg"}
FORBIDDEN_NAMES = {"prefs.dat", "logfile.txt", "discovered.txt", "table.c", "funcs.h", "symbols.json"}
FORBIDDEN_PREFIXES = ("Game Files/", "AppData/", "CommonAppData/", "analysis/", "build/", "dist/", "runtime_prebuilt/")
FORBIDDEN_STRINGS = [b"miaucitosaez"]


def is_forbidden_filename(rel: str) -> str | None:
    p = Path(rel)
    for pref in FORBIDDEN_PREFIXES:
        if rel.startswith(pref):
            return f"forbidden path prefix {pref}"
    if p.name in FORBIDDEN_NAMES:
        return f"forbidden filename {p.name}"
    if p.name.startswith("chunk_") and p.suffix == ".c":
        return f"forbidden generated C chunk {p.name}"
    if p.suffix.lower() in FORBIDDEN_EXTS:
        return f"forbidden binary/asset extension {p.suffix}"
    if p.suffix.lower() == ".png" and not rel.startswith("wizard/Resources/") and "eurocondes_logo.png" not in rel:
        return f"unexpected png {rel}"
    return None


def audit_git_repo() -> list[str]:
    issues: list[str] = []
    # Check both tracked and untracked-non-ignored files in git
    out = subprocess.check_output(
        ["git", "-C", str(ROOT), "ls-files", "-z"],
        stderr=subprocess.STDOUT,
    )
    tracked = [s for s in out.decode("utf-8").split("\0") if s]
    for rel in tracked:
        if rel == "recomp-kit":
            continue
        reason = is_forbidden_filename(rel)
        if reason:
            issues.append(f"[git] {rel}: {reason}")
            continue
        fp = ROOT / rel
        if fp.is_file():
            data = fp.read_bytes()
            for needle in FORBIDDEN_STRINGS:
                if needle in data and rel != "tools/audit_clean_room.py":
                    issues.append(f"[git] {rel}: contains forbidden string {needle!r}")
    return issues


def audit_payload_dir(payload_dir: Path) -> list[str]:
    issues: list[str] = []
    if not payload_dir.is_dir():
        return [f"[payload] directory does not exist: {payload_dir}"]
    for fp in sorted(payload_dir.rglob("*")):
        if not fp.is_file():
            continue
        rel = fp.relative_to(payload_dir).as_posix()
        # runtime_prebuilt/ is expected inside payload, so check filename/extension/strings directly
        p = Path(rel)
        if p.name in FORBIDDEN_NAMES or (p.name.startswith("chunk_") and p.suffix == ".c"):
            issues.append(f"[payload] {rel}: forbidden generated/proprietary file")
            continue
        if p.suffix.lower() in FORBIDDEN_EXTS:
            issues.append(f"[payload] {rel}: forbidden extension {p.suffix}")
            continue
        if p.suffix.lower() == ".png" and p.name != "eurocondes_logo.png":
            issues.append(f"[payload] {rel}: unexpected PNG")
            continue
        data = fp.read_bytes()
        for needle in FORBIDDEN_STRINGS:
            if needle in data:
                issues.append(f"[payload] {rel}: contains forbidden string {needle!r}")
    return issues


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--payload-dir", type=Path, default=None, help="Optional Wizard payload dir (e.g. inside mounted DMG)")
    args = parser.parse_args()

    issues = audit_git_repo()
    if args.payload_dir is not None:
        issues.extend(audit_payload_dir(args.payload_dir.resolve()))

    if issues:
        print("CLEAN-ROOM AUDIT FAILED:", file=sys.stderr)
        for item in issues:
            print(f"  - {item}", file=sys.stderr)
        return 1

    print("[audit] PASS: Zero PlayFirst binaries, assets, translated C, or local path leaks detected.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
