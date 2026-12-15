# Persona 2 PSP Android Recompiler

Extract the entire archive to a short folder path (for example `C:\Persona2Android`) and launch **`Persona2AndroidRecompiler.exe`**.

## What You Need

- Your legally dumped Persona 2 PSP `.iso` (`Innocent Sin` or `Eternal Punishment`, any supported US/JP/EU release)
- Optional: your PSP `SAVEDATA` or memory-stick folder (`ms0`)
- An Android 10+ ARM64 (`arm64-v8a`) device (Vulkan 1.1+ recommended; Software renderer also included)

First run automatically downloads and verifies the build tools (UCRT64 C++ toolchain, JDK 21, Android SDK 35 + NDK 28, SDL3 3.4.16, and FFmpeg n7.1.5 decoders) if they are not already installed on your PC. Existing Android Studio / Scoop SDKs and MSYS2 installations are reused automatically.

## Installing on Your Android Phone

### Option 1: One-Click USB Install (ADB)
1. Enable **Developer Options -> USB Debugging** on your Android device and connect it over USB.
2. Check **Install APK and game files directly via USB (ADB)** (or click **Install Last Build (USB)** after building).

### Option 2: Offline Copy (MTP / File Manager)
1. Copy the generated `*-android.apk` onto your phone and install it.
2. Open the app once and close it so Android creates its app storage directory.
3. Copy the generated `game` folder (`disc.iso`, `EBOOT.ELF`, `configs/nids.csv`, `ms0/`, `mods/`, `cheats/`) onto your phone at:
   `Android/data/io.github.saumayd.persona2.<profile>/files/game/`
   (`p2is` for Innocent Sin, `p2ep` for Eternal Punishment)

## In-Game Android Controls, Saves & Cheats

- Tap the top-center **Settings** pill (or press Controller **Guide** / **F1**) for **Video**, **Audio**, **Touch**, **Pad**, **Filter**, **Cheats** (built-in AOT cheats and PPSSPP `cheats/<DISC_ID>.ini` CWCheat files), and **Save** (**Auto-Save**, **Auto-Resume**, **Quick-Save Now**, and **Load Auto-Save**, automatically saving on exit/background when enabled).
