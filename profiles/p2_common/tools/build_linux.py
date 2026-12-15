#!/usr/bin/env python3
"""Build the base Persona 2 PSP games natively on Linux from local ISO dumps."""

import argparse
import hashlib
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile

import prepare_p2_iso as prep
from setup_build import SOURCE, edition, import_player_saves, progress, run


def build(args):
    import fcntl

    dump = args.dump.resolve(strict=True)
    disc = prep.iso_disc_id(dump)
    profile, _ = edition(disc, set())
    digest = prep.sha256_file(dump)
    install = args.work.resolve() / f"{profile}-{digest[:16]}"
    install.mkdir(parents=True, exist_ok=True)
    with (install / ".build.lock").open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as exc:
            raise ValueError("This game is already being built in the selected workspace.") from exc
        return build_install(args, dump, profile, install)


def build_install(args, dump, profile, install):
    build_dir = install / "build"
    bin_dir = build_dir / "bin"
    game = bin_dir / "game"
    bin_dir.mkdir(parents=True, exist_ok=True)
    elf = game / "EBOOT.ELF"
    if not elf.is_file() or not (game / "disc.iso").is_file():
        if game.exists():
            raise ValueError(f"Existing game directory is incomplete: {game}")
        with tempfile.TemporaryDirectory(prefix=".prepare-", dir=bin_dir) as temporary:
            staged = Path(temporary) / "game"
            arguments = ["--profile", profile, "--iso", str(dump), "--game-dir", str(staged)]
            if args.pspdecrypt:
                arguments += ["--pspdecrypt", str(args.pspdecrypt.resolve(strict=True))]
            if prep.main(arguments):
                raise ValueError("PSP disc preparation failed.")
            staged.rename(game)
    if args.saves:
        import_player_saves(args.saves.resolve(strict=True), game / "ms0/PSP/SAVEDATA", profile, None)

    common = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
              "-DPSPRECOMP_BUILD_RECOMPILER_GUI=OFF", "-DPSPRECOMP_BUILD_TESTS=OFF",
              "-DPSPRECOMP_BUILD_PROFILE_TESTS=OFF"]
    compiler = install / "compiler"
    progress(49, "Building the native recompiler")
    run(["cmake", "-S", SOURCE, "-B", compiler, *common])
    run(["cmake", "--build", compiler, "--target", "psp_recomp", "-j", args.jobs])
    recompiler = compiler / "psp_recomp"
    token = hashlib.sha256((prep.sha256_file(elf) + prep.sha256_file(recompiler)).encode()).hexdigest()
    generated = install / f"generated-{token[:16]}"
    if not generated.is_dir():
        progress(56, "Translating PSP machine code")
        with tempfile.TemporaryDirectory(prefix=".generate-", dir=install) as temporary:
            stage = Path(temporary) / "generated"
            stage.mkdir()
            run([recompiler, elf, "--auto", stage])
            if not (stage / "generated_registry.cpp").is_file():
                raise ValueError("PSP recompilation did not produce a registry.")
            stage.rename(generated)

    progress(66, "Building the Linux game")
    run(["cmake", "-S", SOURCE, "-B", build_dir, *common, f"-DPSPRECOMP_PROFILE={profile}",
         f"-D{profile.upper()}_GENERATED_DIR={generated}", "-DPSPRECOMP_GENERATED_OPT_LEVEL=0",
         "-DPSPRECOMP_AOT_PRODUCTION_FASTPATHS=ON", "-DP2_REQUIRE_DESKTOP_MEDIA=ON"])
    run(["cmake", "--build", build_dir, "--target", "Yakumo", "-j", args.jobs])
    exe = bin_dir / profile
    configs = bin_dir / "configs"
    configs.mkdir(exist_ok=True)
    shutil.copy2(SOURCE / "configs/nids.csv", configs / "nids.csv")
    settings = bin_dir / "p2_config.ini"
    if not settings.exists():
        settings.write_text("gpu_backend=2\n", encoding="ascii")
    run([exe, "--smoke"], cwd=bin_dir, timeout=60)
    return exe


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dump", type=Path, help="Path to your PSP ISO")
    parser.add_argument("--work", type=Path, default=Path.home() / ".local/share/Persona2Recompiler")
    parser.add_argument("--saves", type=Path, help="Optional PSP save directory or memory-stick backup")
    parser.add_argument("--pspdecrypt", type=Path, help="Native PSPDecrypt executable, if outside PATH")
    parser.add_argument("--jobs", type=int, default=2)
    args = parser.parse_args()
    if not sys.platform.startswith("linux"):
        parser.error("This installer must run on Linux.")
    if args.jobs < 1:
        parser.error("--jobs must be at least 1.")
    for command in ("cmake", "ninja", "glslangValidator"):
        if not shutil.which(command):
            parser.error(f"{command} is required on PATH.")
    try:
        exe = build(args)
        print(f"Ready: {exe}", flush=True)
        print(f"Launch: cd {shlex.quote(str(exe.parent))} && ./{exe.name}", flush=True)
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        print(f"Setup failed: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
