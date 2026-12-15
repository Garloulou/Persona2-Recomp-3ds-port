# Persona 2: Innocent Sin (`p2is`, PSP `ULUS-10584`)

Greenfield static-recompilation profile for *Persona 2: Innocent Sin* (PSP) built on `TeamGDB/Yakumo`.

See the [shared setup guide](../p2_common/README.md) for PSP save import and the Japanese-voice undub.

## Quick Start (Once Your Legal `ULUS-10584` ISO Is Ready)
1. Prepare & decrypt `EBOOT.BIN` -> `profiles/p2is/game/EBOOT.ELF`:
   ```powershell
   .\profiles\p2is\scripts\prepare_game.ps1 -IsoPath "D:\isos\Persona2_IS_ULUS10584.iso" -ExtractUsrdir
   ```
2. Configure & build the framework tools + bootstrap:
   ```powershell
   cmake -S . -B out/p2is -G Ninja -DCMAKE_BUILD_TYPE=Release -DPSPRECOMP_PROFILE=p2is -DCMAKE_PREFIX_PATH="C:/Users/RAVINDRA.LAPTOP-EA61MHKV/Projects/deps/SDL3-3.4.16"
   cmake --build out/p2is --target psp_analyze psp_recomp Yakumo
   ```
3. Analyze & generate AOT C++ corpus into `profiles/p2is/generated/`:
   ```powershell
   .\profiles\p2is\scripts\generate.ps1
   cmake -S . -B out/p2is
   cmake --build out/p2is --target Yakumo
   ```
