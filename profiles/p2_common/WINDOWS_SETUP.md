# Persona 2 PSP Recompiler for Windows

1. Extract the whole release ZIP and open **Persona2Recompiler.exe**.
2. Select your **PSP game dump** in ISO format. The launcher identifies the
   game and region, then shows compatible patches. Select a PSP save folder
   or memory-stick backup if you want to import saves.
3. Select **Build game**. On the first run, setup downloads the compiler and
   libraries, then builds the game locally. Leave the window open until it
   finishes. Select **Play last build** to launch it or **Open build folder**
   to find the game files.

Use 64-bit Windows 10 or 11 with internet access for the first build.
The initial compiler download is about 300 MB. Optional packs and game
builds use additional space. The setup cache and built games are under
`%LOCALAPPDATA%/Persona2Recompiler`. Your source ISO and saves are read
locally. Rebuilding with the same patch selection reuses the existing game
directory and preserves occupied save slots.

| Game | Disc IDs the launcher accepts | Optional patches |
| --- | --- | --- |
| Innocent Sin | ULUS-10584, ULES-01557, NPJH-50329, ULJM-05759 | North America: Japanese voices, HD interface, portraits and Xbox prompts. North America and Europe: Climax Theatre. Europe: French translation (beta). |
| Eternal Punishment | NPJH-50581, ULJM-06081 | English translation for NPJH-50581. HD textures, Xbox prompts and the HD opening for the Japanese editions and translated builds. |

The portable compiler uses SHA-256-pinned native UCRT64 packages from
[MSYS2](https://repo.msys2.org/mingw/ucrt64/). Setup downloads PSPDecrypt,
DXC, xdelta, and translation patches from their GitHub projects as needed.
Optional GameBanana packs use its download API. The Eternal Punishment HD
texture archive comes from the author’s [PPSSPP forum post](https://forums.ppsspp.org/showthread.php?tid=28838).
Downloaded patches and tools are checked before use.

For a clean European **ULES-01557** Innocent Sin ISO, select **French
translation (beta)** to apply the pinned [Grimoire du Cœur translation](https://personalegrimoireducoeur.fr/p2is/).
If you already applied the translation yourself, select the translated ISO
and leave the French checkbox clear. Build Climax Theatre separately with
a clean ISO.

Select **Climax Theatre** and point the saves picker at your original
memory-stick backup for all eight **Imported Films**. Setup looks for
`PSP/GAME/NPJH50329` containing `PARAM.PBP` and `quest01.EDAT` through
`quest08.EDAT`. It can also find an `NPJH50329` folder beside the ISO.
The enabler can be built with the ISO alone. The original quests are
required to play Imported Films.

Press **F1** in the game to choose software rendering, Direct3D 11,
Vulkan, or Direct3D 12, and to control frame generation and HD textures.
Change the prompt style to the PSP original if you want the downloaded
Xbox prompt art to take precedence over the built-in overlay.
With **Auto-Save & Quick-Resume** checked in the launcher, press **F5**
to quick-save, **F9** to load the latest save state, or configure auto-save
intervals and resume prompts under **F1 -> [2] System**.

The last run's detailed log is stored at `%LOCALAPPDATA%/Persona2Recompiler/Setup.log`.

[Upgrading from the first Innocent Sin ZIP](UPGRADE_FIRST_WINDOWS_BUILD.md).

## Optional Python decryptor

In the launcher, open **Decryptor** and select **Use a trusted local Python
script**. Choose your script and the Python executable from the environment
where its dependencies are installed. The [reference script](https://github.com/Grimoire-du-Coeur/P2-IS-FR-PSP/blob/main/p2is/outils/decrypt_eboot.py)
uses `cryptography`. Keep your script and any keys local. Setup runs the
selected script only for an encrypted executable. The default is PSPDecrypt.

The reference matched PSPDecrypt byte for byte on the tested encrypted
North American Innocent Sin (ULUS-10584) and Japanese Eternal Punishment
(ULJM-06081) dumps. An English-patched Eternal Punishment dump was also
tested and its plaintext executable was preserved.
