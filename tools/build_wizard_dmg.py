#!/usr/bin/env python3
"""
Builds `Eurocondes Runtime Wizard.app` (native SwiftUI/AppKit arm64 binary)
and packages it into a clean-room `.dmg` installer (`dist/Eurocondes-DD2-Runtime-Wizard-v1.0-arm64.dmg`).

Zero proprietary PlayFirst files or user-specific paths are included in the `.dmg`.
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WIZARD_SRC = ROOT / "wizard/EurocondesWizard.swift"
LOGO_SRC = ROOT / "wizard/Resources/eurocondes_logo.png"
DIST_DIR = ROOT / "dist"
DMG_NAME = "Eurocondes-DD2-Runtime-Wizard-v1.0.1-arm64.dmg"


def build_dmg(skip_prebuild: bool = False) -> Path:
    if not skip_prebuild or not (ROOT / "runtime_prebuilt/librecomp_runtime.a").exists():
        subprocess.run(
            [sys.executable, str(ROOT / "tools/build_recomp_runtime.py"), "--mode", "prebuild-runtime"],
            check=True,
        )

    DIST_DIR.mkdir(parents=True, exist_ok=True)
    app_dir = DIST_DIR / "Eurocondes Runtime Wizard.app"
    if app_dir.exists():
        shutil.rmtree(app_dir)

    contents = app_dir / "Contents"
    macos_dir = contents / "MacOS"
    res_dir = contents / "Resources"
    payload_dir = res_dir / "payload"
    macos_dir.mkdir(parents=True)
    res_dir.mkdir(parents=True)
    payload_dir.mkdir(parents=True)

    # 1. Compile native SwiftUI/AppKit Wizard binary for arm64
    wizard_bin = macos_dir / "EurocondesWizard"
    print("[wizard] Compiling EurocondesWizard.swift for arm64...")
    subprocess.run(
        [
            "/usr/bin/swiftc",
            "-O",
            "-target", "arm64-apple-macosx12.0",
            "-parse-as-library",
            str(WIZARD_SRC),
            "-o", str(wizard_bin),
        ],
        check=True,
    )
    wizard_bin.chmod(0o755)

    # 2. Bundle Info.plist + visual/legal resources
    (contents / "Info.plist").write_text(
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n'
        '<plist version="1.0">\n'
        '<dict>\n'
        '    <key>CFBundleExecutable</key>\n'
        '    <string>EurocondesWizard</string>\n'
        '    <key>CFBundleIdentifier</key>\n'
        '    <string>cl.eurocondes.dinerdash2.wizard</string>\n'
        '    <key>CFBundleName</key>\n'
        '    <string>Eurocondes Runtime Wizard</string>\n'
        '    <key>CFBundleDisplayName</key>\n'
        '    <string>Eurocondes Runtime Wizard</string>\n'
        '    <key>CFBundlePackageType</key>\n'
        '    <string>APPL</string>\n'
        '    <key>CFBundleShortVersionString</key>\n'
        '    <string>1.0.1</string>\n'
        '    <key>CFBundleVersion</key>\n'
        '    <string>2</string>\n'
        '    <key>NSHighResolutionCapable</key>\n'
        '    <true/>\n'
        '</dict>\n'
        '</plist>\n',
        encoding="utf-8",
    )
    shutil.copy2(LOGO_SRC, res_dir / "eurocondes_logo.png")
    shutil.copy2(ROOT / "LICENSE.md", res_dir / "LICENSE.md")

    # 3. Populate clean-room payload
    shutil.copy2(ROOT / "game.toml", payload_dir / "game.toml")
    shutil.copy2(ROOT / "globals.toml", payload_dir / "globals.toml")
    shutil.copy2(ROOT / "LICENSE.md", payload_dir / "LICENSE.md")

    payload_tools = payload_dir / "tools"
    payload_tools.mkdir(parents=True)
    for tname in (
        "recomp_from_install.py",
        "export_listings.py",
        "pe_utils.py",
        "apply_audio_gen_patches.py",
    ):
        shutil.copy2(ROOT / "tools" / tname, payload_tools / tname)

    shutil.copytree(ROOT / "runtime_prebuilt", payload_dir / "runtime_prebuilt")

    kit_dst = payload_dir / "recomp-kit"
    (kit_dst / "tools/recomp").mkdir(parents=True)
    shutil.copy2(ROOT / "recomp-kit/LICENSE", kit_dst / "LICENSE")
    shutil.copy2(ROOT / "recomp-kit/NOTICE", kit_dst / "NOTICE")
    shutil.copy2(ROOT / "recomp-kit/tools/game_config.py", kit_dst / "tools/game_config.py")
    shutil.copy2(ROOT / "recomp-kit/tools/recomp/translate.py", kit_dst / "tools/recomp/translate.py")

    # 4. Ad-hoc codesign the Wizard app
    print("[wizard] Signing Eurocondes Runtime Wizard.app...")
    subprocess.run(["/usr/bin/codesign", "--force", "--deep", "--sign", "-", str(app_dir)], check=True)

    # 5. Package compressed UDZO .dmg with /Applications symlink
    dmg_path = DIST_DIR / DMG_NAME
    if dmg_path.exists():
        dmg_path.unlink()

    with tempfile.TemporaryDirectory(prefix="eurocondes_dmg_") as stage_str:
        stage = Path(stage_str)
        shutil.copytree(app_dir, stage / app_dir.name, symlinks=True)
        os.symlink("/Applications", stage / "Applications")
        shutil.copy2(ROOT / "LICENSE.md", stage / "LICENSE.md")
        print(f"[wizard] Creating {dmg_path.name}...")
        subprocess.run(
            [
                "/usr/bin/hdiutil", "create",
                "-volname", "Eurocondes DD2 Wizard",
                "-srcfolder", str(stage),
                "-ov",
                "-format", "UDZO",
                str(dmg_path),
            ],
            check=True,
        )

    size_mb = dmg_path.stat().st_size / (1024 * 1024)
    print(f"[wizard] Built {dmg_path} ({size_mb:.2f} MB)")
    return dmg_path


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--skip-prebuild", action="store_true", help="Reuse existing runtime_prebuilt/")
    args = parser.parse_args()
    build_dmg(skip_prebuild=args.skip_prebuild)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
