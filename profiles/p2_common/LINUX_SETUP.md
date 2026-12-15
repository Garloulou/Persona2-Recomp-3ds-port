# Building Persona 2 on Linux

The native command-line builder supports the base PSP editions of Innocent Sin
and Eternal Punishment. It identifies the edition, decrypts your executable
locally, recompiles it, and checks startup. You can also import PSP saves.

Install Python 3.10+, a C++20 toolchain, CMake, Ninja, SDL3 development files,
the FFmpeg libavcodec and libavutil development files, and glslangValidator.
For Vulkan gameplay, install the Vulkan driver for your graphics device.
Install native [PSPDecrypt](https://github.com/John-K/pspdecrypt) for encrypted
PSP executables. Put it on PATH or pass --pspdecrypt with its executable path.
If SDL3 is installed under a custom prefix, set CMAKE_PREFIX_PATH.

From the source checkout, run the following for each game ISO you own.

```sh
python3 profiles/p2_common/tools/build_linux.py "/path/to/Persona 2.iso"
```

Pass --saves "/path/to/PSP/SAVEDATA" to import a save. The builder prints a
launch command. Run it from the printed directory so the game finds its disc,
configuration and saves. The first compile can take a while. Rerunning the same
command reuses the local workspace under ~/.local/share/Persona2Recompiler
and skips occupied save slots. Use --work to choose a different location.

Vulkan is the initial renderer. The in-game F1 settings also provide a
software renderer. This builder covers the base games and PSP save import.
