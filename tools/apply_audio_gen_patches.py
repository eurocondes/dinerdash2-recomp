#!/usr/bin/env python3
"""
Idempotently applies all 6 verified audio C fixes to <gen-dir>/aux-pflib/chunk_007.c:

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


def apply_patches(chunk: Path) -> int:
    if not chunk.exists():
        print(f"[skip] {chunk} does not exist.")
        return 0

    src = chunk.read_text(encoding="utf-8")
    orig = src

    # Patch 1: L_10045313 PCM byte length writeback
    target_1 = (
        "L_10045313: ;\n"
        "    c->r[1] = rd32((c->r[6] + 0x1cu));  /* 10045313 MOV ECX,dword ptr [ESI + 0x1c] */"
    )
    repl_1 = (
        "L_10045313: ;\n"
        "    if (c->r[7] > 0) wr32((c->r[6] + 0x18u), (uint32_t)(c->r[7]));\n"
        "    c->r[1] = rd32((c->r[6] + 0x1cu));  /* 10045313 MOV ECX,dword ptr [ESI + 0x1c] */"
    )
    if "if (c->r[7] > 0) wr32((c->r[6] + 0x18u)" not in src:
        if target_1 not in src:
            print("[error] Could not locate L_10045313 anchor in chunk_007.c", file=sys.stderr)
            return 1
        src = src.replace(target_1, repl_1, 1)

    # Patch 2: 0x10048ce3 CMP EAX, 0x1f4 -> 0x32
    target_2 = (
        "    {   /* 10048ce3 CMP EAX,0x1f4 */\n"
        "        uint32_t a_ = c->r[0], b_ = 0x1f4u;"
    )
    repl_2 = (
        "    {   /* 10048ce3 CMP EAX,0x32 (50ms instead of 500ms so 2.0s ring buffer never wraps before refill) */\n"
        "        uint32_t a_ = c->r[0], b_ = 0x32u;"
    )
    if "10048ce3 CMP EAX,0x32" not in src:
        if target_2 not in src:
            print("[error] Could not locate 10048ce3 anchor in chunk_007.c", file=sys.stderr)
            return 1
        src = src.replace(target_2, repl_2, 1)

    # Patches 3-6: TSoundManager::Unlock on early error return paths
    unlock_specs = [
        ("10049745", "    {   /* 10049745 POP EBX */"),
        ("10049d76", "    {   /* 10049d76 POP EDI */"),
        ("10049e3d", "L_10049e3d: ;\n    {   /* 10049e3d POP EBP */"),
        ("10049e95", "    {   /* 10049e95 POP EBP */"),
    ]
    for ret_hex, anchor in unlock_specs:
        guard = f"0x{ret_hex}u); CALL_FN(10047dc0);"
        if guard in src:
            continue
        if anchor not in src:
            print(f"[error] Could not locate {ret_hex} anchor in chunk_007.c", file=sys.stderr)
            return 1
        if anchor.startswith("L_"):
            label, rest = anchor.split("\n", 1)
            repl = label + "\n" + _unlock_block(ret_hex) + rest
        else:
            repl = _unlock_block(ret_hex) + anchor
        src = src.replace(anchor, repl, 1)

    if src != orig:
        chunk.write_text(src, encoding="utf-8")
        print(f"[ok] Applied all 6 audio patches to {chunk}")
    else:
        print(f"[ok] All 6 audio patches already present in {chunk}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--gen-dir",
        type=Path,
        default=ROOT / "build" / "recomp" / "gen",
        help="Path to translated C root containing aux-pflib/chunk_007.c",
    )
    args = parser.parse_args()
    return apply_patches(args.gen_dir / "aux-pflib" / "chunk_007.c")


if __name__ == "__main__":
    raise SystemExit(main())
