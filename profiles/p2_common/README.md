# Persona 2 Duology Shared Profile Layer (`p2_common`)

Shared infrastructure for both untouched PSP Persona 2 static-recompilation profiles:
- `p2is` — *Persona 2: Innocent Sin* (`ULUS-10584`, USA)
- `p2ep` — *Persona 2: Eternal Punishment* (`NPJH-50581` / `ULJM-06081` + `sayucchin/P2-EP-PSP` English patch)

## Windows recompiler

For automatic setup, patch selection and save import, see [Windows setup](WINDOWS_SETUP.md).
For the first Windows bundle, see [the upgrade guide](UPGRADE_FIRST_WINDOWS_BUILD.md).

## Shared Responsibilities
- `tools/prepare_p2_iso.py`: Reuses `profiles/mhp3rd/tools/extract_iso.py` to inspect `PARAM.SFO`, extract `SYSDIR/EBOOT.BIN` & `.prx` modules, skip UMD `Install Data` payloads, invoke external `pspdecrypt.exe`, and populate `profiles/<id>/game/`.
- `host/p2_bootstrap.{hpp,cpp}`: Shared `Elf32Image` loader, `64 MiB` `psprecomp::Runtime` setup, `ms0:/PSP/SAVEDATA/` path wiring (supporting `ULUS10584` -> `NPJH50581` save import), and `30 Hz` simulation-lock configuration stub.

## Import PSP saves

With the game closed, select its profile in the v1.1 launcher and click **Import PSP Saves**. Select a slot folder, the PSP memory stick, or a backup of its `PSP/SAVEDATA` directory. If you prefer PowerShell, run the matching script from the repository root:

```powershell
.\profiles\p2is\scripts\prepare_game.ps1 -PspSaves "E:\PSP\SAVEDATA"
.\profiles\p2ep\scripts\prepare_game.ps1 -PspSaves "E:\PSP\SAVEDATA"
```

You can also pass a single slot folder or the memory stick root. Keep the original folder name and `PARAM.SFO`. The importer copies matching folders into the game's local `ms0/PSP/SAVEDATA` and skips any occupied slot. Launch the matching build and select **Load Game**. The port reads the PSP metadata and decrypts protected data with the key supplied by the game. Existing plaintext PC saves still load.

## Innocent Sin undub

Use AlternativeZero's [Undub Addendum release](https://gbatemp.net/threads/release-persona-2-innocent-sin-undub-addendum.472919/) and a clean USA `ULUS-10584` ISO. Extract `P2IS_UNDUB_v1.0.xdelta` from the archive and use [xdelta3](https://github.com/jmacd/xdelta/releases) to prepare the game:

```powershell
.\profiles\p2is\scripts\prepare_game.ps1 -IsoPath "D:\IS.iso" -UndubPatch "D:\P2IS_UNDUB_v1.0.xdelta" -Xdelta3Path "D:\Tools\xdelta3.exe"
.\profiles\p2is\scripts\generate.ps1 -BuildDir "out\p2is-win"
cmake --build out\p2is-win --target Yakumo -j 2
```

You can omit `-Xdelta3Path` when `xdelta3` is on PATH. The patch is applied to a temporary ISO before setup reads it. The original dump and the local save directory are preserved. Regenerate and rebuild after switching between the clean and undub versions so the compiled code matches the prepared executable. For Eternal Punishment, use the existing [PSP English translation](https://github.com/sayucchin/P2-EP-PSP) workflow with the Japanese release.

## Optional mods on Windows

Build the game once, close it, then select the title and choose **Optional Mods** in the Recompiler. The manager needs Python 3.11 or newer with Tkinter on PATH. The command-line installer works without Tkinter.

| ID | Game | Content |
| --- | --- | --- |
| [308752](https://gamebanana.com/mods/308752) | Innocent Sin | HD UI |
| [451629](https://gamebanana.com/mods/451629) | Innocent Sin | HD UI Portrait Edits, applied over 308752 |
| [376821](https://gamebanana.com/mods/376821) | Innocent Sin | Modern button prompts |
| [489695](https://gamebanana.com/mods/489695) | Eternal Punishment | Modern button prompts |
| [420385](https://gamebanana.com/mods/420385) | Eternal Punishment | HD opening |
| [ep-ppsspp](https://forums.ppsspp.org/showthread.php?tid=28838) | Eternal Punishment | UI Upscale v0.50 |
| [458681](https://gamebanana.com/mods/458681) | Innocent Sin | Climax Theatre DLC enabler |

GameBanana downloads resolve through its API and are checked against the expected size and SHA-256 before installation. For the forum pack, open **Source page**, download the author's ZIP, then select it in **Install**. Install the IS HD UI before its portrait edits. For EP you can use the prompts' **No Mods** variant by itself or the variant labeled **ryuubu UI Upscale Mod** with the forum pack. Restart the game after installing or removing a mod. In F1 settings, enable **HD Textures** and use Direct3D 11, Direct3D 12, or Vulkan for the texture packs. Use the original prompt style if you want to see the downloaded prompt art without the game's built-in prompt overlay. The HD opening plays automatically when EP opens its opening movie.

```powershell
python profiles/p2_common/tools/p2_mods.py list
python profiles/p2_common/tools/p2_mods.py install 308752
python profiles/p2_common/tools/p2_mods.py install 451629
python profiles/p2_common/tools/p2_mods.py install ep-ppsspp --archive "EternalPunishment.zip"
python profiles/p2_common/tools/p2_mods.py remove 420385
```

For archives with multiple button styles, the installer prints the choices. Run it again with `--variant "exact relative path"` or choose the variant in the manager. Use `--archive` to reuse a previously downloaded GameBanana file. The IS visual packs use the North American release's texture mappings. The EP texture packs target the Japanese PSP release, including the English translation.

### Innocent Sin Climax Theatre

1. Install **Climax Theatre DLC enabler** in the manager or run the command below. Obtain the original Japanese `NPJH50329` DLC folder with `PARAM.PBP` and `quest01.EDAT` through `quest08.EDAT` from your own copy of the quests.
2. With a clean North American or European ISO, run the setup command. This runs the original author's Windows patcher against your local files, stages the patched ISO, and installs the translated quests in the appropriate `ms0/PSP/GAME` directory. [Author's instructions and credits](https://github.com/sayucchin/Persona-2-IS-DLC-enabler#readme)
3. Regenerate and rebuild the game for the patched executable. In the Recompiler, select the prepared `profiles/p2is/game/disc.iso` and enable **Force Re-gen C++**. Enter Climax Theatre and choose **Imported Films** during gameplay.

```powershell
python profiles/p2_common/tools/p2_mods.py install 458681
.\profiles\p2is\scripts\prepare_game.ps1 -IsoPath "D:\IS-clean.iso" -ClimaxTheatre -TheatreQuests "D:\NPJH50329"
```

You can use `-ClimaxTheatre` alone to prepare the patched ISO without importing the original quests. To revert, prepare and rebuild from the original ISO. Removing the optional download only removes the patch archive. The setup preserves original ISOs and already occupied DLC directories. The undub and Climax Theatre are separate setup options.

## Display checks

The F1 video menu offers Direct3D 12 on builds that find `glslangValidator`, `spirv-cross`, and Microsoft's `dxc`. Add the tools to PATH or configure CMake with `-DP2_DXC=<path-to-dxc.exe>` and `-DP2_SPIRV_CROSS=<path-to-spirv-cross.exe>`. The build embeds DXIL, so the shader tools are build-time dependencies. SDL selects its native Direct3D 12 driver. Direct3D 12 and Vulkan use the same scene, post-processing, and motion interpolation code.

The host latches guest frames and presents them on a separate 30, 60 or 120 Hz schedule while normal-speed pacing is active. Late display slots are dropped. Frame generation uses adjacent guest frames when available. Unlocked modes present each guest frame as it arrives.

`p2_display_schedule_tests` exercises the scheduler with a synthetic clock. For a local smoke test on either title, `P2_AUTO_INPUT` accepts one-shot host actions `f1`, `settings-up`, `settings-down`, `settings-left`, `settings-right`, `settings-tab`, and `settings-close` alongside PSP button ranges. `P2_SCRIPT_ONLY_INPUT=1` keeps the test from accepting physical input. `P2_LOG_DISPLAY=1` logs the active renderer, guest frame count, attempted and successful presents, and sample duration. Use `P2_MAX_FRAMES` to bound the run, `P2_NO_CONFIG_SAVE=1` to suppress settings writes, and `P2_DUMP_FRAME_AT` with `P2_DUMP_FRAME` to capture a single frame outside the timed interval.

Use `P2_LOG_FRAME_TIMING=1` to diagnose stutter. Each `[guest-frame]` line records a new game frame, the virtual vblank count and the elapsed microseconds since the preceding game frame. The first interval is zero. Each `[frame-timing]` summary separates guest execution, pacing, rendering and presentation. To measure game FPS, divide the change in the cumulative guest frame counter by elapsed seconds. Display FPS can include repeated or interpolated frames. Compare the same scene and graphics settings after loading has finished.

Windows MinGW quick builds of Innocent Sin (`PSPRECOMP_GENERATED_OPT_LEVEL=0`) optimize the generated code most active during the opening story scene and school exploration. This increases build time. Set `-DP2IS_WINDOWS_HOT_CODE_OPT=OFF` for an unoptimized diagnostic build.

On an incremental MinGW build with the runtime DLLs already staged, `-DP2_COPY_WINDOWS_RUNTIME_DEPS=OFF` skips the transitive DLL rescan. The default still stages dependencies for a fresh build.
