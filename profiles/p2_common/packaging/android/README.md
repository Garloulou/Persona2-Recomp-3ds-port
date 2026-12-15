# Persona 2 Android developer builds

The Android target uses SDLActivity and an ARM64 native library. It uses the
existing Persona 2 PSP runtime and the same generated AOT code as the desktop
profiles. Build each title separately so its writable files and settings use
their own app sandbox.

## Windows build host

Use the Android NDK, Android 35 SDK platform and build tools, CMake, Ninja,
Python, and a JDK on PATH. Use SDL3's matching Android library and Java
sources. See [SDL releases](https://github.com/libsdl-org/SDL/releases) and the
`INSTALL.md` in its Android distribution for unpacking the AAR into a CMake
prefix. A host `glslangValidator` enables the Vulkan shader build.

Select `p2is` or `p2ep`. Use the host recompiler to generate that profile's
C++ from the ELF prepared from your own dump. Pass an empty directory for a
build-only check with the stub.

```powershell
$profile = "p2is"
$build = "out/android-$profile"
$generated = "<absolute path to this title's generated C++>"
cmake -S . -B $build -G Ninja "-DCMAKE_TOOLCHAIN_FILE=$ndk/build/cmake/android.toolchain.cmake" `
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static `
    -DCMAKE_BUILD_TYPE=Release -DPSPRECOMP_GENERATED_OPT_LEVEL=2 `
    "-DPSPRECOMP_PROFILE=$profile" -DP2_ANDROID_APP=ON `
    "-D$($profile.ToUpperInvariant())_GENERATED_DIR=$generated" `
    "-DSDL3_DIR=$sdlPrefix/lib/cmake/SDL3" -DPSPRECOMP_BUILD_TESTS=OFF
cmake --build $build --target Yakumo -j2
```

If you reuse a build directory, keep the generated-code optimization flag.
CMake Release mode alone leaves an earlier cached `PSPRECOMP_GENERATED_OPT_LEVEL=0`
in effect. Innocent Sin optimizes its known hot units at that level on
Android while leaving the rest unoptimized for quicker iteration. Use
level 2 to optimize every unit, or set `P2IS_ANDROID_HOT_CODE_OPT=OFF`
for a completely unoptimized diagnostic build.

Set `$ndk` to the NDK directory, `$sdlPrefix` to the unpacked SDL3 Android
prefix, and `$sdlSource` to the matching SDL source checkout. Package a
developer-signed APK with the installed SDK in `$sdk`.

```powershell
python profiles/p2_common/packaging/android/package_debug.py $profile `
    --native "$build/bin/libmain.so" --sdl-source "$sdlSource" `
    --sdl-library "$sdlPrefix/lib/arm64-v8a/libSDL3.so" `
    --android-jar "$sdk/platforms/android-35/android.jar" `
    --build-tools "$sdk/build-tools/35.0.1" --output "$build/$profile-dev.apk"
```

The package contains code and licenses. For a device run with generated game
code, prepare your own ISO and ELF on the desktop, then put them in the
debug APK's internal `files/game` directory using `adb shell run-as`.
This same folder holds the writable `ms0` tree. Keep the developer signing
key local if you want subsequent debug APKs to update that installation.

## Audio and cinematics

Run the media build from MSYS2 Bash on Windows using an LF source archive
of [FFmpeg 7.1.5](https://github.com/FFmpeg/FFmpeg/tree/n7.1.5).

```bash
bash profiles/p2_common/packaging/android/build_media.sh \
    "$ffmpegSource" "$ndkLlvmBin" out/android-media/build out/android-media/sdk
```

Set `$ndkLlvmBin` to the NDK's host-specific LLVM `bin` directory. Add
`-DP2_ANDROID_FFMPEG_ROOT=<absolute SDK prefix>` when configuring CMake.
When packaging, pass `--ffmpeg-prefix` with that same prefix and
`--ffmpeg-source` with the FFmpeg source directory so the APK includes the
decoders and license notice.

## Playing on Android

The white on-screen controls dim after three seconds without a tap and
brighten when touched. Settings > Touch lets you choose a button size,
move the D-pad to the right, or hide the overlay when using a gamepad.
Touch vibration follows Android's system haptic setting. Keep screen awake
prevents the display from timing out while the game is in the foreground.

Settings > Video > Aspect ratio applies immediately. Choose Original PSP,
Integer scale, Stretch to fill, or Crop to fill. Vulkan and Software take
effect when you relaunch the app. The game falls back to Software if Vulkan
cannot initialize.

Settings > Filters changes the color preset and texture filtering live.
Choose Off to disable the color preset. Color presets and temporal
filtering are available in Vulkan. The renderer and frame counter appear
at the bottom of Settings, clear of the game HUD.

Pair a gamepad in Android Bluetooth settings or connect it over USB. The
Controller tab displays the detected device. Tap either side of the PSP
button row to select an action, then choose Change binding and press the
desired button or move the desired stick. Restore the default mappings with
Reset bindings. You can navigate Settings using the controller shoulders,
D-pad, confirm and back buttons.

## Reuse PC mods and scenario content

Copy your PC installation's `game/mods` directories into Android
`files/game/mods` using the debug app's `adb shell run-as` access. Enable
**HD textures** in **Settings > Video**, select Vulkan, and restart the app
after changing the pack files. The HD opening for Eternal Punishment is
picked up automatically from `mods/420385/F0141.pmf`.

Climax Theatre uses the same prepared Innocent Sin disc, ELF, and guest
source as the PC port. Build Android from the generated code for that
patched ELF. Copy the paired disc and ELF into `files/game` and the imported
quest directory into `files/game/ms0/PSP/GAME`. Keep existing
`ms0/PSP/SAVEDATA` directories when copying the content.

Tatsuya's Scenario is part of the PSP edition of Eternal Punishment.
Use your Japanese PSP dump or the English-patched PSP dump and its
matching generated guest code. Clear GOLD and enter the Velvet Room to
start the first episode. Choose Nanjo's route to unlock episodes 2 and 3.
