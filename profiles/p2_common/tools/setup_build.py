#!/usr/bin/env python3
"""Prepare and build a portable Persona 2 game from a PSP ISO."""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import urllib.parse
import urllib.request
import zipfile
from pathlib import Path

import p2_mods
import prepare_p2_iso as prep

SOURCE = Path(__file__).resolve().parents[3]
SOURCES = json.loads(Path(__file__).with_name("setup_sources.json").read_text(encoding="utf-8-sig"))
PATCHES = {
    "p2is": {"french", "undub", "theatre", "is-hd", "portraits", "is-prompts", "autosave"},
    "p2ep": {"english", "ep-hd", "ep-prompts", "ep-opening", "autosave"},
}
BASE_MODS = {
    "is-hd": ("308752", None),
    "portraits": ("451629", None),
    "is-prompts": ("376821", "Xbox/LT-RT (color)/ulus10584"),
    "ep-opening": ("420385", None),
}
QUEST_FILES = ("PARAM.PBP", *(f"quest{i:02}.EDAT" for i in range(1, 9)))


def progress(amount: int, label: str) -> None:
    print(f"##step|{amount}|{label}", flush=True)


def run(args, cwd=None, env=None, timeout=None) -> None:
    subprocess.run([str(arg) for arg in args], cwd=cwd, env=env, stdin=subprocess.DEVNULL,
                   check=True, timeout=timeout)


def validate_executable(path: Path, allowed_names: set[str], label: str) -> Path:
    candidate = path.resolve(strict=True)
    if not candidate.is_file():
        raise ValueError(f"{label} must be a file path.")
    if candidate.name.lower() not in {name.lower() for name in allowed_names}:
        allowed = ", ".join(sorted(allowed_names))
        raise ValueError(f"{label} must point to one of: {allowed}.")
    return candidate


def edition(disc: str, options: set[str]) -> tuple[str, set[str]]:
    profile = next((key for key, ids in prep.EXPECTED_DISC_IDS.items()
                    if disc in {item.replace("-", "") for item in ids}), None)
    if profile is None:
        raise ValueError(f"Unsupported PSP disc ID {disc}.")
    if options - PATCHES[profile]:
        raise ValueError("A selected patch does not belong to this game.")
    if "portraits" in options:
        options = options | {"is-hd"}
    if "french" in options:
        if disc != "ULES01557":
            raise ValueError("The French translation requires a clean European ULES-01557 dump.")
        if "theatre" in options:
            raise ValueError("Build French translation and Climax Theatre separately; both patch the disc.")
    if "undub" in options and disc != "ULUS10584":
        raise ValueError("The undub requires a North American ULUS-10584 dump.")
    if "theatre" in options and disc not in {"ULUS10584", "ULES01557"}:
        raise ValueError("Climax Theatre requires the North American or European dump.")
    if options & {"is-hd", "portraits", "is-prompts"} and disc != "ULUS10584":
        raise ValueError("The Innocent Sin visual packs are keyed to ULUS-10584.")
    if "english" in options and disc != "NPJH50581":
        raise ValueError("The upstream English patch requires NPJH-50581. Already-patched ISOs can be built as supplied.")
    return profile, options


def find_quests(dump: Path, saves: Path | None) -> Path | None:
    roots = [dump.parent]
    if saves is not None:
        roots.extend([saves, *list(saves.parents)[:3]])
    visited = set()
    for root in roots:
        for candidate in (root, root / "NPJH50329", root / "PSP/GAME/NPJH50329", root / "GAME/NPJH50329"):
            if candidate in visited:
                continue
            visited.add(candidate)
            if all((candidate / name).is_file() for name in QUEST_FILES):
                return candidate
    return None


def import_player_saves(source: Path, destination: Path, profile: str, quest_dir: Path | None) -> None:
    for relative in ("PSP/SAVEDATA", "SAVEDATA", "ms0/PSP/SAVEDATA", "game/ms0/PSP/SAVEDATA"):
        nested = source / relative
        if nested.is_dir():
            source = nested
            break
    if not source.is_dir():
        raise ValueError("Select a PSP save folder or the root of a copied memory stick.")
    prefixes, data_name = prep.SAVE_SOURCES[profile]
    candidates = [source] if (source / data_name).is_file() else sorted(source.iterdir())
    matched = 0
    for folder in candidates:
        if (not folder.is_dir() or folder.is_symlink() or not folder.name.startswith(prefixes)
                or not folder.name.isascii()
                or not all(c.isalnum() or c in "_-" for c in folder.name)
                or not (folder / data_name).is_file() or (folder / data_name).is_symlink()):
            continue
        if (folder / "PARAM.SFO").is_file():
            matched += prep.import_saves(folder, destination, profile)
        elif (folder / ".p2_meta.txt").is_file() and not (folder / ".p2_meta.txt").is_symlink():
            matched += 1
            target = destination / folder.name
            if target.exists():
                continue
            destination.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryDirectory(prefix=".legacy-save-", dir=destination) as temporary:
                stage = Path(temporary) / folder.name
                stage.mkdir()
                for file in (".p2_meta.txt", data_name):
                    shutil.copy2(folder / file, stage / file)
                stage.rename(target)
            print(f"Imported first-build save: {folder.name}", flush=True)
    if not matched and quest_dir is None:
        raise ValueError(f"No matching {profile.upper()} saves were found in the selected folder.")


def response(url: str, *, request_data: bytes | None = None):
    headers = {"User-Agent": "Persona2Recompiler/1.2"}
    if request_data is not None:
        headers["Content-Type"] = "application/json"
    return p2_mods.urlopen(url, data=request_data, headers=headers, timeout=60)


def verified_download(cache: Path, key: str, name: str) -> Path:
    entry = SOURCES[key]
    target = cache / name
    if target.is_file() and prep.sha256_file(target) == entry["sha256"]:
        return target
    cache.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".download-", dir=cache) as temporary:
        part = Path(temporary) / name
        if key == "ep_hd":
            download_mega_pack(entry, part)
        else:
            if urllib.parse.urlsplit(entry["url"]).hostname not in {"github.com", "raw.githubusercontent.com"}:
                raise ValueError("Unexpected GitHub download host.")
            with response(entry["url"]) as stream, part.open("wb") as output:
                total = 0
                while data := stream.read(1024 * 1024):
                    total += len(data)
                    if total > p2_mods.MAX_DOWNLOAD:
                        raise ValueError("The download exceeds the setup size limit.")
                    output.write(data)
        if prep.sha256_file(part) != entry["sha256"]:
            raise ValueError(f"The {name} download failed its SHA-256 check.")
        os.replace(part, target)
    return target


def download_mega_pack(entry: dict, path: Path):
    from Crypto.Cipher import AES
    # MEGA puts the public file key and IV in the author link fragment.
    raw = base64.urlsafe_b64decode(entry["mega_key"] + "=")
    cipher = AES.new(bytes(a ^ b for a, b in zip(raw[:16], raw[16:])), AES.MODE_CTR, nonce=raw[16:24])
    body = json.dumps([{"a": "g", "g": 1, "ssl": 2, "p": entry["mega_id"]}]).encode()
    with response("https://g.api.mega.co.nz/cs?id=2172", request_data=body) as result:
        record = json.loads(result.read(65536))[0]
    if not isinstance(record, dict) or record.get("s") != entry["size"]:
        raise ValueError("The author's HD texture archive is unavailable or has changed.")
    address = urllib.parse.urlsplit(record["g"])
    hostname = address.hostname or ""
    if address.scheme != "https" or not hostname.endswith((".mega.co.nz", ".mega.nz")):
        raise ValueError("Unexpected HD texture download host.")
    total = 0
    with response(address.geturl()) as stream, path.open("wb") as destination:
        while data := stream.read(1024 * 1024):
            total += len(data)
            if total > entry["size"]:
                raise ValueError("The HD texture download exceeds the expected size.")
            destination.write(cipher.decrypt(data))
    if total != entry["size"]:
        raise ValueError("The HD texture download was incomplete.")


def prepare_game(args, profile: str, options: set[str], game: Path, digest: str, quests: Path | None):
    if game.is_dir():
        if (game / "EBOOT.ELF").is_file() and (game / "disc.iso").is_file():
            return
        raise ValueError("A previous game workspace is incomplete.")
    cache = args.work / "Downloads"
    with tempfile.TemporaryDirectory(prefix=".prepare-", dir=game.parent) as temporary:
        root = Path(temporary)
        dump = args.dump
        target = root / "game"
        overrides = []
        if "english" in options:
            progress(24, "Downloading and applying the Eternal Punishment translation")
            archive = verified_download(cache, "ep_english", "p2ep_en_v1.0.zip")
            patcher = root / "english"
            p2_mods.extract_archive(archive, patcher)
            run([patcher / "patcher.exe", dump], cwd=patcher, timeout=600)
            candidates = list(patcher.glob("*.iso"))
            if len(candidates) != 1 or edition(prep.iso_disc_id(candidates[0]), set())[0] != profile:
                raise ValueError("The Eternal Punishment patcher did not create a matching ISO.")
            dump = candidates[0]
        if "french" in options:
            if args.xdelta is None:
                raise ValueError("The Innocent Sin French translation requires xdelta3.")
            progress(24, "Downloading and applying the Innocent Sin French translation")
            patch = verified_download(cache, "is_french", "P2IS_FR_Beta_v.0.3.4.xdelta")
            patched = root / "french.iso"
            try:
                run([args.xdelta, "-d", "-s", dump, patch, patched], timeout=300)
            except subprocess.CalledProcessError as exc:
                raise ValueError("The French patch could not be applied. Use a clean European ULES-01557 ISO, "
                                 "or select an already-translated ISO without the French checkbox.") from exc
            if prep.iso_disc_id(patched) != "ULES01557":
                raise ValueError("The French patch did not create a matching European ISO.")
            dump = patched
        if "undub" in options:
            progress(24, "Downloading and applying the Innocent Sin undub")
            archive = verified_download(cache, "undub", "p2is_undub.7z")
            extracted = root / "undub"
            p2_mods.extract_archive(archive, extracted, verified_7z=True)
            patch = next(extracted.glob("*.xdelta"), None)
            if patch is None or args.xdelta is None:
                raise ValueError("The undub package or xdelta3 is missing.")
            patched = root / "undub.iso"
            run([args.xdelta, "-d", "-s", dump, patch, patched], timeout=300)
            dump = patched
        if "theatre" in options:
            progress(28, "Downloading Climax Theatre and preparing the selected quests")
            target.mkdir()
            prep.stage_disc_image(dump, target / "disc.iso", False)
            p2_mods.install_mod("458681", target)
            overrides += ["--climax-theatre"]
            if quests is not None:
                overrides += ["--theatre-quests", str(quests)]
            else:
                print("Climax Theatre will be enabled. Imported Films requires the original NPJH50329 files "
                      "in the selected PSP memory stick copy.", flush=True)
        progress(35, "Preparing the PSP executable and disc image")
        decrypt_args = (["--python-decrypt-script", str(args.python_decrypt_script),
                         "--python-decrypt-interpreter", str(args.python_decrypt_interpreter)]
                        if args.python_decrypt_script else ["--pspdecrypt", str(args.pspdecrypt)])
        prepared = prep.main(["--profile", profile, "--iso", str(dump), "--game-dir", str(target),
                              *decrypt_args, *overrides])
        if prepared:
            raise ValueError("Game setup failed. See the setup log for the patcher's output.")
        (target / ".source-sha256").write_text(digest, encoding="ascii")
        target.rename(game)


def install_visuals(args, options: set[str], game: Path) -> None:
    selected = [BASE_MODS[item] for item in BASE_MODS if item in options]
    if "ep-hd" in options:
        progress(43, "Downloading the author's Eternal Punishment HD texture pack")
        if not (game / "mods/ep-ppsspp").is_dir():
            archive = verified_download(args.work / "Downloads", "ep_hd", "p2ep_hd_v050.zip")
            p2_mods.install_mod("ep-ppsspp", game, source=archive)
    if "ep-prompts" in options:
        selected.append(("489695", "Modern Button Prompts/Xbox/No Mods/Colored/NPJH50581"))
    for mod, variant in selected:
        if not (game / "mods" / mod).is_dir():
            p2_mods.install_mod(mod, game, variant)
    if "autosave" in options:
        autosave_dir = game / "mods/autosave"
        autosave_dir.mkdir(parents=True, exist_ok=True)
        ini = autosave_dir / "autosave.ini"
        if not ini.is_file():
            ini.write_text("enabled=1\ninterval_sec=60\nauto_resume=0\n", encoding="ascii")


def generate_game(args, install: Path, game: Path) -> Path:
    env = dict(os.environ)
    env["PATH"] = str(args.ucrt / "bin") + os.pathsep + env["PATH"]
    generated = install / "generated"
    tool_dir = args.work / "Compiler"
    common = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_MAKE_PROGRAM={args.ninja.as_posix()}",
              f"-DCMAKE_C_COMPILER={(args.ucrt / 'bin/gcc.exe').as_posix()}",
              f"-DCMAKE_CXX_COMPILER={(args.ucrt / 'bin/g++.exe').as_posix()}",
              "-DPSPRECOMP_BUILD_RECOMPILER_GUI=OFF", "-DPSPRECOMP_BUILD_TESTS=OFF",
              "-DPSPRECOMP_BUILD_PROFILE_TESTS=OFF"]
    configure = [args.cmake, "-S", SOURCE, "-B"]
    recomp = tool_dir / "psp_recomp.exe"
    elf = game / "EBOOT.ELF"
    progress(49, "Preparing the native recompiler")
    run([*configure, tool_dir, *common], env=env)
    run([args.cmake, "--build", tool_dir, "--target", "psp_recomp", "-j2"], env=env)
    stamp = generated / "inputs.txt"
    token = prep.sha256_file(elf) + "\n" + prep.sha256_file(recomp)
    if not (generated / "generated_registry.cpp").is_file() or not stamp.is_file() or stamp.read_text() != token:
        progress(56, "Translating PSP machine code")
        with tempfile.TemporaryDirectory(prefix=".generate-", dir=install) as temporary:
            candidate = Path(temporary) / "generated"
            candidate.mkdir()
            run([recomp, elf, "--auto", candidate], env=env)
            if not (candidate / "generated_registry.cpp").is_file():
                raise ValueError("PSP recompilation did not produce a registry.")
            if generated.exists():
                shutil.rmtree(generated)
            (candidate / "inputs.txt").write_text(token, encoding="ascii")
            candidate.rename(generated)
    return generated


def build_game(args, profile: str, install: Path, game: Path) -> Path:
    env = dict(os.environ)
    env["PATH"] = str(args.ucrt / "bin") + os.pathsep + env["PATH"]
    generated = generate_game(args, install, game)
    build = install / "build"
    common = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_MAKE_PROGRAM={args.ninja.as_posix()}",
              f"-DCMAKE_C_COMPILER={(args.ucrt / 'bin/gcc.exe').as_posix()}",
              f"-DCMAKE_CXX_COMPILER={(args.ucrt / 'bin/g++.exe').as_posix()}",
              "-DPSPRECOMP_BUILD_RECOMPILER_GUI=OFF", "-DPSPRECOMP_BUILD_TESTS=OFF",
              "-DPSPRECOMP_BUILD_PROFILE_TESTS=OFF"]
    configure = [args.cmake, "-S", SOURCE, "-B"]
    progress(66, "Building the Windows game. The first build can take several minutes.")
    run([*configure, build, *common, f"-DPSPRECOMP_PROFILE={profile}",
         f"-D{profile.upper()}_GENERATED_DIR={generated.as_posix()}",
         f"-DCMAKE_PREFIX_PATH={args.ucrt.as_posix()}", f"-DSDL3_DIR={args.sdl.as_posix()}",
         f"-DP2_DXC={args.dxc.as_posix()}", "-DPSPRECOMP_GENERATED_JOBS=2",
         "-DPSPRECOMP_GENERATED_OPT_LEVEL=0", "-DPSPRECOMP_AOT_PRODUCTION_FASTPATHS=ON"], env=env)
    run([args.cmake, "--build", build, "--target", "Yakumo", "-j2"], env=env)
    exe = build / "bin" / (profile + ".exe")
    config_dir = exe.parent / "configs"
    config_dir.mkdir(exist_ok=True)
    shutil.copy2(SOURCE / "configs/nids.csv", config_dir / "nids.csv")
    progress(94, "Verifying the playable build")
    clean_env = dict(os.environ)
    windows = Path(clean_env["SYSTEMROOT"])
    clean_env["PATH"] = os.pathsep.join((str(windows / "System32"), str(windows)))
    run([exe, "--smoke"], cwd=exe.parent, env=clean_env, timeout=30)
    settings = exe.parent / "p2_config.ini"
    if not settings.exists():
        settings.write_text("gpu_backend=1\nhd_textures=1\nprompt_style=4\n", encoding="ascii")
    return exe


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    for path in ("dump", "work", "cmake", "ninja", "ucrt", "sdl", "dxc"):
        parser.add_argument("--" + path, type=Path, required=True)
    decrypt = parser.add_mutually_exclusive_group(required=True)
    decrypt.add_argument("--pspdecrypt", type=Path)
    decrypt.add_argument("--python-decrypt-script", type=Path)
    parser.add_argument("--python-decrypt-interpreter", type=Path)
    parser.add_argument("--saves", type=Path)
    parser.add_argument("--xdelta", type=Path)
    parser.add_argument("--patches", default="")
    args = parser.parse_args()
    try:
        args.dump = args.dump.resolve(strict=True)
        args.work = args.work.resolve()
        args.saves = args.saves.resolve(strict=True) if args.saves else None
        args.cmake = validate_executable(args.cmake, {"cmake", "cmake.exe"}, "--cmake")
        args.ninja = validate_executable(args.ninja, {"ninja", "ninja.exe"}, "--ninja")
        if args.python_decrypt_script:
            args.python_decrypt_script = args.python_decrypt_script.resolve(strict=True)
            if not args.python_decrypt_script.is_file() or args.python_decrypt_script.suffix.lower() != ".py":
                raise ValueError("Select a local Python script (.py).")
            if not args.python_decrypt_interpreter:
                raise ValueError("Select a Python interpreter for the local decryptor.")
            args.python_decrypt_interpreter = validate_executable(
                args.python_decrypt_interpreter, {"python", "python.exe", "python3", "python3.exe"},
                "Decryptor Python interpreter")
        else:
            args.pspdecrypt = validate_executable(args.pspdecrypt, {"pspdecrypt", "pspdecrypt.exe"}, "--pspdecrypt")
        args.dxc = validate_executable(args.dxc, {"dxc", "dxc.exe"}, "--dxc")
        if args.xdelta:
            args.xdelta = validate_executable(args.xdelta, {"xdelta3", "xdelta3.exe"}, "--xdelta")
        validate_executable(args.ucrt / "bin/gcc.exe", {"gcc.exe"}, "UCRT C compiler")
        validate_executable(args.ucrt / "bin/g++.exe", {"g++.exe"}, "UCRT C++ compiler")
        progress(18, "Checking the selected disc")
        disc = prep.iso_disc_id(args.dump)
        profile, options = edition(disc, set(filter(None, args.patches.split(","))))
        quests = find_quests(args.dump, args.saves) if "theatre" in options else None
        digest = prep.sha256_file(args.dump)
        identity = hashlib.sha256((digest + "|" + ",".join(sorted(options)) + "|" +
                                  ("|".join(prep.sha256_file(quests / name) for name in QUEST_FILES)
                                   if quests else "")).encode()).hexdigest()[:16]
        if "french" in options:
            identity = hashlib.sha256(f"{identity}|{SOURCES['is_french']['sha256']}".encode()).hexdigest()[:16]
        if args.python_decrypt_script:
            script_digest = prep.sha256_file(args.python_decrypt_script)
            identity = hashlib.sha256(f"{identity}|python|{script_digest}".encode()).hexdigest()[:16]
        install = args.work / "Games" / f"{profile}-{identity}"
        game = install / "build/bin/game"
        game.parent.mkdir(parents=True, exist_ok=True)
        prepare_game(args, profile, options, game, digest, quests)
        if args.saves:
            import_player_saves(args.saves, game / "ms0/PSP/SAVEDATA", profile, quests)
        install_visuals(args, options, game)
        exe = build_game(args, profile, install, game)
        record = args.work / "LastGame.txt"
        pending = record.with_suffix(".tmp")
        pending.write_text(str(exe) + "\n", encoding="utf-8")
        os.replace(pending, record)
        progress(100, "Ready to play")
        print(f"Ready: {exe}", flush=True)
        return 0
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError, zipfile.BadZipFile) as exc:
        print(f"Setup failed: {exc}", file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
