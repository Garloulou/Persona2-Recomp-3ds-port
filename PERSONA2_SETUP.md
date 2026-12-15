# Persona 2 Duology (PSP) — Local Dev & Prerequisites Setup

**Workspace:** `C:\Users\RAVINDRA.LAPTOP-EA61MHKV\Desktop\Persona2-PSP-Recomp` (forked from `TeamGDB/Yakumo`)

---

## 1. Prerequisites Installed & Verified
| Prerequisite | Status | Location / Version |
| :--- | :---: | :--- |
| **Git for Windows** | Installed | `C:\Program Files\Git\cmd\git.exe` |
| **CMake** | Installed | `C:\Users\RAVINDRA.LAPTOP-EA61MHKV\scoop\shims\cmake.exe` (`4.5.1`) |
| **Ninja** | Installed | `C:\Users\RAVINDRA.LAPTOP-EA61MHKV\scoop\shims\ninja.exe` |
| **ccache** | Installed | `C:\Users\RAVINDRA.LAPTOP-EA61MHKV\scoop\shims\ccache.exe` (`4.14.4`) |
| **Python 3** | Installed | `C:\Python314\python.exe` |
| **MSYS2 UCRT64 GCC** | Installed | `C:\msys64\ucrt64\bin\g++.exe` (`15.2.0`) |
| **SDL3 (VC Dev)** | Installed | `C:\Users\RAVINDRA.LAPTOP-EA61MHKV\Projects\deps\SDL3-3.4.16` |
| **pspdecrypt (External)** | Installed | `C:\Users\RAVINDRA.LAPTOP-EA61MHKV\Projects\deps\pspdecrypt\pspdecrypt.exe` (`1.0`) |
| **Android SDK + ADB** | Installed | `C:\Users\RAVINDRA.LAPTOP-EA61MHKV\scoop\apps\android-clt\current` (`platform-tools`, `android-35`, `build-tools;35.0.1`) |
| **Android NDK r28c** | Installed | `C:\Users\RAVINDRA.LAPTOP-EA61MHKV\scoop\apps\android-clt\current\ndk\28.2.13676358` (`Clang 19.0.1`, `arm64-v8a`) |

---

### Portable SDL3 / FFmpeg folders (no MSYS2)
The Windows launcher (`Persona2Recompiler.exe`) also detects dependency folders placed next to it or in its parent folder, so MSYS2 is not required:

- `SDL3*` — an extracted SDL3 MinGW development package (`include/SDL3/SDL.h`, `lib/cmake/SDL3/SDL3Config.cmake`; the `x86_64-w64-mingw32` subfolder is also accepted).
- `ffmpeg*` — an extracted shared FFmpeg build (`include/libavcodec/avcodec.h`, `lib/libavcodec.dll.a` or `lib/avcodec.lib`, `bin/*.dll`).

The launcher passes the FFmpeg folder to CMake as `P2_FFMPEG_ROOT`. For manual builds, pass `-DP2_FFMPEG_ROOT=<prefix>` or set the `FFMPEG_ROOT` environment variable; the FFmpeg DLLs are then copied next to the game executable.

---

## 2. Remaining Admin-UAC Prerequisites (Run Once in Elevated PowerShell)
Two Windows-only GUI/MSVC dependencies require UAC elevation to install system-wide:

1. **LunarG Vulkan SDK** (for `Vulkan::Vulkan` + `glslangValidator` shader compilation on Windows):
   ```powershell
   winget install --id KhronosGroup.VulkanSDK --exact --accept-source-agreements --accept-package-agreements
   ```
2. **Visual Studio 2022 Build Tools (Desktop development with C++)** (optional if you prefer MSVC over UCRT64 GCC; required by upstream `Yakumo` overlay DLLs):
   ```powershell
   winget install --id Microsoft.VisualStudio.2022.BuildTools --exact --accept-source-agreements --accept-package-agreements --override "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
   ```
3. *(Recommended)* Disable the Windows Store `python3.exe` App Execution Alias under **Settings -> Apps -> Advanced app settings -> App execution aliases** (or run PowerShell `.ps1` scripts under `profiles/p2*/scripts/`).

---

## 3. Next Commands Once You Have Your Game Dumps

### Part 1: *Persona 2: Innocent Sin* (`ULUS-10584`) — **Prepared & AOT-Compiled**
- **Verified Dumps (`profiles/p2is/game/`):**
  - Encrypted `EBOOT.BIN` SHA-256: `cf55c3c7cf6c1ec375c3afc304b243a0cb48b34dce3f83b9b3f204d2e7ed693e`
  - Decrypted `EBOOT.ELF` SHA-256: `7b6535864d047d044416535b04ff6419adfc7247a4896904ceff4f89fb0d9677`
  - Module: `pspsys` | `load_base = 0x08804000` | `entry_runtime = 0x08804108` | `gp = 0x08CAA400`
  - Relocations: `182832` (`0` unsupported, `0` invalid) | Imports: `212` across `22` libraries (`0` `sceFont` imports)
  - AOT corpus (`profiles/p2is/generated/`): `213` generated translation units (`generated_unit_0000.cpp`..`generated_unit_0212.cpp`) + `generated_registry.cpp` (`10610` functions, `871674` registered block entries, `0` unsupported instructions, `0` truncated functions)
- **Run commands (Windows UCRT64 build in `out/p2is-win`):**
```powershell
cd C:\Users\RAVINDRA.LAPTOP-EA61MHKV\Desktop\Persona2-PSP-Recomp
.\profiles\p2is\scripts\prepare_game.ps1 -IsoPath "PATH\TO\Persona2_IS_ULUS10584.iso" -ExtractUsrdir
.\profiles\p2is\scripts\generate.ps1 -BuildDir "out\p2is-win"
cmake --build out\p2is-win --target Yakumo -j 3
.\out\p2is-win\bin\p2is.exe .\profiles\p2is\game
```

### Part 2: *Persona 2: Eternal Punishment* (`NPJH-50581` + `sayucchin/P2-EP-PSP`)
1. Apply `sayucchin/P2-EP-PSP` (`p2ep_en_v1.0.zip`) to your legal Japanese ISO first (which also strips encrypted UMD Install Data).
2. Prepare & generate:
```powershell
cd C:\Users\RAVINDRA.LAPTOP-EA61MHKV\Desktop\Persona2-PSP-Recomp
.\profiles\p2ep\scripts\prepare_game.ps1 -IsoPath "PATH\TO\Persona2_EP_NPJH50581_EN.iso" -ExtractUsrdir
.\profiles\p2ep\scripts\generate.ps1 -BuildDir "out\p2ep-win"
```

## Optional Python decryption for local preparation

The shared ISO preparation CLI accepts a trusted local Python decryptor with
the same positional arguments as the [French localization project's reference
script](https://github.com/Grimoire-du-Coeur/P2-IS-FR-PSP/blob/main/p2is/outils/decrypt_eboot.py).
Install the script's dependencies in the Python environment you use for setup
(the reference uses `cryptography`). Supply a local version configured with your
own keys. Keep the script and its key configuration outside the checkout.

```powershell
python profiles/p2_common/tools/prepare_p2_iso.py --profile p2is --iso "<your PSP ISO>" --python-decrypt-script "<your local decrypt_eboot.py>"
```

The script receives the extracted `EBOOT.BIN` path and a temporary output
path. It must exit successfully and emit a plaintext, little-endian MIPS ELF32.
Use a decryptor that rejects unsupported tags and integrity failures. PRXType2
support depends on the local script and the dump. The preparation CLI uses
`pspdecrypt` by default and copies executables that are already plaintext.
