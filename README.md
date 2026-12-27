<p align="center">
  <img src="wizard/Resources/eurocondes_logo.png" alt="Eurocondes Saint Tropez" width="460" />
</p>

<h1 align="center">Diner Dash 2: Restaurant Rescue — Native Apple Silicon (ARM64 + Metal)</h1>

<p align="center">
  <strong>Static Dual-PE Recompilation &amp; Native macOS Runtime by Eurocondes</strong><br/>
  <em>No original game code or assets by PlayFirst, Inc. are included in this repository or its releases.</em>
</p>

---

## Overview

**Diner Dash 2: Restaurant Rescue** (PlayFirst, Inc., 2006) statically recompiled from 32-bit x86 Windows PE binaries (`DinerDash2.exe` + `pflib.dll`) into native **Apple Silicon ARM64** machine code, running directly on **macOS AppKit**, **Metal GPU**, **`IOSurface` triple-buffering**, and **CoreAudio (`AudioQueue`)**—with **zero JIT, zero Wine, and zero x86 emulation** at runtime.

Powered by our PlayFirst-specialized fork of `recomp-kit`: [`eurocondes/recomp-kit`](https://github.com/eurocondes/recomp-kit).

---

## Highlights & Architectural Advances

- **Dual-PE Static Recompilation**: Translates both `DinerDash2.exe` (`0x00400000`, 1,724 functions) and PlayFirst's Playground SDK `pflib.dll` (`0x10000000`, 4,103 functions) into native C11/ARM64 linked with unified guest memory and full IAT export resolution (`596` patched IAT entries).
- **Metal GPU Unified-Memory Backend (Default)**: Renders Direct3D triangle batches natively on Apple Silicon (`MTLStorageModeShared`), eliminating per-frame staging buffer blits.
- **8-Bit Palettized Texture Cache + 128 MB VRAM Reporting**: Separates `pixel_revision` from palette updates and caches GPU texture variants by `(handle, pixel_revision, variant_hash)`, eliminating texture cache thrashing and CPU RGBA re-decoding.
- **`O(log F)` Guest Heap Allocator**: Replaces linear free-list scanning with a size-indexed best-fit tree (`g_free_by_size`).
- **`IOSurface` Triple-Buffering**: Presents frames via a 3-slot `IOSurfaceRef` ring (`'BGRA'`) instead of per-frame `CGImageCreate` copies.
- **Zero-Stall Ogg Vorbis Audio**: Pre-decodes and caches `.ogg` PCM segments in guest RAM (`TOggSpooler::Init`) with a 50 ms streaming refill interval and early-exit `TSoundManager::Unlock` critical-section fixes.

---

## Measured Performance (Argon VIII — Italian Restaurant, 2,640 Active Frames)

| Metric | Before (CPU `FakeDevice`) | After (Metal GPU + Caches + `IOSurface`) | Improvement |
|---|---|---|---|
| **Mean Frame Time / FPS** | `41.58 ms` (`24.1 FPS`) | **`16.45 ms` (`60.8 FPS`)** | **Locked 60 FPS native** |
| **Median (`P50`)** | `24.13 ms` (`41.4 FPS`) | **`16.38 ms` (`61.1 FPS`)** | **Exact 60 Hz cadence** |
| **`P95` / `P99`** | `42.20 ms` / `49.97 ms` | **`20.56 ms` / `25.73 ms`** | **~2× faster** |
| **Frames `> 100 ms` / `> 500 ms`** | `31` / `6` (max `1,636.69 ms`) | **`0` / `0`** (max `64.86 ms`) | **100% eliminated** |
| **`TGame::Paint`** | `14.37 ms/frame` | **`0.92 ms/frame`** | **15.6× faster (Metal GPU)** |
| **`TGame::Update`** | `7.22 ms/frame` (spikes `1,630 ms`) | **`1.18 ms/frame`** (`TexLoad = 0.00 ms`) | **6.1× faster, zero thrashing** |
| **Audio (`.ogg` segments)** | Spikes of `35–103 ms` | **`0.11 ms/frame`** | **No Vorbis stutters** |
| **Window Upload** | `4.38 ms/frame` (spikes `41.3 ms`) | **`0.09 ms/frame`** | **48.7× faster (`IOSurface`)** |
| **Free Frame Headroom** | `0.15 ms/frame` | **`10.94 ms/frame`** (~66% idle) | **~5.5 ms active work/frame** |

---

## Quick Start (Eurocondes Runtime Wizard `.dmg`)

1. Download **`Eurocondes-DD2-Runtime-Wizard-v1.0-arm64.dmg`** from [**GitHub Releases**](https://github.com/eurocondes/dinerdash2-recomp/releases).
2. Open the `.dmg` and drag **Eurocondes Runtime Wizard** to **Applications** (or launch it directly).
   > *If macOS prompts for Xcode Command Line Tools (`clang`), click **Install Developer Tools** inside the Wizard.*
3. Drag or browse to your legally owned Windows installation folder of **Diner Dash 2: Restaurant Rescue** (containing `DinerDash2.exe`, `pflib.dll`, and `assets/`).
4. Wait ~20 seconds while the Wizard validates SHA-256 checksums, translates both PE binaries to C, applies the 6 audio patches, compiles for ARM64, and outputs a self-contained **`Diner Dash 2.app`**.
5. Click **Launch Diner Dash 2** and play!

### Supported Original Game Binaries (SHA-256)

| File | Expected SHA-256 |
|---|---|
| `dinerdash2.exe` | `a4bd1d7f60515f918cb78f33cd4ad834247d54480efeee01383bad133da891af` |
| `pflib.dll` | `a35ef09b1bbcf6e3ede884bc18fdb89bf65c27dd5ec15931680158e202017d30` |

---

## Build From Source (Developers)

```sh
git clone --recursive https://github.com/eurocondes/dinerdash2-recomp.git
cd dinerdash2-recomp

# 1. Prebuild the clean-room ARM64 runtime library
python3 tools/build_recomp_runtime.py --mode prebuild-runtime

# 2. Build a self-contained Diner Dash 2.app from your local Windows game folder
python3 tools/recomp_from_install.py \
  --install-dir "/path/to/Diner Dash 2" \
  --output-app "/Applications/Diner Dash 2.app"

# 3. (Optional) Package the Eurocondes Runtime Wizard .dmg
python3 tools/build_wizard_dmg.py --skip-prebuild

# 4. Run the clean-room repository audit
python3 tools/audit_clean_room.py
```

### Repository Structure

```text
dinerdash2-recomp/
├── LICENSE.md                        # Revista Gentes License Agreement (MIT + PlayFirst IP Notice)
├── README.md
├── game.toml                         # Dual-PE config, entry points, and hook addresses
├── globals.toml                      # Curated Diner Dash 2 global addresses & symbols
├── recomp-kit/                       # Git submodule -> eurocondes/recomp-kit (PlayFirst/Metal fork)
├── src/
│   ├── mac_window.h / .mm            # AppKit window, IOSurface triple-buffer, CoreAudio sink
│   └── recomp_discovery_runner.cpp   # Native ARM64 entry, Metal init, Ogg PCM cache, profiler
├── tools/
│   ├── pe_utils.py                   # Pure-stdlib 32-bit PE parser
│   ├── export_listings.py            # Recursive-descent CFG x86 listing exporter
│   ├── apply_audio_gen_patches.py    # 6 idempotent C patches for pflib audio & mutex safety
│   ├── build_recomp_runtime.py       # Prebuilt runtime & developer full-build driver
│   ├── recomp_from_install.py        # End-to-end install-folder -> Diner Dash 2.app pipeline
│   ├── build_wizard_dmg.py           # Compiles SwiftUI Wizard and packages UDZO .dmg
│   └── audit_clean_room.py           # Verifies zero proprietary PlayFirst files/leaks
└── wizard/
    ├── EurocondesWizard.swift        # Native macOS Eurocondes Runtime Wizard UI
    └── Resources/eurocondes_logo.png # Eurocondes Saint Tropez emblem
```

---

## Credits & Legal

- **Recompilation Framework**: [`veritr1x/recomp-kit`](https://github.com/veritr1x/recomp-kit) (upstream MIT + `NOTICE`), extended in [`eurocondes/recomp-kit`](https://github.com/eurocondes/recomp-kit).
- **Original Game**: *Diner Dash 2: Restaurant Rescue* © PlayFirst, Inc. All rights reserved. This project is an independent clean-room runtime compatibility effort and is not affiliated with or endorsed by PlayFirst, Inc.
- **License**: Distributed under the **Revista Gentes License Agreement** — see [`LICENSE.md`](LICENSE.md).
- **Recomp Buddy** featured us! Under the code decompbuddy-e55c6d8a0c73f0e6
