#!/usr/bin/env python3
"""
Eurocondes Diner Dash 2: Restaurant Rescue — Clean-Room Install-to-App Recompiler

Takes a user's legally owned Windows installation folder of Diner Dash 2: Restaurant Rescue,
verifies DinerDash2.exe and pflib.dll, exports x86 CFG listings, translates both PEs to C via
recomp-kit, applies the 6 verified audio fixes, compiles the generated C chunks for arm64,
links against the clean-room prebuilt runtime, and outputs a self-contained macOS .app bundle.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

EXPECTED_EXE_SHA256 = "a4bd1d7f60515f918cb78f33cd4ad834247d54480efeee01383bad133da891af"
EXPECTED_DLL_SHA256 = "a35ef09b1bbcf6e3ede884bc18fdb89bf65c27dd5ec15931680158e202017d30"


def emit_progress(pct: int, msg: str) -> None:
    print(f"PROGRESS:{pct}:{msg}", flush=True)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def find_ci_child(directory: Path, target_lower: str) -> Path | None:
    if not directory.is_dir():
        return None
    for entry in directory.iterdir():
        if entry.name.lower() == target_lower:
            return entry
    return None


def locate_game_install(install_dir: Path) -> tuple[Path, Path, Path, Path]:
    """Locate (game_root, exe_path, dll_path, assets_dir) inside user's folder."""
    candidates = [install_dir]
    gf = find_ci_child(install_dir, "game files")
    if gf and gf.is_dir():
        candidates.insert(0, gf)
    for sub in sorted(install_dir.iterdir()) if install_dir.is_dir() else []:
        if sub.is_dir() and sub not in candidates:
            candidates.append(sub)
            sub_gf = find_ci_child(sub, "game files")
            if sub_gf and sub_gf.is_dir():
                candidates.append(sub_gf)

    for root in candidates:
        exe = find_ci_child(root, "dinerdash2.exe")
        dll = find_ci_child(root, "pflib.dll")
        assets = find_ci_child(root, "assets")
        if exe and exe.is_file() and dll and dll.is_file() and assets and assets.is_dir():
            return root, exe, dll, assets

    raise FileNotFoundError(
        "Could not find DinerDash2.exe, pflib.dll, and assets/ inside "
        f"'{install_dir}'. Please select your Diner Dash 2: Restaurant Rescue installation folder."
    )


def check_clang_available() -> str:
    for p in ("/usr/bin/clang", shutil.which("clang") or ""):
        if p and Path(p).exists():
            res = subprocess.run([p, "--version"], capture_output=True, text=True)
            if res.returncode == 0:
                return p
    raise RuntimeError(
        "Xcode Command Line Tools (clang) are required to compile the recompiled game binary. "
        "Please install them via 'xcode-select --install'."
    )


def compile_c_unit(clang: str, cmd: list[str], src: Path, obj: Path) -> None:
    res = subprocess.run([clang] + cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"Compilation failed for {src.name}:\n{res.stderr}")


def build_app(
    install_dir: Path,
    output_app: Path,
    payload_dir: Path,
    allow_unknown_hash: bool = False,
) -> None:
    emit_progress(3, "Checking Xcode Command Line Tools...")
    clang = check_clang_available()
    clangxx = clang + "++" if Path(clang + "++").exists() else "/usr/bin/clang++"

    emit_progress(6, "Scanning Diner Dash 2 installation folder...")
    game_root, exe_path, dll_path, assets_dir = locate_game_install(install_dir)

    emit_progress(10, "Verifying DinerDash2.exe and pflib.dll integrity...")
    exe_sha = sha256_file(exe_path)
    dll_sha = sha256_file(dll_path)
    if not allow_unknown_hash:
        if exe_sha != EXPECTED_EXE_SHA256:
            raise RuntimeError(
                f"Unexpected DinerDash2.exe SHA-256 ({exe_sha[:12]}...). "
                f"Expected PlayFirst v1.0.0.230 ({EXPECTED_EXE_SHA256[:12]}...)."
            )
        if dll_sha != EXPECTED_DLL_SHA256:
            raise RuntimeError(
                f"Unexpected pflib.dll SHA-256 ({dll_sha[:12]}...). "
                f"Expected PlayFirst Playground SDK ({EXPECTED_DLL_SHA256[:12]}...)."
            )

    prebuilt = payload_dir / "runtime_prebuilt"
    manifest = json.loads((prebuilt / "manifest.json").read_text(encoding="utf-8"))
    common_defs = manifest["common_defs"]
    min_macos_flag = f"-mmacosx-version-min={manifest['min_macos']}"
    kit_dir = payload_dir / "recomp-kit"
    tools_dir = payload_dir / "tools"
    translate_py = kit_dir / "tools/recomp/translate.py"

    with tempfile.TemporaryDirectory(prefix="eurocondes_dd2_") as tmp_str:
        tmp = Path(tmp_str)
        game_stage = tmp / "game"
        gf_stage = game_stage / "Game Files"
        gf_stage.mkdir(parents=True)
        shutil.copy2(payload_dir / "game.toml", game_stage / "game.toml")
        shutil.copy2(payload_dir / "globals.toml", game_stage / "globals.toml")
        os.symlink(exe_path.resolve(), gf_stage / "dinerdash2.exe")
        os.symlink(dll_path.resolve(), gf_stage / "pflib.dll")

        exe_list_dir = game_stage / "analysis/dinerdash2.exe"
        dll_list_dir = game_stage / "analysis/pflib.dll"

        emit_progress(18, "Recovering x86 control-flow graph listings (EXE + pflib.dll)...")
        subprocess.run(
            [
                sys.executable, str(tools_dir / "export_listings.py"),
                "--exe", str(gf_stage / "dinerdash2.exe"),
                "--dll", str(gf_stage / "pflib.dll"),
                "--exe-out", str(exe_list_dir),
                "--dll-out", str(dll_list_dir),
            ],
            check=True,
        )

        gen_dir = tmp / "gen"
        aux_dir = gen_dir / "aux-pflib"
        gen_dir.mkdir(parents=True)

        emit_progress(32, "Translating dinerdash2.exe (1,700+ functions) to C...")
        subprocess.run(
            [
                sys.executable, str(translate_py),
                "--game", str(game_stage),
                "--out", str(gen_dir),
                "--allow-unmodelled", "user-install",
                "--allow-table-gaps", "user-install",
                "--quiet",
            ],
            check=True,
        )

        emit_progress(44, "Translating pflib.dll (4,100+ functions) to C...")
        subprocess.run(
            [
                sys.executable, str(translate_py),
                "--game", str(game_stage),
                "--out", str(aux_dir),
                "--module", "pflib",
                "--allow-unmodelled", "user-install",
                "--allow-table-gaps", "user-install",
                "--quiet",
            ],
            check=True,
        )

        emit_progress(52, "Applying Argon audio & critical-section patches...")
        subprocess.run(
            [sys.executable, str(tools_dir / "apply_audio_gen_patches.py"), "--gen-dir", str(gen_dir)],
            check=True,
        )

        inc_root = prebuilt / "include"
        kit_inc = inc_root / "recomp-kit"
        obj_dir = tmp / "obj"
        (obj_dir / "exe").mkdir(parents=True)
        (obj_dir / "pflib").mkdir(parents=True)

        exe_c = sorted(gen_dir.glob("chunk_*.c")) + [gen_dir / "table.c"]
        dll_c = sorted(aux_dir.glob("chunk_*.c")) + [aux_dir / "table.c"]

        compile_jobs: list[tuple[list[str], Path, Path]] = []
        exe_objs: list[Path] = []
        for src in exe_c:
            obj = obj_dir / "exe" / f"{src.stem}.o"
            exe_objs.append(obj)
            cmd = [
                "-std=c11", "-arch", "arm64", min_macos_flag, "-O2",
                "-Wno-unused", "-Wno-parentheses-equality",
                *common_defs,
                f"-I{inc_root}", f"-I{gen_dir}", f"-I{kit_inc}", f"-I{kit_inc / 'runtime'}",
                "-c", str(src), "-o", str(obj),
            ]
            compile_jobs.append((cmd, src, obj))

        dll_objs: list[Path] = []
        for src in dll_c:
            obj = obj_dir / "pflib" / f"{src.stem}.o"
            dll_objs.append(obj)
            cmd = [
                "-std=c11", "-arch", "arm64", min_macos_flag, "-O2",
                "-Wno-unused", "-Wno-parentheses-equality",
                *common_defs,
                f"-I{inc_root}", f"-I{aux_dir}", f"-I{gen_dir}", f"-I{kit_inc}", f"-I{kit_inc / 'runtime'}",
                "-c", str(src), "-o", str(obj),
            ]
            compile_jobs.append((cmd, src, obj))

        emit_progress(58, f"Compiling {len(compile_jobs)} native ARM64 units across CPU cores...")
        done = 0
        total = len(compile_jobs)
        with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 8) as pool:
            futs = [pool.submit(compile_c_unit, clang, cmd, src, obj) for cmd, src, obj in compile_jobs]
            for fut in concurrent.futures.as_completed(futs):
                fut.result()
                done += 1
                if done % 6 == 0 or done == total:
                    pct = 58 + int(27 * done / total)
                    emit_progress(pct, f"Compiled {done}/{total} ARM64 object files...")

        emit_progress(86, "Archiving and linking with Metal GPU + CoreAudio runtime...")
        lib_exe = tmp / "librecomp_gen.a"
        lib_dll = tmp / "librecomp_gen_pflib.a"
        subprocess.run(["/usr/bin/ar", "rcs", str(lib_exe)] + [str(o) for o in exe_objs], check=True)
        subprocess.run(["/usr/bin/ar", "rcs", str(lib_dll)] + [str(o) for o in dll_objs], check=True)

        out_bin = tmp / "dinerdash2_recomp_arm64"
        link_cmd = [
            clangxx, "-std=c++20", "-arch", "arm64", min_macos_flag,
            str(prebuilt / "recomp_discovery_runner.o"),
            str(prebuilt / "mac_window.o"),
            str(prebuilt / "audio_math.o"),
            str(prebuilt / "audio_capture.o"),
            str(prebuilt / "mixer.o"),
            f"-Wl,-force_load,{lib_exe}",
            f"-Wl,-force_load,{lib_dll}",
            str(prebuilt / "librecomp_runtime.a"),
        ]
        for fw in manifest["frameworks"]:
            link_cmd.extend(["-framework", fw])
        link_cmd.extend(["-o", str(out_bin)])
        subprocess.run(link_cmd, check=True)

        emit_progress(92, f"Assembling self-contained {output_app.name}...")
        stage_app = tmp / output_app.name
        contents = stage_app / "Contents"
        macos_dir = contents / "MacOS"
        res_dir = contents / "Resources"
        macos_dir.mkdir(parents=True)
        res_dir.mkdir(parents=True)

        shutil.copy2(out_bin, macos_dir / "dinerdash2_recomp_arm64")
        (macos_dir / "dinerdash2_recomp_arm64").chmod(0o755)

        launcher = macos_dir / "DinerDash2"
        launcher.write_text(
            "#!/bin/bash\n"
            'CONTENTS_DIR="$(cd "$(dirname "$0")/.." && pwd)"\n'
            'RES_DIR="$CONTENTS_DIR/Resources"\n'
            'cd "$RES_DIR" || exit 1\n'
            'export RECOMP_EXE="$RES_DIR/DinerDash2.exe"\n'
            'export RECOMP_WINDOW="${RECOMP_WINDOW:-1}"\n'
            'export RECOMP_METAL_GPU="${RECOMP_METAL_GPU:-1}"\n'
            'export RECOMP_LEGACY_WRITEBACK="${RECOMP_LEGACY_WRITEBACK:-1}"\n'
            'exec "$CONTENTS_DIR/MacOS/dinerdash2_recomp_arm64" "$@"\n',
            encoding="utf-8",
        )
        launcher.chmod(0o755)

        (contents / "Info.plist").write_text(
            '<?xml version="1.0" encoding="UTF-8"?>\n'
            '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n'
            '<plist version="1.0">\n'
            '<dict>\n'
            '    <key>CFBundleExecutable</key>\n'
            '    <string>DinerDash2</string>\n'
            '    <key>CFBundleIdentifier</key>\n'
            '    <string>cl.eurocondes.dinerdash2.arm64recomp</string>\n'
            '    <key>CFBundleName</key>\n'
            '    <string>Diner Dash 2</string>\n'
            '    <key>CFBundlePackageType</key>\n'
            '    <string>APPL</string>\n'
            '    <key>CFBundleShortVersionString</key>\n'
            '    <string>1.0.0.230</string>\n'
            '    <key>NSHighResolutionCapable</key>\n'
            '    <true/>\n'
            '    <key>NSAppSleepDisabled</key>\n'
            '    <true/>\n'
            '</dict>\n'
            '</plist>\n',
            encoding="utf-8",
        )

        shutil.copy2(exe_path, res_dir / "DinerDash2.exe")
        shutil.copy2(dll_path, res_dir / "pflib.dll")
        shutil.copytree(assets_dir, res_dir / "assets")
        (res_dir / "AppData").mkdir(exist_ok=True)
        (res_dir / "CommonAppData").mkdir(exist_ok=True)

        # Preserve existing savegame if user already had AppData inside their folder
        existing_appdata = find_ci_child(game_root, "appdata")
        if existing_appdata and existing_appdata.is_dir():
            shutil.copytree(existing_appdata, res_dir / "AppData", dirs_exist_ok=True)

        emit_progress(97, "Applying ad-hoc Apple Silicon code signature...")
        subprocess.run(["/usr/bin/codesign", "--force", "--deep", "--sign", "-", str(stage_app)], check=True)

        output_app.parent.mkdir(parents=True, exist_ok=True)
        if output_app.exists():
            shutil.rmtree(output_app)
        shutil.move(str(stage_app), str(output_app))

    emit_progress(100, f"Done! Created {output_app}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--install-dir", type=Path, required=True, help="User's Diner Dash 2 Windows installation folder")
    parser.add_argument("--output-app", type=Path, required=True, help="Destination path for Diner Dash 2.app")
    parser.add_argument("--payload-dir", type=Path, default=Path(__file__).resolve().parent.parent, help="Clean-room payload directory")
    parser.add_argument("--allow-unknown-hash", action="store_true", help="Skip strict SHA-256 check")
    args = parser.parse_args()

    try:
        build_app(
            args.install_dir.expanduser().resolve(),
            args.output_app.expanduser().resolve(),
            args.payload_dir.expanduser().resolve(),
            allow_unknown_hash=args.allow_unknown_hash,
        )
        return 0
    except Exception as exc:
        print(f"ERROR:{exc}", file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
