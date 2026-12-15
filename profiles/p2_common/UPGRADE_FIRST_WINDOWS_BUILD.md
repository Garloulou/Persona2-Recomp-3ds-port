# Upgrading the first Windows Innocent Sin build

Extract `Persona2-Innocent-Sin-PC-Port.zip` to its own folder. Open the new
recompiler, select the first build's `game/disc.iso`, and choose its `game/ms0`
folder for saves. Select your patches and click **Build game**. The recompiler
recognizes the North American disc and imports the first build's converted
saves along with ordinary PSP saves. The old installation stays available.

## Manual update with an existing current build

Use a copy of the first build. Take these files together from a current
Innocent Sin build made from your dump:

| Path in the first build | What to do |
| --- | --- |
| `p2is.exe` and the DLLs beside it | Replace the executable and all companion DLLs with the matching files from the current build. Copy any new DLLs. |
| `configs/nids.csv` | Replace with the current file. |
| `p2_config.ini` | Keep your resolution, audio and other preferences. Open in-game settings to select the renderer, frame generation and HD textures. |
| `Play Persona 2.bat` | Keep it. It starts the adjacent `p2is.exe`. |
| `game/ms0/PSP/SAVEDATA` | Keep the full tree. The first ZIP contains the `ULUS105840000` and `ULUS10584SYSI` slots. Preserve both `P2PTUMI.SAV` and `.p2_meta.txt` for each slot. |
| `game/EBOOT.ELF`, `game/disc.iso` | Keep these with a current build generated from the same untouched disc. For undub, Climax Theatre, or both, copy **both** files from the corresponding patched build along with its matching `p2is.exe`. |
| `game/mods/` | Add the installed packs you want. `308752` is HD UI, `451629` is portraits, `376821` is button prompts, and `458681` is the Climax Theatre enabler. |
| `game/ms0/PSP/GAME/ULUS10584` | Copy this folder from the current Climax Theatre build when you supplied its original PSP quest files. Keep your save folders. |

The first ZIP contains Innocent Sin. Build Eternal Punishment separately from
its ISO and import its save folder into that build. Both games use independent
settings and save folders.
