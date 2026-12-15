# Persona 2: Eternal Punishment (`p2ep`, PSP `NPJH-50581` + `P2-EP-PSP`)

Greenfield static-recompilation profile for *Persona 2: Eternal Punishment* (PSP) built on `TeamGDB/Yakumo`.

See the [shared setup guide](../p2_common/README.md#import-psp-saves) for importing PSP saves.

## Quick Start (Once Your Legal Patched `NPJH-50581` ISO Is Ready)
1. Apply `sayucchin/P2-EP-PSP` (`p2ep_en_v1.0.zip`) to your legal Japanese ISO first if playing in English (which also strips encrypted Install Data).
2. Prepare & decrypt `EBOOT.BIN` -> `profiles/p2ep/game/EBOOT.ELF` (skips any Install Data automatically):
   ```powershell
   .\profiles\p2ep\scripts\prepare_game.ps1 -IsoPath "D:\isos\Persona2_EP_NPJH50581_EN.iso" -ExtractUsrdir
   ```
3. Configure & build the framework tools + bootstrap:
   ```powershell
   cmake -S . -B out/p2ep -G Ninja -DCMAKE_BUILD_TYPE=Release -DPSPRECOMP_PROFILE=p2ep -DCMAKE_PREFIX_PATH="C:/Users/RAVINDRA.LAPTOP-EA61MHKV/Projects/deps/SDL3-3.4.16"
   cmake --build out/p2ep --target psp_analyze psp_recomp Yakumo
   ```
4. Analyze & generate AOT C++ corpus into `profiles/p2ep/generated/`:
   ```powershell
   .\profiles\p2ep\scripts\generate.ps1
   cmake -S . -B out/p2ep
   cmake --build out/p2ep --target Yakumo
   ```
