#!/usr/bin/env python3
"""
Idempotently applies all 6 verified audio C fixes across <gen-dir>/aux-pflib/chunk_*.c
(scanning every chunk file rather than assuming chunk_007.c, so differences in
Command Line Tools vs Xcode objdump versions that shift chunk boundaries still work):

1. L_10045313 (inside TOggSpooler::Init, 0x10045200): store actual decoded PCM byte
   length (EDI -> c->r[7]) into [ESI + 0x18] ([TSoundData + 0x30]) so pre-decoded
   Ogg buffers stop cleanly without trailing silence/garbage.
2. 0x10048ce3 (TSoundManager::UpdateStreaming): lower ring-buffer refill poll interval
   from 500 ms (0x1f4) to 50 ms (0x32) so 2.0s streaming buffers never wrap.
3-6. TSoundStream::Stream (0x10049745) and TSoundStream::Init (0x10049d76, 0x10049e3d,
   0x10049e95): unlock TSoundManager's critical section (1003bb00 -> 1003ba70 -> 10047dc0)
   on early error exits so secondary audio threads never deadlock.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parent.parent


def _unlock_block(ret_hex: str) -> str:
    return (
        "    {\n"
        f"        c->r[4] -= 4; wr32(c->r[4], 0x{ret_hex}u); CALL_FN(1003bb00);\n"
        "        c->r[1] = c->r[0];\n"
        f"        c->r[4] -= 4; wr32(c->r[4], 0x{ret_hex}u); CALL_FN(1003ba70);\n"
        "        c->r[1] = rd32((c->r[0] + 0x4u));\n"
        f"        c->r[4] -= 4; wr32(c->r[4], 0x{ret_hex}u); CALL_FN(10047dc0);\n"
        "    }\n"
    )


def apply_patches(aux_dir: Path) -> int:
    chunks = sorted(aux_dir.glob("chunk_*.c"))
    if not chunks:
        print(f"[skip] No chunk_*.c files found in {aux_dir}.")
        return 0

    contents: dict[Path, str] = {p: p.read_text(encoding="utf-8") for p in chunks}
    originals: dict[Path, str] = dict(contents)

    def any_contains(needle: str) -> bool:
        return any(needle in txt for txt in contents.values())

    def replace_first_matching(pattern: re.Pattern[str], repl_fn, label: str) -> bool:
        for p in chunks:
            txt = contents[p]
            m = pattern.search(txt)
            if m:
                contents[p] = txt[: m.start()] + repl_fn(m) + txt[m.end() :]
                print(f"[ok] Patched {label} in {p.name}")
                return True
        return False

    # Patch 1: L_10045313 PCM byte length writeback
    if not any_contains("if (c->r[7] > 0) wr32((c->r[6] + 0x18u)"):
        pat_1 = re.compile(
            r"(L_10045313:\s*;\s*\n)"
            r"([ \t]*c->r\[1\]\s*=\s*rd32\(\(c->r\[6\]\s*\+\s*0x1cu\)\);[^\n]*)"
        )
        pat_1_fallback = re.compile(
            r"([ \t]*c->r\[1\]\s*=\s*rd32\(\(c->r\[6\]\s*\+\s*0x1cu\)\);\s*/\*\s*10045313\b[^\n]*)"
        )
        if not replace_first_matching(
            pat_1,
            lambda m: f"{m.group(1)}    if (c->r[7] > 0) wr32((c->r[6] + 0x18u), (uint32_t)(c->r[7]));\n{m.group(2)}",
            "L_10045313",
        ) and not replace_first_matching(
            pat_1_fallback,
            lambda m: f"    if (c->r[7] > 0) wr32((c->r[6] + 0x18u), (uint32_t)(c->r[7]));\n{m.group(1)}",
            "10045313 (fallback)",
        ):
            print(
                f"[error] Could not locate L_10045313 anchor across {len(chunks)} chunk_*.c files in {aux_dir}",
                file=sys.stderr,
            )
            return 1

    # Patch 2: 0x10048ce3 CMP EAX, 0x1f4 -> 0x32
    if not any_contains("10048ce3 CMP EAX,0x32"):
        pat_2 = re.compile(
            r"([ \t]*\{\s*/\*\s*10048ce3\s+CMP\s+EAX,\s*)0x1f4(\s*\*/\s*\n"
            r"[ \t]*uint32_t\s+a_\s*=\s*c->r\[0\],\s*b_\s*=\s*)0x1f4u;"
        )
        if not replace_first_matching(
            pat_2,
            lambda m: (
                f"{m.group(1)}0x32 (50ms instead of 500ms so 2.0s ring buffer never wraps before refill)"
                f"{m.group(2)}0x32u;"
            ),
            "10048ce3",
        ):
            print(
                f"[error] Could not locate 10048ce3 anchor across {len(chunks)} chunk_*.c files in {aux_dir}",
                file=sys.stderr,
            )
            return 1

    # Patches 3-6: TSoundManager::Unlock on early error return paths
    unlock_specs = [
        ("10049745", r"([ \t]*\{\s*/\*\s*10049745\s+POP\s+EBX\s*\*/)", False),
        ("10049d76", r"([ \t]*\{\s*/\*\s*10049d76\s+POP\s+EDI\s*\*/)", False),
        ("10049e3d", r"(L_10049e3d:\s*;\s*\n)([ \t]*\{\s*/\*\s*10049e3d\s+POP\s+EBP\s*\*/)", True),
        ("10049e95", r"([ \t]*\{\s*/\*\s*10049e95\s+POP\s+EBP\s*\*/)", False),
    ]
    for ret_hex, raw_pat, has_label in unlock_specs:
        guard = f"0x{ret_hex}u); CALL_FN(10047dc0);"
        if any_contains(guard):
            continue
        pat = re.compile(raw_pat)
        if has_label:
            ok = replace_first_matching(
                pat,
                lambda m, rh=ret_hex: f"{m.group(1)}{_unlock_block(rh)}{m.group(2)}",
                ret_hex,
            )
        else:
            ok = replace_first_matching(
                pat,
                lambda m, rh=ret_hex: f"{_unlock_block(rh)}{m.group(1)}",
                ret_hex,
            )
        if not ok:
            print(
                f"[error] Could not locate {ret_hex} anchor across {len(chunks)} chunk_*.c files in {aux_dir}",
                file=sys.stderr,
            )
            return 1

    changed = 0
    for p in chunks:
        if contents[p] != originals[p]:
            p.write_text(contents[p], encoding="utf-8")
            changed += 1

    if changed:
        print(f"[ok] Applied all 6 audio patches across {changed} file(s) in {aux_dir}")
    else:
        print(f"[ok] All 6 audio patches already present in {aux_dir}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--gen-dir",
        type=Path,
        default=ROOT / "build" / "recomp" / "gen",
        help="Path to translated C root containing aux-pflib/chunk_*.c",
    )
    args = parser.parse_args()
    return apply_patches(args.gen_dir / "aux-pflib")


if __name__ == "__main__":
    raise SystemExit(main())
