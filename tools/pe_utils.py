#!/usr/bin/env python3
"""Minimal pure-stdlib 32-bit x86 PE image parser (sections, exports, imports)."""
from __future__ import annotations

import struct
from pathlib import Path


def parse_pe_image(path: Path) -> dict:
    """Parse headers, section table, exports, and imports of a 32-bit PE image."""
    data = path.read_bytes()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    num_sec = struct.unpack_from("<H", data, pe + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe + 20)[0]
    opt = pe + 24
    image_base = struct.unpack_from("<I", data, opt + 28)[0]
    size_of_image = struct.unpack_from("<I", data, opt + 56)[0]
    export_rva, _export_size = struct.unpack_from("<II", data, opt + 96)
    import_rva, _import_size = struct.unpack_from("<II", data, opt + 96 + 8)

    sections = []
    for i in range(num_sec):
        off = opt + opt_size + i * 40
        name = data[off : off + 8].rstrip(b"\0").decode("ascii", "replace")
        vsize, va, rawsize, rawoff = struct.unpack_from("<IIII", data, off + 8)
        sections.append({
            "name": name,
            "va": va,
            "vsize": vsize,
            "rawsize": rawsize,
            "rawoff": rawoff,
        })

    def rva_to_off(rva: int) -> int | None:
        for s in sections:
            if s["va"] <= rva < s["va"] + max(s["vsize"], s["rawsize"]):
                off = s["rawoff"] + (rva - s["va"])
                if 0 <= off < len(data):
                    return off
        return None

    def cstr(off: int) -> str:
        return data[off : data.find(b"\0", off)].decode("ascii", "replace")

    exports: dict[str, int] = {}
    if export_rva:
        eoff = rva_to_off(export_rva)
        if eoff is not None:
            _, _, _, _, _base, _nfuncs, nnames, af_rva, an_rva, ao_rva = struct.unpack_from("<10I", data, eoff)
            af_off, an_off, ao_off = rva_to_off(af_rva), rva_to_off(an_rva), rva_to_off(ao_rva)
            if af_off is not None and an_off is not None and ao_off is not None:
                for i in range(nnames):
                    name_off = rva_to_off(struct.unpack_from("<I", data, an_off + i * 4)[0])
                    if name_off is None:
                        continue
                    fn_name = cstr(name_off)
                    ord_idx = struct.unpack_from("<H", data, ao_off + i * 2)[0]
                    fn_rva = struct.unpack_from("<I", data, af_off + ord_idx * 4)[0]
                    exports[fn_name] = image_base + fn_rva

    imports: dict[str, list[dict]] = {}
    if import_rva:
        ioff = rva_to_off(import_rva)
        if ioff is not None:
            for i in range(64):
                ilt, ts, fc, nrva, iat = struct.unpack_from("<5I", data, ioff + i * 20)
                if not any((ilt, ts, fc, nrva, iat)):
                    break
                name_off = rva_to_off(nrva)
                dll = cstr(name_off) if name_off is not None else f"dll_{i}"
                loff = rva_to_off(ilt or iat)
                if loff is None:
                    continue
                entries = []
                for j in range(2048):
                    v = struct.unpack_from("<I", data, loff + j * 4)[0]
                    if not v:
                        break
                    if v & 0x80000000:
                        fn_name = f"ord_{v & 0xFFFF}"
                    else:
                        hoff = rva_to_off(v)
                        fn_name = cstr(hoff + 2) if hoff is not None else f"rva_{v:x}"
                    entries.append({"iat_va": image_base + iat + j * 4, "name": fn_name})
                imports[dll] = entries

    return {
        "name": path.name,
        "data": data,
        "image_base": image_base,
        "size_of_image": size_of_image,
        "sections": sections,
        "exports": exports,
        "imports": imports,
        "rva_to_off": rva_to_off,
    }
