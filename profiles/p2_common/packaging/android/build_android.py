"""Android APK build and deployment orchestrator for Persona 2 PSP Recomp."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tarfile
import tempfile
import uuid
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import setup_build as setup  # noqa: E402

HERE = Path(__file__).resolve().parent
MANIFEST = json.loads((HERE / "android_sources.json").read_text(encoding="utf-8"))
PREFERRED_NDK = "28.2.13676358"
PREFERRED_BUILD_TOOLS = "35.0.1"
PREFERRED_PLATFORM = "android-35"


def require(path: Path, label: str) -> Path:
    if not path.exists():
        raise ValueError(f"Missing {label}: {path}")
    return path.resolve()


def command(name: str, path: str | None = None) -> Path:
    found = shutil.which(name, path=path)
    if not found:
        raise ValueError(f"Install {name} or add it to PATH.")
    return Path(found).resolve()


def _pick_version_dir(parent: Path, preferred: str, marker: str, label: str) -> Path:
    direct = parent / preferred
    if (direct / marker).exists():
        return direct.resolve()
    if parent.is_dir():
        candidates = sorted(
            (child for child in parent.iterdir() if child.is_dir() and (child / marker).exists()),
            key=lambda p: p.name,
            reverse=True,
        )
        if candidates:
            return candidates[0].resolve()
    raise ValueError(f"Missing {label} ({preferred}) under {parent}")


def discover_android_sdk(explicit: Path | None, work: Path) -> Path:
    candidates: list[Path] = []
    if explicit:
        candidates.append(explicit)
    for var in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        val = os.environ.get(var, "").strip()
        if val:
            candidates.append(Path(val))
    candidates.extend([
        work / "Toolchain/android-sdk",
        Path.home() / "scoop/apps/android-clt/current",
        Path(os.environ.get("LOCALAPPDATA", "")) / "Android/Sdk",
    ])
    for candidate in candidates:
        if candidate and candidate.is_dir() and (candidate / "ndk").is_dir():
            return candidate.resolve()
    raise ValueError(
        "Android SDK with NDK not found. Run android_bootstrap.ps1 or pass --sdk <Android SDK path>."
    )


def discover_java_home(explicit: Path | None, work: Path) -> Path | None:
    if explicit:
        javac = explicit / "bin/javac.exe"
        if not javac.is_file():
            raise ValueError(f"Missing javac.exe under --java-home: {explicit}")
        return explicit.resolve()
    env_java = os.environ.get("JAVA_HOME", "").strip()
    if env_java and (Path(env_java) / "bin/javac.exe").is_file():
        return Path(env_java).resolve()
    found = shutil.which("javac.exe")
    if found:
        return Path(found).resolve().parents[1]
    search_roots = [
        work / "Toolchain/jdk",
        Path.home() / "scoop/apps/openjdk/current",
        Path("C:/Program Files/Microsoft"),
        Path("C:/Program Files/Eclipse Adoptium"),
        Path("C:/Program Files/Java"),
    ]
    for root in search_roots:
        if (root / "bin/javac.exe").is_file():
            return root.resolve()
        if root.is_dir():
            for child in sorted(root.iterdir(), key=lambda p: p.name, reverse=True):
                if (child / "bin/javac.exe").is_file():
                    return child.resolve()
    return None


def find_msys_usr_bin(explicit: Path | None, ucrt: Path, work: Path) -> Path | None:
    candidates = []
    if explicit:
        candidates.append(explicit)
    candidates.extend([
        work / "Toolchain/msys-posix/usr/bin",
        ucrt.parent / "usr/bin",
        Path("C:/msys64/usr/bin"),
    ])
    for candidate in candidates:
        if candidate and (candidate / "bash.exe").is_file() and (candidate / "make.exe").is_file():
            return candidate.resolve()
    return None


def _verified_asset(cache: Path, entry: dict, filename: str) -> Path:
    target = cache / filename
    expected = entry["sha256"].lower()
    if target.is_file() and setup.prep.sha256_file(target) == expected:
        return target
    cache.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=cache) as tmp:
        temporary = Path(tmp) / filename
        with setup.response(entry["url"]) as resp, temporary.open("wb") as handle:
            shutil.copyfileobj(resp, handle)
        if setup.prep.sha256_file(temporary) != expected:
            raise ValueError(f"Downloaded asset failed SHA-256 verification: {filename}")
        temporary.replace(target)
    return target


def prepare_sdl(cache: Path) -> tuple[Path, Path]:
    tag = MANIFEST["sdl_src"]["tag"]
    sdl = cache / f"SDL3-{tag}"
    prefix = cache / "sdl-prefix"
    sdl_config = prefix / "lib/cmake/SDL3/SDL3Config.cmake"
    java = sdl / "android-project/app/src/main/java/org/libsdl/app/SDLActivity.java"
    if not java.is_file():
        src_tar = _verified_asset(cache, MANIFEST["sdl_src"], f"SDL3-{tag}.tar.gz")
        with tarfile.open(src_tar, "r:gz") as tf:
            tf.extractall(cache)
    if not sdl_config.is_file():
        aar = _verified_asset(cache, MANIFEST["sdl_aar"], f"SDL3-{tag}.aar")
        setup.run([sys.executable, aar, "-o", prefix])
    return require(sdl, "SDL3 source"), require(prefix, "SDL3 Android prebuilt prefix")


def prepare_ffmpeg(
    cache: Path,
    explicit_sdk: Path | None,
    msys_usr: Path | None,
    ndk: Path,
    jobs: int,
    env: dict[str, str],
) -> tuple[Path | None, Path]:
    ffmpeg_tag = MANIFEST["ffmpeg"]["tag"]
    ffmpeg_src = cache / "ffmpeg-src"
    if not (ffmpeg_src / "configure").is_file():
        tar_gz = _verified_asset(cache, MANIFEST["ffmpeg"], f"ffmpeg-{ffmpeg_tag}.tar.gz")
        with tempfile.TemporaryDirectory(dir=cache) as tmp:
            with tarfile.open(tar_gz, "r:gz") as tf:
                tf.extractall(tmp)
            extracted = Path(tmp) / f"FFmpeg-{ffmpeg_tag}"
            if not (extracted / "configure").is_file():
                raise ValueError("Extracted FFmpeg tarball is missing configure script.")
            if ffmpeg_src.exists():
                shutil.rmtree(ffmpeg_src)
            extracted.replace(ffmpeg_src)

    if explicit_sdk:
        sdk = require(explicit_sdk, "Android FFmpeg SDK")
        for rel in ("include/libavcodec/avcodec.h", "lib/libavcodec.so", "lib/libavutil.so"):
            require(sdk / rel, f"Android FFmpeg file ({rel})")
        return ffmpeg_src, sdk

    media = cache / "media"
    if not all((media / "lib" / name).is_file() for name in ("libavcodec.so", "libavutil.so")):
        if not msys_usr:
            raise ValueError(
                "MSYS2 bash.exe + make.exe are required to build Android FFmpeg decoders "
                "(pass --msys-usr or --ffmpeg-sdk, or run android_bootstrap.ps1)."
            )
        bash = msys_usr / "bash.exe"
        media_env = dict(env)
        media_env["P2_MEDIA_JOBS"] = str(jobs)
        cmd = " ".join(
            '"$(cygpath -u ' + shlex.quote(path.as_posix()) + ')"'
            for path in (
                HERE / "build_media.sh",
                ffmpeg_src,
                ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin",
                cache / "media-build",
                media,
            )
        )
        setup.run(
            [bash, "-c", f'export PATH="{msys_usr.as_posix()}:/usr/bin:/bin"; bash {cmd}'],
            env=media_env,
        )
    for rel in ("include/libavcodec/avcodec.h", "lib/libavcodec.so", "lib/libavutil.so"):
        require(media / rel, f"built Android FFmpeg file ({rel})")
    return ffmpeg_src, media


def adb_command(sdk: Path) -> Path:
    return require(sdk / "platform-tools/adb.exe", "Android platform-tools adb.exe")


def deploy(adb: Path, serial: str | None, profile: str, apk: Path, game: Path) -> None:
    device = [str(adb), "-s", serial] if serial else [str(adb), "-d"]
    app = f"io.github.saumayd.persona2.{profile}"
    token = uuid.uuid4().hex[:12]
    staging = f"files/p2-import-{token}"
    backup = f"files/p2-backup-{token}"
    remote_zip = f"/data/local/tmp/p2-import-{token}.zip"
    setup.progress(96, "Installing the APK and copying game files over USB")
    with tempfile.TemporaryDirectory(dir=apk.parent) as tmp:
        bundle = Path(tmp) / "game.zip"
        with zipfile.ZipFile(bundle, "w", allowZip64=True) as archive:
            for name in ("disc.iso", "EBOOT.ELF"):
                archive.write(game / name, name)
            meta = setup.SOURCE / "configs/nids.csv"
            archive.write(meta, "configs/nids.csv")
            for folder in ("ms0", "mods", "cheats"):
                folder_path = game / folder
                if not folder_path.is_dir():
                    continue
                for file in folder_path.rglob("*"):
                    if file.is_file() and file.suffix.lower() != ".zip":
                        archive.write(file, file.relative_to(game).as_posix())
        setup.run([*device, "shell", "am", "force-stop", app])
        setup.run([*device, "install", "-r", apk])
        setup.run([*device, "shell", "am", "force-stop", app])
        setup.run([*device, "push", bundle, remote_zip])
        try:
            # Preserve on-device saves and retain the previous game tree as a backup until swap succeeds.
            script = (
                f"set -e; mkdir -p {staging} files/configs; "
                f"unzip -q {remote_zip} -d {staging}; "
                f"cp {staging}/configs/nids.csv files/configs/nids.csv; "
                f"if [ -d files/game/ms0/PSP/SAVEDATA ]; then "
                f"mkdir -p {staging}/ms0/PSP/SAVEDATA; "
                f"cp -a files/game/ms0/PSP/SAVEDATA/. {staging}/ms0/PSP/SAVEDATA/; fi; "
                f"if [ -d files/game/cheats ] && [ ! -d {staging}/cheats ]; then "
                f"mkdir -p {staging}/cheats; "
                f"cp -a files/game/cheats/. {staging}/cheats/; fi; "
                f"if [ -d files/game ]; then rm -rf {backup}; mv files/game {backup}; fi; "
                f"if ! mv {staging} files/game; then "
                f"if [ -d {backup} ]; then mv {backup} files/game; fi; exit 1; fi"
            )
            setup.run([*device, "shell", f"chmod 644 {remote_zip}"])
            setup.run([*device, "shell", f"run-as {app} sh -c {shlex.quote(script)}"])
        finally:
            subprocess.run([*device, "shell", f"rm -f {remote_zip}"], check=False)


def _write_transfer_readme(path: Path, apk: Path, game: Path, profile: str) -> None:
    app = f"io.github.saumayd.persona2.{profile}"
    path.write_text(
        f"Persona 2 Android Build ({profile})\n"
        f"{'=' * 40}\n\n"
        f"APK: {apk}\n"
        f"Game data folder: {game}\n"
        f"Android package ID: {app}\n\n"
        f"Option 1 - USB ADB Install (recommended):\n"
        f"  Enable USB Debugging on your phone, connect via USB, and click\n"
        f"  'Install Last Build (USB)' in Persona2AndroidRecompiler.exe\n"
        f"  (or pass --install to build_android.py).\n\n"
        f"Option 2 - Offline File Transfer (MTP / File Manager):\n"
        f"  1. Copy and install '{apk.name}' on your Android phone.\n"
        f"  2. Launch the app once so Android creates its app data folder, then close it.\n"
        f"  3. Copy the entire '{game.name}' folder (containing disc.iso, EBOOT.ELF,\n"
        f"     configs/nids.csv, ms0/, mods/, cheats/) into your phone at:\n"
        f"       Android/data/{app}/files/game/\n",
        encoding="utf-8",
    )


def _validate_args_decrypt(args) -> None:
    if args.python_decrypt_script:
        args.python_decrypt_script = args.python_decrypt_script.resolve(strict=True)
        if not args.python_decrypt_script.is_file() or args.python_decrypt_script.suffix.lower() != ".py":
            raise ValueError("Select a local Python script (.py).")
        if not args.python_decrypt_interpreter:
            raise ValueError("Select a Python interpreter for the local decryptor.")
        args.python_decrypt_interpreter = setup.validate_executable(
            args.python_decrypt_interpreter,
            {"python", "python.exe", "python3", "python3.exe"},
            "Decryptor Python interpreter",
        )
        args.pspdecrypt = None
    else:
        args.pspdecrypt = setup.validate_executable(args.pspdecrypt, {"pspdecrypt", "pspdecrypt.exe"}, "--pspdecrypt")
        args.python_decrypt_script = None
        args.python_decrypt_interpreter = None


def build(args) -> Path:
    args.dump = require(args.dump, "PSP dump")
    args.saves = require(args.saves, "memory-stick or save directory") if args.saves else None
    args.work = args.work.resolve()
    args.work.mkdir(parents=True, exist_ok=True)
    args.ucrt = args.ucrt.resolve()
    sdk = discover_android_sdk(args.sdk, args.work)
    ndk = _pick_version_dir(sdk / "ndk", PREFERRED_NDK, "build/cmake/android.toolchain.cmake", "Android NDK")
    tools = _pick_version_dir(sdk / "build-tools", PREFERRED_BUILD_TOOLS, "apksigner.bat", "Android SDK build-tools")
    android_jar = _pick_version_dir(sdk / "platforms", PREFERRED_PLATFORM, "android.jar", "Android SDK platform") / "android.jar"

    env = dict(os.environ)
    java_home = discover_java_home(args.java_home, args.work)
    if java_home:
        env["JAVA_HOME"] = str(java_home)
        env["PATH"] = str(java_home / "bin") + os.pathsep + env["PATH"]
    command("javac.exe", env["PATH"])
    env["PATH"] = str(args.ucrt / "bin") + os.pathsep + env["PATH"]
    args.cmake = setup.validate_executable(args.cmake, {"cmake", "cmake.exe"}, "--cmake") if args.cmake else command("cmake.exe", env["PATH"])
    args.ninja = setup.validate_executable(args.ninja, {"ninja", "ninja.exe"}, "--ninja") if args.ninja else command("ninja.exe", env["PATH"])
    glslang = command("glslangValidator.exe", env["PATH"])
    setup.validate_executable(args.ucrt / "bin/g++.exe", {"g++.exe"}, "UCRT C++ compiler")
    _validate_args_decrypt(args)
    args.xdelta = setup.validate_executable(args.xdelta, {"xdelta3", "xdelta3.exe"}, "--xdelta") if args.xdelta else None

    patch_set = set(args.patch)
    if args.patches:
        patch_set |= set(filter(None, args.patches.split(",")))

    setup.progress(18, "Checking the selected disc")
    profile, patches = setup.edition(setup.prep.iso_disc_id(args.dump), patch_set)
    quests = setup.find_quests(args.dump, args.saves) if "theatre" in patches else None
    digest = setup.prep.sha256_file(args.dump)
    identity_parts = [digest, *sorted(patches)]
    if quests:
        identity_parts += [setup.prep.sha256_file(quests / name) for name in setup.QUEST_FILES]
    if args.python_decrypt_script:
        identity_parts += ["python", setup.prep.sha256_file(args.python_decrypt_script)]
    work_id = hashlib.sha256("|".join(identity_parts).encode()).hexdigest()[:16]
    install = args.work / "AndroidGames" / f"{profile}-{work_id}"
    game = install / "game"
    install.mkdir(parents=True, exist_ok=True)
    setup.prepare_game(args, profile, patches, game, digest, quests)
    if args.saves:
        setup.import_player_saves(args.saves, game / "ms0/PSP/SAVEDATA", profile, quests)
    setup.install_visuals(args, patches, game)
    (game / "configs").mkdir(exist_ok=True)
    shutil.copy2(setup.SOURCE / "configs/nids.csv", game / "configs/nids.csv")
    (game / "cheats").mkdir(exist_ok=True)

    setup.progress(38, "Preparing SDL3 and Android media decoders")
    deps_cache = args.work / "AndroidToolchain"
    deps_cache.mkdir(parents=True, exist_ok=True)
    sdl, prefix = prepare_sdl(deps_cache)
    msys_usr = find_msys_usr_bin(args.msys_usr, args.ucrt, args.work)
    ffmpeg_src, media = prepare_ffmpeg(deps_cache, args.ffmpeg_sdk, msys_usr, ndk, args.jobs, env)
    generated = setup.generate_game(args, install, game)

    setup.progress(66, "Compiling the ARM64 Android library. First builds take several minutes.")
    build_dir = install / "build"
    setup.run(
        [
            args.cmake, "-S", setup.SOURCE, "-B", build_dir, "-G", "Ninja",
            f"-DCMAKE_MAKE_PROGRAM={args.ninja.as_posix()}",
            f"-DCMAKE_TOOLCHAIN_FILE={(ndk / 'build/cmake/android.toolchain.cmake').as_posix()}",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DANDROID_PLATFORM=android-29",
            "-DANDROID_ABI=arm64-v8a",
            "-DANDROID_STL=c++_static",
            "-DP2_ANDROID_APP=ON",
            f"-DPSPRECOMP_PROFILE={profile}",
            f"-D{profile.upper()}_GENERATED_DIR={generated.as_posix()}",
            f"-DSDL3_DIR={(prefix / 'lib/cmake/SDL3').as_posix()}",
            f"-DP2_GLSLANG_VALIDATOR={glslang.as_posix()}",
            f"-DP2_ANDROID_FFMPEG_ROOT={media.as_posix()}",
            "-DPSPRECOMP_BUILD_TESTS=OFF",
            "-DPSPRECOMP_BUILD_PROFILE_TESTS=OFF",
            "-DPSPRECOMP_BUILD_RECOMPILER_GUI=OFF",
            f"-DPSPRECOMP_GENERATED_OPT_LEVEL={args.optimization}",
            f"-DPSPRECOMP_GENERATED_JOBS={args.jobs}",
        ],
        env=env,
    )
    setup.run([args.cmake, "--build", build_dir, "--target", "Yakumo", "-j", str(args.jobs)], env=env)

    setup.progress(90, "Packaging and signing the Android APK")
    # Put signed APKs in one shared folder so upgrades reuse persona2-dev.keystore cleanly.
    default_out = args.work / "AndroidBuilds" / f"{profile}-{work_id}-android.apk"
    apk = args.output.resolve() if args.output else default_out
    pkg_cmd = [
        sys.executable,
        HERE / "package_debug.py",
        profile,
        "--native",
        build_dir / "bin/libmain.so",
        "--sdl-source",
        sdl,
        "--sdl-library",
        prefix / "lib/arm64-v8a/libSDL3.so",
        "--android-jar",
        android_jar,
        "--build-tools",
        tools,
        "--ffmpeg-prefix",
        media,
        "--output",
        apk,
    ]
    if ffmpeg_src:
        pkg_cmd.extend(["--ffmpeg-source", ffmpeg_src])
    setup.run(pkg_cmd, env=env)

    _write_transfer_readme(apk.with_name(f"{apk.stem}-INSTALL.txt"), apk, game, profile)
    record = args.work / "LastAndroidBuild.json"
    record_data = {
        "profile": profile,
        "apk": str(apk),
        "game_dir": str(game),
        "sdk": str(sdk),
        "package": f"io.github.saumayd.persona2.{profile}",
    }
    pending = record.with_suffix(".tmp")
    pending.write_text(json.dumps(record_data, indent=2), encoding="utf-8")
    os.replace(pending, record)

    if args.install:
        deploy(adb_command(sdk), args.serial, profile, apk, game)

    setup.progress(100, "Android APK ready")
    print(f"APK: {apk}\nGame files: {game}", flush=True)
    return apk


def deploy_last(args) -> int:
    work = args.work.resolve()
    record_path = work / "LastAndroidBuild.json"
    if not record_path.is_file():
        raise ValueError("No previous Android build found. Build an APK first.")
    record = json.loads(record_path.read_text(encoding="utf-8"))
    apk = require(Path(record["apk"]), "built APK")
    game = require(Path(record["game_dir"]), "prepared Android game folder")
    sdk = discover_android_sdk(args.sdk or Path(record["sdk"]), work)
    deploy(adb_command(sdk), args.serial, record["profile"], apk, game)
    setup.progress(100, "Installed APK and game files to device")
    print(f"Installed {apk.name} to {record['package']}", flush=True)
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dump", type=Path)
    parser.add_argument("--work", required=True, type=Path)
    parser.add_argument("--deploy-only", action="store_true", help="Deploy LastAndroidBuild.json via ADB")
    decrypt = parser.add_mutually_exclusive_group()
    decrypt.add_argument("--pspdecrypt", type=Path)
    decrypt.add_argument("--python-decrypt-script", type=Path)
    parser.add_argument("--python-decrypt-interpreter", type=Path)
    for name in ("saves", "sdk", "java-home", "ffmpeg-sdk", "msys-usr", "cmake", "ninja", "xdelta", "output"):
        parser.add_argument("--" + name, type=Path)
    parser.add_argument("--ucrt", type=Path, default=Path("C:/msys64/ucrt64"))
    parser.add_argument("--patch", choices=sorted(set.union(*setup.PATCHES.values())), action="append", default=[])
    parser.add_argument("--patches", default="", help="Comma-separated list of patches")
    parser.add_argument("--optimization", choices=("0", "2"), default="2")
    parser.add_argument("--jobs", type=int, choices=range(1, 9), default=min(8, max(2, (os.cpu_count() or 4))))
    parser.add_argument("--install", action="store_true")
    parser.add_argument("--serial", help="ADB serial (defaults to the single USB device)")
    args = parser.parse_args()
    try:
        if args.deploy_only:
            return deploy_last(args)
        if not args.dump:
            raise ValueError("Select a PSP ISO with --dump.")
        if not args.pspdecrypt and not args.python_decrypt_script:
            raise ValueError("Pass --pspdecrypt or --python-decrypt-script.")
        build(args)
        return 0
    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError, zipfile.BadZipFile) as exc:
        print(f"Android build failed: {exc}", file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
