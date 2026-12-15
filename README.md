<h1 align="center">Persona 2: Innocent Sin — Nintendo 3DS Port (WIP)</h1>

An experimental **Nintendo 3DS homebrew port** of *Persona 2: Innocent Sin* (PSP) built on top of [**Persona2-PSP-Recomp**](https://github.com/Saumayd/Persona2-PSP-Recomp) and the [**Yakumo**](https://github.com/TeamGDB/Yakumo) static PSP-to-C++ recompilation framework.

> [!IMPORTANT]
> **NO GAME FILES INCLUDED**
>
> This repository contains **only source code, build configuration, and documentation**.
> It does **not** include any PSP ISO, `EBOOT.BIN`, `EBOOT.ELF`, assets, saves, or generated game-derived C++ units (`profiles/*/generated/`). You must dump your own legally owned copy of *Persona 2: Innocent Sin* (PSP) to extract game assets and generate/build the 3DS executable.

---

## Project Overview

This port runs the PSP version of *Persona 2: Innocent Sin* natively on Nintendo 3DS by combining:

- **Ahead-of-Time (AOT) MIPS-to-C++ recompilation** of the hottest game units (`P2IS_3DS_HOT_AOT`) compiled with `-Os -g0`,
- **Allegrex MIPS interpreter fallback** (`src/interpreter.cpp`) for cold/less-frequent code paths so the `.3dsx` binary stays compact (~21 MiB instead of exceeding 3DS RAM),
- **An experimental PICA200 (`citro3d`) hardware GPU renderer** (`profiles/p2_common/host/p2_3ds_gpu.cpp` + `p2_3ds_vshader.v.pica`), with a software renderer fallback (`p2_soft_gpu.cpp`),
- **Nintendo 3DS host layer** (`profiles/p2_common/host/p2_3ds_host.cpp`) providing `libctru` display setup, `ndsp` audio output, and 3DS-to-PSP input mapping.

---

## Current Status & Known Issues

This is an **active work-in-progress / experimental port**:

- **Boot & loading:** Boots into the game as `p2is.3dsx`, resolves HLE imports (`configs/nids.csv`), loads `EBOOT.ELF` and disc/data files from the SD card, and renders initial/autosave screens cleanly in Azahar with `citro3d` enabled.
- **Known graphical issues:** In-game menus still exhibit rendering bugs under the PICA200 backend (`p2_3ds_gpu.cpp`).
- **Performance:** Scenes that spend heavy time in non-AOT functions still hit interpreter bottlenecks, and performance on Old 3DS hardware needs further optimization and real-hardware verification.
- **Scope:** Currently focused on **Persona 2: Innocent Sin** (`profiles/p2is`). Real Old 3DS (`64 MiB`) full-game testing is still pending.

Detailed profiling notes and optimization tasks are tracked in [3DS_OPTIMIZATIONS.md](3DS_OPTIMIZATIONS.md).

---

## Key 3DS Port Features & Optimizations

### Memory & Old 3DS Compatibility
- **Streaming ELF loader (`src/elf32.cpp`):** Reads and loads `EBOOT.ELF` using a 16 KiB buffered chunk on `__3DS__` instead of allocating a full ~6 MiB copy of the ELF in heap memory.
- **Sparse AOT dispatch (`src/runtime.cpp`):** Uses a sparse 16 KiB-page lookup table (`CtrDirectTable`) on `__3DS__` instead of contiguous multi-megabyte dispatch/chainable arrays, and avoids inserting generated `recomp_unit_*` metadata strings into `std::unordered_map` (reducing heap usage from ~42 MiB to ~35 MiB in testing).
- **Hybrid Hot-AOT Registry (`profiles/p2is/CMakeLists.txt`, `profiles/p2is/host/generated_3ds_hot_registry.cpp`):** Links the 38 hottest AOT units (`_p2is_3ds_hot_units`) and stubs cold units so execution automatically falls back to the Allegrex interpreter (`g_budget = 16384` on `__3DS__`).
- **Trimmed RAM footprint:** Configures `32 MiB` PSP guest RAM (`profiles/p2is/host/main.cpp`) and sets `__ctru_linear_heap_size` to `3.25 MiB` (`3328 * 1024` bytes in `profiles/p2_common/host/p2_3ds_host.cpp`).
- **New 3DS speedup (`profiles/p2_common/host/p2_3ds_host.cpp`):** Checks `APT_CheckNew3DS()` at boot and enables `osSetSpeedupEnable(true)` (804 MHz CPU + L2 cache) on New 3DS without crashing Old 3DS consoles.

### PICA200 (`citro3d`) Hardware GPU Backend
- **Unified PICA200 vertex shader (`profiles/p2_common/host/p2_3ds_vshader.v.pica`):** Assembled with `picasso` via `profiles/p2_common/cmake/bin2hpp.cmake`.
- **Texture pipeline (`profiles/p2_common/host/p2_3ds_gpu.cpp`):** Decodes PSP textures, converts them to PICA200 8×8 Morton-swizzled layout in VRAM/linear memory, synchronizes `C3D_SyncTextureCopy` transfers across `C3D_FRAME_SYNCDRAW` frames, and avoids redundant hashing with a per-frame `FrameTexMemo` lookup cache.
- **Batching & state diffing:** Tracks C3D render/TEV/blend state changes and batches consecutive compatible quads/sprites into `GPU_TRIANGLES` draws.

### Display, Audio & Controls
- **Display:** `400×240` top screen in `GSP_RGB565_OES` (double-buffered) + bottom debug console (`consoleInit`).
- **Audio:** 6 stereo PCM16 `ndsp` channels at `44100 Hz` with linear interpolation (`linearAlloc` wave buffers).

| Nintendo 3DS | PSP |
| --- | --- |
| Circle Pad | Analog Stick |
| D-Pad | D-Pad |
| `A` / `B` / `X` / `Y` | `Circle` / `Cross` / `Triangle` / `Square` |
| `L` / `R` | `L` / `R` Triggers |
| `START` / `SELECT` | `START` / `SELECT` |

---

## Building for Nintendo 3DS

### Prerequisites
- **devkitPro** with **devkitARM**, `libctru`, `citro3d`, `picasso`, `3dsxtool`, and `smdhtool`
- **CMake** (>= 3.20) & **Ninja** (optional: `ccache`)
- Your own legal *Persona 2: Innocent Sin* PSP ISO to extract game files into `profiles/p2is/game/` and generate AOT C++ sources into `profiles/p2is/generated/` (see [profiles/p2is/README.md](profiles/p2is/README.md) and [PERSONA2_SETUP.md](PERSONA2_SETUP.md))

### 1. Prepare Game Data & Generate AOT Code (Host)
Follow [profiles/p2is/README.md](profiles/p2is/README.md) to decrypt `EBOOT.BIN` -> `profiles/p2is/game/EBOOT.ELF` and run `profiles/p2is/scripts/generate.ps1` so `profiles/p2is/generated/generated_unit_*.cpp` exists locally.

### 2. Configure & Build `.3dsx` (devkitARM)
Run inside a devkitPro MSYS2 / devkitARM shell (or with `/opt/devkitpro/cmake/3DS.cmake` available):

```bash
cmake -S . -B out/3ds-p2is -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/3DS.cmake \
  -DCMAKE_BUILD_TYPE=Release \
  -DPSPRECOMP_PROFILE=p2is \
  -DP2IS_3DS_HOT_AOT=ON \
  -DPSPRECOMP_BUILD_TESTS=OFF

cmake --build out/3ds-p2is --target Yakumo -j2
```

The output homebrew binary will be generated at:
- `out/3ds-p2is/bin/p2is.3dsx` (plus `out/3ds-p2is/bin/p2is.smdh`)

> [!TIP]
> Keep build parallelism low (`-j2`) when compiling generated AOT units, as each unit requires significant compiler memory.

---

## SD Card Setup (3DS / Azahar)

Copy the built homebrew and your own extracted PSP game files onto your 3DS SD card (or Azahar `sdmc` folder):

```text
sdmc:/3ds/p2is/
├── p2is.3dsx
├── configs/
│   └── nids.csv          # copied from configs/nids.csv in this repo
└── game/                 # your own dumped EBOOT.ELF, disc.iso / PSP_GAME files
```

### Optional Diagnostics
Create an empty file at `sdmc:/3ds/p2is/verify_on` before launching to enable diagnostic logging (`sdmc:/3ds/p2is/boot.log` with `[3ds-mem]`, `[3ds-perf]`, `[gpu-prof]`) and periodic framebuffer captures (`hw_frame*.ppm`). Remove it for normal gameplay.

---

## Key Files Added / Modified for 3DS

- `profiles/p2_common/host/p2_3ds_host.cpp` / `.hpp` — 3DS `libctru` lifecycle, memory/heap setup, New 3DS speedup, `ndsp` audio, input polling
- `profiles/p2_common/host/p2_3ds_gpu.cpp` / `.hpp` — Experimental `citro3d` / PICA200 GE renderer backend
- `profiles/p2_common/host/p2_3ds_vshader.v.pica` — PICA200 vertex shader
- `profiles/p2_common/cmake/p2_host.cmake` & `bin2hpp.cmake` — `citro3d`, `picasso`, `.smdh`, and `.3dsx` build integration
- `profiles/p2is/CMakeLists.txt` & `profiles/p2is/host/generated_3ds_hot_registry.cpp` — Hybrid 38-unit hot-AOT configuration for 3DS
- `src/runtime.cpp` & `src/elf32.cpp` — Sparse `CtrDirectTable` dispatch and 16 KiB streaming ELF loader for `__3DS__`
- `3DS_OPTIMIZATIONS.md` — Technical notes and optimization checklist (in French)

For desktop (Windows / Linux) & Android build/usage instructions from upstream, see [PERSONA2_SETUP.md](PERSONA2_SETUP.md), [profiles/p2_common/WINDOWS_SETUP.md](profiles/p2_common/WINDOWS_SETUP.md), [profiles/p2_common/LINUX_SETUP.md](profiles/p2_common/LINUX_SETUP.md), and [profiles/p2_common/packaging/android/ANDROID_SETUP.md](profiles/p2_common/packaging/android/ANDROID_SETUP.md).

---

## Credits & License

- Built on [**Persona2-PSP-Recomp**](https://github.com/Saumayd/Persona2-PSP-Recomp) and [**Yakumo**](https://github.com/TeamGDB/Yakumo).
- Repository code is licensed under the [MIT License](LICENSE) (except `profiles/mhp3rd/host/adhoc/`, see its README).
- *Persona 2: Innocent Sin* and *Persona 2: Eternal Punishment* belong to **ATLUS / SEGA**.
