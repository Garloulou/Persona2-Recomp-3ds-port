#!/usr/bin/env python3
"""Prepare a user-supplied Persona 2 PSP ISO for psp_analyze / psp_recomp.

Reuses Yakumo's ISO9660 walker (profiles/mhp3rd/tools/extract_iso.py), parses
PARAM.SFO to verify DISC_ID, extracts SYSDIR executables and USRDIR assets
(explicitly skipping UMD Install Data blobs), and decrypts EBOOT.BIN via an
external pspdecrypt executable.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
MHP3RD_TOOLS = REPO_ROOT / "profiles" / "mhp3rd" / "tools"
sys.path.insert(0, str(MHP3RD_TOOLS))

import extract_iso  # noqa: E402


EXPECTED_DISC_IDS = {
    "p2is": {"ULUS-10584", "ULES-01557", "NPJH-50329", "ULJM-05759"},
    "p2ep": {"NPJH-50581", "ULJM-06081"},
}

INSTALL_DATA_MARKERS = ("install", "instdata", "install.dat")

SAVE_SOURCES = {
    "p2is": (("ULUS10584",), "P2PTUMI.SAV"),
    "p2ep": (("NPJH50581", "ULJM06081"), "P2PBATU.SAV"),
}


def parse_param_sfo(data: bytes) -> dict[str, str | int]:
    if len(data) < 20 or data[:4] != b"\x00PSF":
        raise ValueError("Invalid PARAM.SFO magic (expected \\x00PSF)")
    key_table_off, data_table_off, count = struct.unpack_from("<III", data, 8)
    result: dict[str, str | int] = {}
    for i in range(count):
        entry_off = 20 + i * 16
        k_off, fmt, used_len, _max_len, v_off = struct.unpack_from("<HHIII", data, entry_off)
        k_start = key_table_off + k_off
        k_end = data.index(b"\x00", k_start)
        key = data[k_start:k_end].decode("utf-8", errors="replace")
        v_start = data_table_off + v_off
        raw = data[v_start : v_start + used_len]
        if fmt == 0x0404 and len(raw) >= 4:
            result[key] = struct.unpack_from("<I", raw, 0)[0]
        else:
            result[key] = raw.rstrip(b"\x00").decode("utf-8", errors="replace")
    return result


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fp:
        for chunk in iter(lambda: fp.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def find_pspdecrypt(explicit: str | None) -> Path | None:
    if explicit:
        p = Path(explicit)
        return p if p.is_file() else None
    env = os.environ.get("PSPDECRYPT_EXE")
    if env and Path(env).is_file():
        return Path(env)
    for candidate in (
        REPO_ROOT.parent / "deps" / "pspdecrypt" / "pspdecrypt.exe",
        Path.home() / "Projects" / "deps" / "pspdecrypt" / "pspdecrypt.exe",
    ):
        if candidate.is_file():
            return candidate
    on_path = shutil.which("pspdecrypt") or shutil.which("pspdecrypt.exe")
    return Path(on_path) if on_path else None


def is_install_data_path(iso_path: str) -> bool:
    lower = iso_path.lower()
    return any(marker in lower for marker in INSTALL_DATA_MARKERS)


def import_saves(source: Path, destination: Path, profile: str) -> int:
    """Copy complete PSP folders without replacing an existing PC slot."""
    prefixes, data_name = SAVE_SOURCES[profile]
    if (source / "PSP" / "SAVEDATA").is_dir():
        source = source / "PSP" / "SAVEDATA"
    elif (source / "SAVEDATA").is_dir():
        source = source / "SAVEDATA"
    candidates = [source] if (source / "PARAM.SFO").is_file() else sorted(source.iterdir())
    matched = 0
    destination.mkdir(parents=True, exist_ok=True)
    for folder in candidates:
        if not folder.is_dir() or folder.is_symlink() or not folder.name.startswith(prefixes):
            continue
        if not folder.name.isascii() or not all(c.isalnum() or c in "_-" for c in folder.name):
            continue
        files = [path for path in folder.iterdir() if path.is_file() and not path.is_symlink()]
        if not {"PARAM.SFO", data_name}.issubset(path.name for path in files):
            continue
        metadata = parse_param_sfo((folder / "PARAM.SFO").read_bytes())
        if metadata.get("SAVEDATA_DIRECTORY", folder.name) != folder.name:
            raise ValueError(f"Save directory does not match PARAM.SFO: {folder.name}")
        matched += 1
        target = destination / folder.name
        if target.exists() or target.is_symlink():
            print(f"Skipped existing save slot: {folder.name}")
            continue
        with tempfile.TemporaryDirectory(prefix=".p2-import-", dir=destination) as temporary:
            staged = Path(temporary) / folder.name
            staged.mkdir()
            for path in files:
                if path.name != ".p2_meta.txt":
                    shutil.copy2(path, staged / path.name)
            staged.rename(target)
        print(f"Imported PSP save: {folder.name}")
    if not matched:
        raise ValueError(f"No matching PSP save folders for {profile}: {source}")
    return matched


def iso_disc_id(path: Path) -> str:
    with path.open("rb") as image:
        primary = extract_iso.read_sectors(image, 16, extract_iso.SECTOR)
        if primary[1:6] != b"CD001":
            raise ValueError(f"Not an ISO9660 image: {path}")
        entries: list[tuple[int, int]] = []

        def find_sfo(name: str, lba: int, size: int) -> None:
            if name == "/PSP_GAME/PARAM.SFO":
                entries.append((lba, size))

        extract_iso.walk(image, primary[156:190], "", find_sfo)
        if len(entries) != 1 or entries[0][1] > 65536:
            raise ValueError("Invalid or missing PSP_GAME/PARAM.SFO")
        metadata = parse_param_sfo(extract_iso.read_sectors(image, *entries[0]))
    return str(metadata.get("DISC_ID", "")).strip().replace("-", "")


def stage_disc_image(source: Path, target: Path, copy: bool) -> None:
    if target.is_file() and source.samefile(target):
        return
    with tempfile.TemporaryDirectory(prefix=".p2-disc-", dir=target.parent) as temporary:
        staged = Path(temporary) / "disc.iso"
        if not copy:
            try:
                os.link(source, staged)
            except OSError:
                shutil.copy2(source, staged)
        else:
            shutil.copy2(source, staged)
        os.replace(staged, target)


def prepare_iso(args: argparse.Namespace, iso_path: Path, game_dir: Path) -> int:
    sysdir = game_dir / "PSP_GAME" / "SYSDIR"
    ms0_savedata = game_dir / "ms0" / "PSP" / "SAVEDATA"
    game_dir.mkdir(parents=True, exist_ok=True)
    ms0_savedata.mkdir(parents=True, exist_ok=True)

    # 1. Extract PARAM.SFO + SYSDIR (EBOOT.BIN & any PRXs) using Yakumo's ISO walker
    rc = extract_iso.main(
        ["extract_iso.py", str(iso_path), str(game_dir), "/PSP_GAME/PARAM.SFO", "/PSP_GAME/SYSDIR"]
    )
    if rc != 0:
        return rc

    sfo_path = game_dir / "PSP_GAME" / "PARAM.SFO"
    if not sfo_path.is_file():
        print("error: /PSP_GAME/PARAM.SFO missing from ISO", file=sys.stderr)
        return 1

    sfo = parse_param_sfo(sfo_path.read_bytes())
    disc_id = str(sfo.get("DISC_ID", "")).strip()
    normalized_disc_id = disc_id.replace("-", "")
    title = str(sfo.get("TITLE", "")).strip()
    print(f"Detected PARAM.SFO -> DISC_ID={disc_id!r}, TITLE={title!r}")
    expected_norm = {x.replace("-", "") for x in EXPECTED_DISC_IDS[args.profile]}
    if normalized_disc_id not in expected_norm:
        raise ValueError(f"DISC_ID {disc_id!r} is not a supported {args.profile} edition")

    eboot_bin = sysdir / "EBOOT.BIN"
    if not eboot_bin.is_file():
        print(f"error: missing {eboot_bin}", file=sys.stderr)
        return 1
    print(f"Encrypted EBOOT.BIN SHA-256: {sha256_file(eboot_bin)}")

    # 2. Decrypt EBOOT.BIN -> game/EBOOT.ELF
    eboot_elf = game_dir / "EBOOT.ELF"
    magic = eboot_bin.read_bytes()[:4]
    if magic == b"\x7fELF":
        shutil.copy2(eboot_bin, eboot_elf)
        print(f"EBOOT.BIN is already plaintext ELF -> copied to {eboot_elf}")
    else:
        with tempfile.TemporaryDirectory(prefix=".p2-decrypt-", dir=game_dir) as temporary:
            output = Path(temporary) / "EBOOT.ELF"
            if args.python_decrypt_script:
                script = args.python_decrypt_script.resolve(strict=True)
                if not script.is_file() or script.suffix.lower() != ".py":
                    raise ValueError("Select a trusted local Python decryptor script (.py).")
                cmd = [args.python_decrypt_interpreter or sys.executable, str(script), str(eboot_bin), str(output)]
                tool = "Python decryptor"
            else:
                pspdec = find_pspdecrypt(args.pspdecrypt)
                if not pspdec:
                    raise ValueError("Encrypted EBOOT.BIN requires --pspdecrypt or --python-decrypt-script.")
                cmd = [str(pspdec), "-o", str(output), str(eboot_bin)]
                tool = "pspdecrypt"
            print(f"Decrypting EBOOT.BIN with {tool}")
            result = subprocess.run(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL
                                    if args.python_decrypt_script else None, check=False, timeout=120)
            if result.returncode != 0 or not output.is_file():
                raise ValueError(f"{tool} failed to produce EBOOT.ELF (exit {result.returncode}).")
            with output.open("rb") as executable:
                header = executable.read(20)
            if (len(header) != 20 or header[:6] != b"\x7fELF\x01\x01"
                    or header[18:20] != b"\x08\x00"):
                raise ValueError(f"{tool} did not produce a little-endian MIPS ELF32 executable.")
            output.replace(eboot_elf)
    print(f"Decrypted EBOOT.ELF SHA-256: {sha256_file(eboot_elf)}")

    # 3. Optionally extract USRDIR assets (skipping encrypted UMD Install Data)
    if args.extract_usrdir:
        tmp_entries: list[str] = []
        with iso_path.open("rb") as img:
            primary = extract_iso.read_sectors(img, 16, extract_iso.SECTOR)
            root = primary[156:190]
            extract_iso.walk(img, root, "", lambda p, _l, _s: tmp_entries.append(p))
        usr_targets = [
            p for p in tmp_entries if p.startswith("/PSP_GAME/USRDIR/") and not is_install_data_path(p)
        ]
        skipped = [p for p in tmp_entries if p.startswith("/PSP_GAME/USRDIR/") and is_install_data_path(p)]
        if skipped:
            print(f"Skipping {len(skipped)} UMD Install Data entries: {skipped}")
        if usr_targets:
            extract_iso.main(["extract_iso.py", str(iso_path), str(game_dir), *usr_targets])

    # 4. Place disc.iso reference
    disc_dest = game_dir / "disc.iso"
    stage_disc_image(iso_path, disc_dest, args.copy_iso)
    print(f"Prepared {args.profile} game workspace in: {game_dir}")
    return 0


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="Prepare a Persona 2 PSP ISO or import matching PSP saves.")
    parser.add_argument("--profile", required=True, choices=["p2is", "p2ep"])
    parser.add_argument("--iso", type=Path, help="Path to a user-supplied Persona 2 PSP ISO")
    decrypt = parser.add_mutually_exclusive_group()
    decrypt.add_argument("--pspdecrypt", help="Path to external pspdecrypt executable")
    decrypt.add_argument("--python-decrypt-script", type=Path,
                         help="Trusted local Python script taking EBOOT.BIN and output ELF paths")
    parser.add_argument("--python-decrypt-interpreter", help="Python interpreter for the local script")
    parser.add_argument("--extract-usrdir", action="store_true", help="Also extract USRDIR, skipping Install Data")
    parser.add_argument("--copy-iso", action="store_true", help="Copy disc.iso instead of hardlinking")
    parser.add_argument("--psp-saves", type=Path, help="A PSP save folder, SAVEDATA folder, or memory stick root")
    parser.add_argument("--undub-patch", type=Path, help="Innocent Sin USA full-ISO .xdelta patch")
    parser.add_argument("--xdelta3", help="Path to xdelta3 executable (otherwise found on PATH)")
    parser.add_argument("--game-dir", type=Path, help="Override the prepared workspace")
    parser.add_argument("--climax-theatre", action="store_true", help="Apply the installed author's theatre patch")
    parser.add_argument("--theatre-quests", type=Path, help="Original PSP DLC folder NPJH50329")
    args = parser.parse_args(argv)
    if args.python_decrypt_interpreter and not args.python_decrypt_script:
        parser.error("--python-decrypt-interpreter requires --python-decrypt-script")
    if not args.iso and not args.psp_saves:
        parser.error("provide --iso, --psp-saves, or both")
    if args.undub_patch and (not args.iso or args.profile != "p2is"):
        parser.error("--undub-patch requires the Innocent Sin USA ISO")
    if args.climax_theatre and (not args.iso or args.profile != "p2is" or args.undub_patch):
        parser.error("--climax-theatre requires a clean Innocent Sin ISO")
    if args.theatre_quests and not args.climax_theatre:
        parser.error("--theatre-quests requires --climax-theatre")
    game_dir = (args.game_dir or REPO_ROOT / "profiles" / args.profile / "game").resolve()
    try:
        if args.iso:
            source = args.iso.resolve(strict=True)
            if args.undub_patch:
                patch = args.undub_patch.resolve(strict=True)
                decoder = args.xdelta3 or shutil.which("xdelta3")
                if not decoder:
                    raise ValueError("xdelta3 was not found. Pass --xdelta3 or add it to PATH.")
                if iso_disc_id(source) != "ULUS10584":
                    raise ValueError("The undub patch requires an unpatched USA ULUS-10584 ISO.")
                game_dir.mkdir(parents=True, exist_ok=True)
                with tempfile.TemporaryDirectory(prefix=".p2is-undub-", dir=game_dir) as temporary:
                    patched = Path(temporary) / "undub.iso"
                    subprocess.run([decoder, "-d", "-s", str(source), str(patch), str(patched)], check=True)
                    if iso_disc_id(patched) != "ULUS10584":
                        raise ValueError("The patched ISO must still identify as ULUS-10584.")
                    result = prepare_iso(args, patched, game_dir)
            elif args.climax_theatre:
                from p2_mods import apply_theatre
                if source == (game_dir / "disc.iso").resolve():
                    raise ValueError("Select the original ISO outside the prepared workspace so it remains available.")
                game_dir.mkdir(parents=True, exist_ok=True)
                with tempfile.TemporaryDirectory(prefix=".p2-theatre-", dir=game_dir) as temporary:
                    patched, quests = apply_theatre(game_dir, source, args.theatre_quests and
                                                   args.theatre_quests.resolve(strict=True), Path(temporary))
                    quest_target = game_dir / "ms0" / "PSP" / "GAME" / iso_disc_id(source)
                    if quests is not None and quest_target.exists():
                        raise ValueError(f"Move the existing DLC directory before installing translated quests: {quest_target}")
                    result = prepare_iso(args, patched, game_dir)
                    if result == 0 and quests is not None:
                        quest_target.parent.mkdir(parents=True, exist_ok=True)
                        quests.rename(quest_target)
                    elif result == 0:
                        print("Climax Theatre enabled. Supply --theatre-quests to install the translated quests.")
            else:
                result = prepare_iso(args, source, game_dir)
            if result:
                return result
        if args.psp_saves:
            import_saves(args.psp_saves.resolve(strict=True), game_dir / "ms0" / "PSP" / "SAVEDATA", args.profile)
    except (OSError, ValueError, struct.error, subprocess.SubprocessError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    # Disc titles can be Japanese; never let a non-UTF-8 console (e.g. cp1252) abort preparation.
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(errors="backslashreplace")
    raise SystemExit(main(sys.argv[1:]))
