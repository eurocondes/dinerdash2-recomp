#!/usr/bin/env python3
"""
Diner Dash 2 — Clean-Room PE Function Listing Exporter for recomp-kit
Uses recursive-descent basic-block CFG recovery over /usr/bin/objdump so that embedded
switch/jump tables after indirect JMPs are never decoded as instructions, embedded MSVC SEH
__finally helpers do not truncate their parent functions, and out-of-range tail-call/thunk
targets are registered as function entry points.
"""
from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from pe_utils import parse_pe_image  # noqa: E402

REGS = {
    "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
    "ax", "cx", "dx", "bx", "sp", "bp", "si", "di",
    "al", "cl", "dl", "bl", "ah", "ch", "dh", "bh",
}

MNEM_MAP = {
    "ret": "RET", "leave": "LEAVE", "nop": "NOP", "cdq": "CDQ", "cwde": "CWDE",
    "cbw": "CBW", "lahf": "LAHF", "sahf": "SAHF", "fchs": "FCHS", "fabs": "FABS",
    "fldz": "FLDZ", "fld1": "FLD1", "fcompp": "FCOMPP", "fucompp": "FUCOMPP",
    "fnstsw": "FNSTSW", "fstsw": "FSTSW", "fwait": "WAIT", "wait": "WAIT",
}

JCC_MNEMS = {
    "je", "jne", "jz", "jnz", "jl", "jle", "jg", "jge",
    "jb", "jbe", "ja", "jae", "js", "jns", "jo", "jno",
    "jp", "jnp", "jpe", "jpo", "jecxz", "loop",
}

DEFAULT_WIN32_KNOWN: dict[int, str] = {
    0x00444168: "WinMainCRTStartup",
    0x004244E0: "WinMain",
    0x00423D90: "PlayFirstMain",
    0x00418CA0: "TGame_ClassId",
    0x00415FC0: "TGameUILayer_ClassId",
    0x00417A50: "TGameTimer_ClassId",
    0x004072C0: "TCoinJar_ClassId",
    0x0042E1D0: "TPreLoader_ClassId",
    0x00431160: "TScreenFade_ClassId",
    0x00432CA0: "TSettings_Init",
    0x004238F0: "TLevelOver_AnimTaskStep",
    0x00442D19: "crt_init_00442d19",
    0x0044372D: "crt_init_0044372d",
    0x00445008: "crt_fpu_init_00445008",
    0x004450E2: "crt_init_004450e2",
    0x00445B9D: "crt_init_00445b9d",
    0x00445C46: "crt_discovered_00445c46",
    0x00449A69: "crt_init_00449a69",
}

DEFAULT_DLL_KNOWN: dict[int, str] = {
    0x1009F5C6: "DllMainCRTStartup",
    0x100999C6: "pflib_crt_init_100999c6",
    0x1009AF2C: "pflib_crt_init_1009af2c",
    0x1009BDAE: "pflib_crt_init_1009bdae",
    0x1009BE57: "pflib_onexit_1009be57",
    0x1009D311: "pflib_crt_init_1009d311",
    0x100A02E6: "pflib_fpu_init_100a02e6",
    0x100A56BE: "pflib_onexit_100a56be",
    0x100A5F73: "pflib_crt_init_100a5f73",
    0x100ACD90: "pflib_crt_init_100acd90",
    0x100AFBD4: "pflib_crt_init_100afbd4",
    0x100B24C3: "pflib_seh_100b24c3",
    0x1003D5B0: "TPlatform_WndProc",
    0x10078CA0: "lua_default_alloc",
    0x10078D70: "lua_default_panic",
    0x10078E90: "f_luaopen",
    0x1004AF50: "lua_userstate_cb",
}


def format_mem_inner(expr: str) -> str:
    expr = expr.strip()
    tokens = re.split(r"(\s*[+\-]\s*)", expr)
    parts = []
    sign = "+"
    for tok in tokens:
        t = tok.strip()
        if not t:
            continue
        if t in ("+", "-"):
            sign = t
            continue
        m_scale = re.match(r"^([1248])\*([a-z0-9]+)$", t, re.I)
        if m_scale:
            scale, reg = int(m_scale.group(1)), m_scale.group(2).upper()
            parts.append(f"{reg}*0x{scale:x}" if scale > 1 else reg)
            continue
        m_scale2 = re.match(r"^([a-z0-9]+)\*([1248])$", t, re.I)
        if m_scale2:
            reg, scale = m_scale2.group(1).upper(), int(m_scale2.group(2))
            parts.append(f"{reg}*0x{scale:x}" if scale > 1 else reg)
            continue
        if t.lower() in REGS:
            parts.append(t.upper())
            continue
        val = int(t, 16) if t.startswith("0x") or re.match(r"^[0-9a-f]+$", t, re.I) else int(t, 0)
        if sign == "-":
            val = -val
        parts.append(f"-0x{-val:x}" if val < 0 else f"0x{val:x}")
    return " + ".join(parts) if parts else "0x0"


def convert_operand(op: str, mnem: str) -> str:
    op = re.sub(r"\s*<[^>]+>$", "", op.strip()).strip()
    if op.lower() in REGS:
        return op.upper()
    m_st = re.match(r"^st(?:\(([0-7])\))?$", op, re.I)
    if m_st:
        return f"ST{m_st.group(1) or '0'}"
    m_mem = re.match(r"^(byte|word|dword|qword|tbyte|xmmword)\s+ptr\s+(?:([a-z]{2}):)?\[([^\]]+)\]$", op, re.I)
    if m_mem:
        sz_word = m_mem.group(1).lower()
        seg = (m_mem.group(2) or "").upper()
        inner = format_mem_inner(m_mem.group(3))
        if mnem.startswith("F") and mnem not in (
            "FILD", "FIST", "FISTP", "FIADD", "FISUB", "FISUBR", "FIMUL", "FIDIV", "FIDIVR",
            "FICOM", "FICOMP", "FNSTSW", "FSTSW", "FNSTCW", "FSTCW", "FLDCW",
        ):
            sz_word = {"dword": "float", "qword": "double", "tbyte": "extended double"}.get(sz_word, sz_word)
        elif sz_word == "tbyte":
            sz_word = "extended double"
        seg_prefix = f"{seg}:" if seg in ("FS", "GS") else ""
        return f"{sz_word} ptr {seg_prefix}[{inner}]"
    m_bare = re.match(r"^\[([^\]]+)\]$", op)
    if m_bare:
        return f"dword ptr [{format_mem_inner(m_bare.group(1))}]"
    if re.match(r"^-?0x[0-9a-f]+$", op, re.I):
        v = int(op, 16)
        return f"-0x{-v:x}" if v < 0 else f"0x{v:x}"
    if re.match(r"^-?[0-9]+$", op):
        v = int(op, 10)
        return f"-0x{-v:x}" if v < 0 else f"0x{v:x}"
    if re.match(r"^[0-9a-f]{6,8}$", op, re.I):
        return f"0x{int(op, 16):x}"
    return op


def convert_objdump_line(addr: int, inst_text: str) -> str | None:
    inst_text = inst_text.strip()
    if not inst_text or inst_text.startswith("int3") or inst_text.startswith("data16") or "<unknown>" in inst_text.lower():
        return None
    words = inst_text.split(None, 1)
    if words[0].lower() in ("rep", "repe", "repz", "repne", "repnz"):
        prefix = {"rep": "REP", "repe": "REPE", "repz": "REPE", "repne": "REPNE", "repnz": "REPNE"}[words[0].lower()]
        rest = words[1].strip() if len(words) > 1 else ""
        sm = rest.split(None, 1)[0].upper()
        if sm in ("MOVSD", "MOVSW", "MOVSB", "STOSD", "STOSW", "STOSB", "CMPSD", "CMPSW", "CMPSB", "SCASD", "SCASW", "SCASB"):
            return f"{addr:08x}  {sm}.{prefix}"
    parts = inst_text.split("\t")
    mnem_raw = parts[0].strip().lower()
    ops_raw = parts[1].strip() if len(parts) > 1 else ""
    if not ops_raw and " " in mnem_raw:
        sp = mnem_raw.split(None, 1)
        mnem_raw, ops_raw = sp[0], sp[1]
    mnem = MNEM_MAP.get(mnem_raw, mnem_raw.upper())
    if mnem in ("AAA", "AAS", "DAA", "DAS", "LDS", "LES", "RETF", "LOOPNE", "LOOPE", "FISTTP"):
        return None
    if mnem in ("MOVSD", "MOVSW", "MOVSB", "STOSD", "STOSW", "STOSB", "CMPSD", "CMPSB", "SCASD", "SCASB", "LODSD", "LODSW", "LODSB"):
        return f"{addr:08x}  {mnem}"
    if not ops_raw:
        return f"{addr:08x}  {mnem}"
    ops, cur, depth = [], [], 0
    for ch in ops_raw:
        if ch == "[":
            depth += 1
        elif ch == "]":
            depth -= 1
        if ch == "," and depth == 0:
            ops.append("".join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    if cur:
        ops.append("".join(cur).strip())
    conv_ops = [convert_operand(o, mnem) for o in ops]
    if any(
        o.lower() in ("es", "ds", "ss", "cs", "gs")
        or re.search(r"\[[^\]]*\b(bp|bx|si|di)\b", o.lower())
        for o in conv_ops
    ):
        return None
    return f"{addr:08x}  {mnem} {','.join(conv_ops)}"


def export_pe_listings(
    pe_path: Path,
    out_dir: Path,
    known_names: dict[int, str],
    discovered_file: Path | None = None,
    max_funcs: int = 20000,
) -> dict:
    known_names = dict(known_names)
    pe = parse_pe_image(pe_path)
    raw_pe = pe_path.read_bytes()
    text_sec = next(s for s in pe["sections"] if s["name"] == ".text")
    text_lo = pe["image_base"] + text_sec["va"]
    text_hi = text_lo + text_sec["vsize"]

    pe_off = int.from_bytes(raw_pe[0x3C:0x40], "little")
    nsecs = int.from_bytes(raw_pe[pe_off + 6 : pe_off + 8], "little")
    opt_sz = int.from_bytes(raw_pe[pe_off + 20 : pe_off + 22], "little")
    sh_off = pe_off + 24 + opt_sz
    raw_secs = []
    for i in range(nsecs):
        s = sh_off + 40 * i
        vsz = int.from_bytes(raw_pe[s + 8 : s + 12], "little")
        rva = int.from_bytes(raw_pe[s + 12 : s + 16], "little")
        rsz = int.from_bytes(raw_pe[s + 16 : s + 20], "little")
        rptr = int.from_bytes(raw_pe[s + 20 : s + 24], "little")
        raw_secs.append((pe["image_base"] + rva, max(vsz, rsz), rptr, rsz))

    def read_u32_va(va: int) -> int | None:
        for slo, _span, rptr, rsz in raw_secs:
            if slo <= va <= slo + rsz - 4:
                off = rptr + (va - slo)
                if 0 <= off <= len(raw_pe) - 4:
                    return int.from_bytes(raw_pe[off : off + 4], "little")
        return None

    starts = set(known_names.keys())
    for sym, va in pe["exports"].items():
        if text_lo <= va < text_hi:
            starts.add(va)
            known_names.setdefault(va, re.sub(r"[^A-Za-z0-9_]", "_", sym)[:64])

    disc_jumps: set[int] = set()
    disc_calls: set[int] = set()
    if discovered_file and discovered_file.exists():
        for dline in discovered_file.read_text(encoding="utf-8", errors="ignore").splitlines():
            dline = dline.strip()
            if not dline or dline.startswith("#"):
                continue
            parts = dline.split()
            if len(parts) >= 2:
                try:
                    dva = int(parts[0], 16)
                    if text_lo <= dva < text_hi:
                        if parts[1] == "jump":
                            disc_jumps.add(dva)
                        else:
                            disc_calls.add(dva)
                except ValueError:
                    pass

    raw_dis = subprocess.check_output(
        ["/usr/bin/objdump", "-d", "--x86-asm-syntax=intel", str(pe_path)],
        text=True, errors="replace",
    )
    insns = []
    addr_to_idx = {}
    line_re = re.compile(r"^\s*([0-9a-f]+):\s+((?:[0-9a-f]{2}\s)+)\s*(.*)$")
    for line in raw_dis.splitlines():
        m = line_re.match(line)
        if not m:
            continue
        va = int(m.group(1), 16)
        if not (text_lo <= va < text_hi):
            continue
        nbytes = len(m.group(2).strip().split())
        inst = m.group(3).strip()
        addr_to_idx[va] = len(insns)
        insns.append((va, nbytes, inst))

    def is_after_func_end(va: int, allow_unaligned_ret: bool = False) -> bool:
        if va == text_lo:
            return True
        idx = addr_to_idx.get(va)
        if idx is None or idx == 0:
            return False
        prev_va, prev_sz, prev_inst = insns[idx - 1]
        if prev_va + prev_sz != va:
            return False
        prev_mnem = prev_inst.split()[0].lower() if prev_inst else ""
        if prev_mnem == "int3" or prev_inst.startswith("jmp\tdword ptr [0x"):
            return True
        if prev_mnem == "ret" and (allow_unaligned_ret or va % 16 == 0):
            return True
        return False

    for va, _nbytes, inst in insns:
        if inst.startswith("jmp\tdword ptr [0x") and is_after_func_end(va, allow_unaligned_ret=True):
            starts.add(va)

    for slo, _span, rptr, rsz in raw_secs:
        if slo == text_lo:
            continue
        for off in range(rptr, min(rptr + rsz, len(raw_pe)) - 3, 4):
            ptr = int.from_bytes(raw_pe[off : off + 4], "little")
            if text_lo <= ptr < text_hi and is_after_func_end(ptr, allow_unaligned_ret=True):
                starts.add(ptr)

    for _va, _nbytes, inst in insns:
        if inst.startswith("call\t0x"):
            m_t = re.search(r"call\t0x([0-9a-f]+)", inst)
            if m_t:
                tva = int(m_t.group(1), 16)
                if text_lo <= tva < text_hi:
                    starts.add(tva)
        elif inst.startswith("jmp\t0x"):
            m_t = re.search(r"jmp\t0x([0-9a-f]+)", inst)
            if m_t:
                tva = int(m_t.group(1), 16)
                if text_lo <= tva < text_hi and is_after_func_end(tva, allow_unaligned_ret=False):
                    starts.add(tva)
        else:
            m_cb = re.match(r"^(?:push\t0x([0-9a-f]+)|mov\t(?:dword ptr \[[^\]]+\]|e[a-z]{2}),\s*0x([0-9a-f]+))$", inst)
            if m_cb:
                cva = int(m_cb.group(1) or m_cb.group(2), 16)
                if text_lo < cva < text_hi and is_after_func_end(cva, allow_unaligned_ret=True):
                    starts.add(cva)

    def get_jt_entries(jmp_idx: int, jt_va: int, lo_bound: int, hi_bound: int) -> list[int]:
        prev_inst = insns[jmp_idx - 1][2] if jmp_idx > 0 else ""
        if prev_inst.startswith("neg\t"):
            indices = list(range(-7, 0))
        elif prev_inst.startswith("jmp\tdword ptr"):
            indices = list(range(-4, 0))
        elif prev_inst.startswith("add\tecx, eax") or prev_inst.startswith("sub\tecx, eax"):
            indices = [1, 2, 3]
        else:
            indices = list(range(0, 256))
        out = []
        for entry_i in indices:
            entry_target = read_u32_va(jt_va + entry_i * 4)
            if entry_target is None or not (lo_bound <= entry_target < hi_bound):
                if entry_i >= 0 and indices[0] == 0:
                    break
                continue
            out.append(entry_target)
        return out

    jt_candidates = set(disc_jumps | disc_calls)
    for idx_i, (va, _sz, inst) in enumerate(insns):
        if inst.startswith("jmp\tdword ptr [") and ("*4" in inst or "4*" in inst):
            m_jt = re.search(r"0x([0-9a-f]+)\]", inst)
            if m_jt:
                jt_va = int(m_jt.group(1), 16)
                for entry_target in get_jt_entries(idx_i, jt_va, max(text_lo, va - 0x400), min(text_hi, va + 0x2000)):
                    jt_candidates.add(entry_target)

    for _pass in range(2):
        missing_targets = sorted(t for t in (starts | jt_candidates) if text_lo <= t < text_hi and t not in addr_to_idx)
        if not missing_targets:
            break
        by_va = {va: (sz, inst) for va, sz, inst in insns}
        for mt in missing_targets:
            sub_dis = subprocess.check_output(
                [
                    "/usr/bin/objdump", "-d", "--x86-asm-syntax=intel",
                    f"--start-address=0x{mt:x}", f"--stop-address=0x{min(text_hi, mt + 0x400):x}",
                    str(pe_path),
                ],
                text=True, errors="replace",
            )
            for line in sub_dis.splitlines():
                m = line_re.match(line)
                if not m:
                    continue
                va = int(m.group(1), 16)
                nbytes = len(m.group(2).strip().split())
                inst = m.group(3).strip()
                for stale_va in range(max(text_lo, va - 15), va + nbytes):
                    if stale_va in by_va and stale_va != va:
                        old_sz, _ = by_va[stale_va]
                        if stale_va + old_sz > va and stale_va < va + nbytes:
                            del by_va[stale_va]
                by_va[va] = (nbytes, inst)
                if inst.startswith("call\t0x"):
                    m_t = re.search(r"call\t0x([0-9a-f]+)", inst)
                    if m_t:
                        tva = int(m_t.group(1), 16)
                        if text_lo <= tva < text_hi:
                            starts.add(tva)
                if inst.startswith("int3"):
                    break
        insns = [(va, by_va[va][0], by_va[va][1]) for va in sorted(by_va.keys())]
        addr_to_idx = {va: idx for idx, (va, _, _) in enumerate(insns)}

    starts = {s for s in starts if s in addr_to_idx}

    for _cfg_pass in range(2):
        sorted_starts = sorted(starts)
        exported_funcs = {}
        branch_candidates = set(disc_calls)
        for idx_s, f_start in enumerate(sorted_starts[:max_funcs]):
            next_start = sorted_starts[idx_s + 1] if idx_s + 1 < len(sorted_starts) else text_hi
            hi_bound = min(text_hi, max(next_start, f_start + 0x400))
            queue = [f_start]
            visited = {}
            aborted = False
            while queue:
                b_va = queue.pop()
                if b_va in visited or b_va not in addr_to_idx:
                    continue
                if b_va != f_start and b_va in starts:
                    continue
                k = addr_to_idx[b_va]
                block_visited = {}
                block_targets = []
                block_ok = True
                while k is not None and k < len(insns):
                    va, sz, inst = insns[k]
                    if va in visited or va in block_visited:
                        break
                    if va != f_start and va in starts:
                        break
                    if inst.startswith("int3"):
                        break
                    conv = convert_objdump_line(va, inst)
                    if conv is None:
                        block_ok = False
                        break
                    block_visited[va] = (sz, conv, inst)
                    mnem_lo = inst.split()[0].lower()
                    m_br = re.match(r"^([a-z]+)\t0x([0-9a-f]+)", inst)
                    if m_br and m_br.group(1) in JCC_MNEMS:
                        tva = int(m_br.group(2), 16)
                        if text_lo <= tva < text_hi and tva in addr_to_idx:
                            if tva not in starts and (f_start <= tva < hi_bound):
                                block_targets.append(tva)
                            elif tva != f_start and tva not in starts:
                                branch_candidates.add(tva)
                    elif m_br and m_br.group(1) == "jmp":
                        tva = int(m_br.group(2), 16)
                        if text_lo <= tva < text_hi and tva in addr_to_idx:
                            if (
                                tva not in starts
                                and (f_start <= tva < hi_bound)
                                and (tva < next_start or not is_after_func_end(tva))
                            ):
                                block_targets.append(tva)
                            elif tva != f_start and tva not in starts:
                                branch_candidates.add(tva)
                        break
                    elif mnem_lo == "jmp" and "dword ptr [" in inst and ("*4" in inst or "4*" in inst):
                        m_jt = re.search(r"0x([0-9a-f]+)\]", inst)
                        if m_jt:
                            jt_va = int(m_jt.group(1), 16)
                            for entry_target in get_jt_entries(k, jt_va, f_start, min(text_hi, max(hi_bound, f_start + 0x1000))):
                                if entry_target in addr_to_idx and entry_target not in starts:
                                    block_targets.append(entry_target)
                        break
                    if mnem_lo.startswith("ret") or mnem_lo == "jmp":
                        break
                    k = addr_to_idx.get(va + sz)
                if not block_ok:
                    if b_va == f_start:
                        aborted = True
                        break
                    continue
                visited.update(block_visited)
                queue.extend(block_targets)
            if not aborted and visited:
                exported_funcs[f_start] = visited
        all_visited = {va for v in exported_funcs.values() for va in v}
        new_starts = {t for t in branch_candidates if t in addr_to_idx and t not in all_visited and t not in starts}
        if not new_starts:
            break
        starts.update(new_starts)

    func_dir = out_dir / "functions"
    if func_dir.exists():
        shutil.rmtree(func_dir)
    func_dir.mkdir(parents=True, exist_ok=True)

    tsv_rows = ["address\tname\tsize"]
    exported_count = 0
    for f_start in sorted(exported_funcs.keys()):
        visited = exported_funcs[f_start]
        ordered_vas = sorted(visited.keys())
        listing_lines = [visited[v][1] for v in ordered_vas]
        last_va = ordered_vas[-1]
        fsize = max(1, (last_va + visited[last_va][0]) - f_start)
        fname = known_names.get(f_start, f"fn_{f_start:08x}")
        (func_dir / f"{f_start:08x}.asm").write_text("\n".join(listing_lines) + "\n", encoding="utf-8")
        tsv_rows.append(f"{f_start:08x}\t{fname}\t{fsize}")
        exported_count += 1

    (out_dir / "functions.tsv").write_text("\n".join(tsv_rows) + "\n", encoding="utf-8")
    return {"pe": pe_path.name, "discovered_starts": len(starts), "exported_listings": exported_count}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True, help="Path to DinerDash2.exe")
    parser.add_argument("--dll", type=Path, required=True, help="Path to pflib.dll")
    parser.add_argument("--exe-out", type=Path, required=True, help="Output dir for EXE listings")
    parser.add_argument("--dll-out", type=Path, required=True, help="Output dir for pflib.dll listings")
    parser.add_argument("--discovered", type=Path, default=None, help="Optional discovered.txt")
    args = parser.parse_args()

    exe_stats = export_pe_listings(args.exe, args.exe_out, DEFAULT_WIN32_KNOWN, discovered_file=args.discovered)
    dll_stats = export_pe_listings(args.dll, args.dll_out, DEFAULT_DLL_KNOWN, discovered_file=args.discovered)
    print(json.dumps({"dinerdash2.exe": exe_stats, "pflib.dll": dll_stats}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
