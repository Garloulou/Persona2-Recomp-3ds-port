#!/usr/bin/env python3
"""Download and install opt-in Persona 2 content from the original authors."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import ssl
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request
import zipfile
import webbrowser
from dataclasses import dataclass
from functools import lru_cache
from pathlib import Path, PurePosixPath

ROOT = Path(__file__).resolve().parents[3]
EP_PACK = "https://forums.ppsspp.org/showthread.php?tid=28838"
MAX_DOWNLOAD = 512 * 1024 * 1024
MAX_EXTRACTED = 2 * 1024 * 1024 * 1024
IMAGE_EXTENSIONS = {".png", ".jpg", ".jpeg", ".bmp"}


@dataclass(frozen=True)
class Mod:
    profile: str
    kind: str
    title: str
    file_id: int = 0
    size: int = 0
    checksum: str = ""


MODS = {
    "458681": Mod("p2is", "dlc", "Climax Theatre DLC enabler", 1079944, 753303,
                  "01945e29153f15c2ef8bd4b4c75d1c4d77d4345575024fecfec06ff1a55676e4"),
    "308752": Mod("p2is", "textures", "HD UI", 1657618, 185005952,
                  "8d029473e9ce37154f209ef2c7d7d9c7dfed9342f03600157cdf45c42545ce8b"),
    "451629": Mod("p2is", "textures", "HD UI Portrait Edits", 1184812, 23844846,
                  "1189f1a227cbe00fc183b927dc7d6d262fd440944e52d20eba1e7f549e1fb518"),
    "376821": Mod("p2is", "textures", "Modern HD button prompts", 797406, 935784,
                  "43375e2d7c7683b6ec369825e80139e7645e07a84194f382d6d2ac0f31c290c3"),
    "ep-ppsspp": Mod("p2ep", "textures", "PPSSPP UI Upscale v0.50"),
    "489695": Mod("p2ep", "textures", "Modern Controller Button Prompts", 1122017, 341397,
                  "5dd32a374efb8c8126a91fdeb9cd666495fd3f5a2cf285c2adedd8ca688b92fe"),
    "420385": Mod("p2ep", "movie", "HD opening", 915221, 13144162,
                  "2f9d3c7b8b0e505471a08097d27742e268af7ff5dff0bd6af464317a83b95a43"),
}
DISC_IDS = {"p2is": "ULUS10584", "p2ep": "NPJH50581"}
VISUAL_EDITIONS = {"p2is": {"ULUS10584"}, "p2ep": {"NPJH50581", "ULJM06081"}}


def _export_windows_roots_pem() -> Path:
    cert_dir = Path(os.environ.get("LOCALAPPDATA") or tempfile.gettempdir()) / "Persona2Recompiler" / "certs"
    cert_dir.mkdir(parents=True, exist_ok=True)
    bundle = cert_dir / "windows-ca-bundle.pem"
    ps_exe = Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32/WindowsPowerShell/v1.0/powershell.exe"
    script = (
        "$now=[DateTime]::UtcNow;"
        "$sb=[Text.StringBuilder]::new();"
        "foreach($l in 'LocalMachine','CurrentUser'){"
        "$s=[Security.Cryptography.X509Certificates.X509Store]::new('Root',$l);"
        "$s.Open([Security.Cryptography.X509Certificates.OpenFlags]::ReadOnly);"
        "try{foreach($c in $s.Certificates){"
        "if($c.NotAfter.ToUniversalTime() -gt $now){"
        "[void]$sb.AppendLine('-----BEGIN CERTIFICATE-----');"
        "[void]$sb.AppendLine([Convert]::ToBase64String($c.RawData,[Base64FormattingOptions]::InsertLineBreaks));"
        "[void]$sb.AppendLine('-----END CERTIFICATE-----')"
        "}}}finally{$s.Close()}}"
        "$tmp=$env:P2_CA_OUT+'.'+$PID+'.tmp';"
        "[IO.File]::WriteAllText($tmp,$sb.ToString(),[Text.UTF8Encoding]::new($false));"
        "Move-Item -LiteralPath $tmp -Destination $env:P2_CA_OUT -Force"
    )
    env = dict(os.environ)
    env["P2_CA_OUT"] = str(bundle)
    subprocess.run([str(ps_exe), "-NoLogo", "-NoProfile", "-NonInteractive", "-Command", script],
                   env=env, stdin=subprocess.DEVNULL, check=True, timeout=30)
    if not bundle.is_file() or bundle.stat().st_size == 0:
        raise ssl.SSLError("Could not export Windows root certificates.")
    return bundle


@lru_cache(maxsize=2)
def ssl_context(*, force_windows_roots: bool = False) -> ssl.SSLContext:
    if not force_windows_roots:
        verify = ssl.get_default_verify_paths()
        candidates = [
            os.environ.get("SSL_CERT_FILE"),
            verify.cafile,
            verify.openssl_cafile,
            str(Path(sys.prefix) / "etc/ssl/cert.pem"),
            str(Path(sys.prefix) / "etc/ssl/certs/ca-bundle.crt"),
        ]
        for item in candidates:
            if item:
                path = Path(item)
                if path.is_file() and path.stat().st_size > 0:
                    return ssl.create_default_context(cafile=str(path))
    if os.name == "nt":
        if hasattr(ssl, "enum_certificates"):
            der_certs = bytearray()
            for cert_bytes, encoding, _trust in ssl.enum_certificates("ROOT"):
                if encoding == "x509_asn":
                    der_certs.extend(cert_bytes)
            if der_certs:
                ctx = ssl.create_default_context()
                ctx.load_verify_locations(cadata=bytes(der_certs))
                return ctx
        bundle = _export_windows_roots_pem()
        os.environ.setdefault("SSL_CERT_FILE", str(bundle))
        return ssl.create_default_context(cafile=str(bundle))
    return ssl.create_default_context()


def urlopen(url: str, *, data: bytes | None = None, headers: dict[str, str] | None = None, timeout: int = 45):
    merged_headers = {"User-Agent": "Persona2Recomp-ModInstaller/1.0"}
    if headers:
        merged_headers.update(headers)
    request = urllib.request.Request(url, data=data, headers=merged_headers)
    try:
        return urllib.request.urlopen(request, timeout=timeout, context=ssl_context())
    except urllib.error.URLError as exc:
        if os.name == "nt" and isinstance(exc.reason, ssl.SSLCertVerificationError):
            return urllib.request.urlopen(request, timeout=timeout, context=ssl_context(force_windows_roots=True))
        raise


def resolve_tar_executable() -> str:
    if os.name == "nt":
        system_tar = Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32/tar.exe"
        if system_tar.is_file():
            return str(system_tar)
    return "tar"


def verify_archive(mod: Mod, path: Path) -> None:
    if path.stat().st_size != mod.size:
        raise ValueError("The archive does not match the verified GameBanana file size.")
    with path.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != mod.checksum:
            raise ValueError("The archive does not match the verified GameBanana SHA-256.")


def fetch_gamebanana(mod_id: str, target: Path) -> None:
    mod = MODS[mod_id]
    with urlopen(f"https://gamebanana.com/apiv11/Mod/{mod_id}/ProfilePage") as response:
        details = json.loads(response.read(2 * 1024 * 1024))
    entry = next((f for f in details["_aFiles"] if f["_idRow"] == mod.file_id), None)
    url = f"https://gamebanana.com/dl/{mod.file_id}"
    if (not entry or entry.get("_sDownloadUrl") != url or entry.get("_nFilesize") != mod.size
            or entry.get("_bIsArchived") or not 0 < mod.size <= MAX_DOWNLOAD):
        raise ValueError("The verified GameBanana file is no longer available.")
    digest = hashlib.sha256()
    received = 0
    with urlopen(url) as response, target.open("xb") as output:
        for chunk in iter(lambda: response.read(1024 * 1024), b""):
            received += len(chunk)
            if received > mod.size:
                raise ValueError("The download exceeded the expected size.")
            digest.update(chunk)
            output.write(chunk)
    if received != mod.size or digest.hexdigest() != mod.checksum:
        raise ValueError("The download did not match the verified GameBanana file.")


def zip_path(name: str) -> PurePosixPath:
    path = PurePosixPath(name.replace("\\", "/"))
    if path.is_absolute() or not path.parts or any(
        part in {".", ".."} or part.endswith((" ", ".")) or any(c in part for c in ':<>|?*"')
        or re.fullmatch(r"(?i:CON|PRN|AUX|NUL|COM[1-9¹²³]|LPT[1-9¹²³])", part.split(".")[0])
        for part in path.parts
    ):
        raise ValueError(f"Unsupported archive path: {name}")
    return path


def extract_archive(archive: Path, target: Path, *, verified_7z: bool = False) -> None:
    target.mkdir()
    if verified_7z:
        # The only 7z used here is the portrait archive pinned above by SHA-256.
        subprocess.run([resolve_tar_executable(), "-xf", str(archive), "-C", str(target)], check=True)
        return
    with zipfile.ZipFile(archive) as package:
        infos = package.infolist()
        if len(infos) > 50000 or sum(info.file_size for info in infos) > MAX_EXTRACTED:
            raise ValueError("Archive exceeds the supported extraction size.")
        for info in infos:
            path = target.joinpath(*zip_path(info.filename).parts)
            if info.is_dir():
                path.mkdir(parents=True, exist_ok=True)
            elif (info.external_attr >> 16) & 0o170000 not in (0, 0o100000):
                raise ValueError(f"Unsupported archive member: {info.filename}")
            else:
                path.parent.mkdir(parents=True, exist_ok=True)
                with package.open(info) as source, path.open("xb") as output:
                    shutil.copyfileobj(source, output)


def pack_roots(source: Path, profile: str) -> list[Path]:
    if (source / "textures.ini").is_file():
        return [source]
    title_roots = sorted(p for p in source.rglob("*") if p.is_dir() and p.name.upper() == DISC_IDS[profile])
    if title_roots:
        return title_roots
    return sorted({p.parent for p in source.rglob("textures.ini")})


def select_pack(source: Path, profile: str, variant: str | None) -> Path:
    options = pack_roots(source, profile)
    choices = {p.relative_to(source).as_posix(): p for p in options}
    if variant in choices:
        return choices[variant]
    if variant is None and len(options) == 1:
        return options[0]
    if not options:
        raise ValueError("No recognized texture pack in the archive.")
    raise ValueError("Choose a --variant from:\n  " + "\n  ".join(choices))


def stage_textures(source: Path, destination: Path, mod_id: str) -> None:
    count = 0
    for path in source.rglob("*"):
        if not path.is_file() or path.is_symlink():
            continue
        if path.suffix.lower() not in IMAGE_EXTENSIONS and path.name.lower() != "textures.ini":
            continue
        relative = path.relative_to(source)
        target = destination / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)
        count += path.suffix.lower() in IMAGE_EXTENSIONS
    if not count:
        raise ValueError(f"{mod_id} contains no supported textures.")


def install_mod(mod_id: str, game_dir: Path, variant: str | None = None, source: Path | None = None) -> None:
    mod = MODS[mod_id]
    if not (game_dir / "disc.iso").is_file():
        raise ValueError("Prepare the game before installing mods.")
    # Texture packs are keyed to a specific PSP release. DLC has its own ISO support.
    from prepare_p2_iso import iso_disc_id
    disc_id = iso_disc_id(game_dir / "disc.iso")
    if mod.kind != "dlc" and disc_id not in VISUAL_EDITIONS[mod.profile]:
        raise ValueError(f"This mod targets {DISC_IDS[mod.profile]}, but the prepared disc is {disc_id}.")
    if mod.kind == "dlc" and disc_id not in {"ULUS10584", "ULES01557"}:
        raise ValueError("Climax Theatre enabler requires a clean North American or European Innocent Sin ISO.")
    mods_dir = game_dir / "mods"
    target = mods_dir / mod_id
    if target.exists():
        raise ValueError(f"{mod.title} is already installed. Remove it before selecting a different variant.")
    if mod_id == "451629" and not (mods_dir / "308752" / "textures.ini").is_file():
        raise ValueError("Install Innocent Sin HD UI (308752) first. The portrait edits reuse its texture mappings.")
    if not mod.file_id and source is None:
        raise ValueError(f"Download the author's archive at {EP_PACK}, then use --archive <ZIP> or <extracted folder>.")
    mods_dir.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".install-", dir=mods_dir) as temporary:
        work = Path(temporary)
        extracted = work / "extracted"
        if mod.file_id:
            archive = source or work / "download"
            if source is None:
                fetch_gamebanana(mod_id, archive)
            else:
                verify_archive(mod, archive)
            extract_archive(archive, extracted, verified_7z=mod_id == "451629")
        elif source.is_dir():
            extracted = source
        else:
            extract_archive(source, extracted)
        stage = work / "ready"
        stage.mkdir()
        if mod.kind == "textures":
            stage_textures(select_pack(extracted, mod.profile, variant), stage, mod_id)
        elif mod.kind == "movie":
            movie = extracted / "F0141.pmf"
            with movie.open("rb") as stream:
                if stream.read(4) != b"PSMF":
                    raise ValueError("The opening archive does not contain a PSP movie.")
            shutil.copy2(movie, stage / "F0141.pmf")
        else:
            shutil.copy2(archive, stage / "patcher.zip")
        stage.rename(target)
    print(f"Installed {mod.title}: {target}")


def apply_theatre(game_dir: Path, clean_iso: Path, quests: Path | None, temporary: Path) -> tuple[Path, Path | None]:
    """Prepare with the author's patcher only when setup explicitly selects DLC."""
    from prepare_p2_iso import iso_disc_id
    disc_id = iso_disc_id(clean_iso)
    if disc_id not in {"ULUS10584", "ULES01557"}:
        raise ValueError("Climax Theatre requires a clean ULUS-10584 or ULES-01557 ISO.")
    files = ["PARAM.PBP", *(f"quest{i:02}.EDAT" for i in range(1, 9))]
    if quests is not None and not all((quests / name).is_file() for name in files):
        raise ValueError("Select the original NPJH50329 quest folder containing PARAM.PBP and quest01–08.EDAT.")
    installed = game_dir / "mods" / "458681"
    archive = installed / "patcher.zip"
    if not archive.is_file():
        raise ValueError("Install GameBanana mod 458681 first.")
    if os.name != "nt":
        raise ValueError("The original Climax Theatre patcher requires Windows.")
    verify_archive(MODS["458681"], archive)
    extracted = temporary / "patcher"
    extract_archive(archive, extracted)
    work = extracted / "is_dlc_patcher_v3"
    target = work / "P2IS_modded.iso"
    output = work / "quests"
    inputs = [str(quests / name) for name in files[1:]] if quests is not None else []
    subprocess.run([str(work / "patcher.exe"), str(clean_iso), *inputs],
                   cwd=work, stdin=subprocess.DEVNULL, timeout=600, check=True)
    if not target.is_file() or iso_disc_id(target) != disc_id:
        raise ValueError("The patcher did not produce a matching ISO.")
    if quests is None:
        return target, None
    if not all((output / name).is_file() and (output / name).stat().st_size for name in files[1:]):
        raise ValueError("The patcher did not produce the eight translated quests.")
    shutil.copy2(quests / files[0], output / files[0])
    return target, output


def show_manager(profile: str) -> None:
    import queue
    import threading
    import tkinter as tk
    from tkinter import filedialog, messagebox, simpledialog, ttk

    root = tk.Tk()
    root.title("Persona 2 Optional Mods")
    frame = ttk.Frame(root, padding=16)
    frame.grid()
    game_dir = ROOT / "profiles" / profile / "game"
    catalog = {mod.title: key for key, mod in MODS.items() if mod.profile == profile}
    selection = ttk.Combobox(frame, state="readonly", values=list(catalog), width=43)
    selection.grid(row=0, columnspan=3, sticky="ew")
    selection.current(0)
    status = tk.StringVar()
    ttk.Label(frame, textvariable=status, wraplength=430).grid(row=2, columnspan=3, sticky="w", pady=(8, 0))
    results = queue.Queue()

    def refresh(_event=None):
        installed = (game_dir / "mods" / catalog[selection.get()]).exists()
        status.set("Installed. Restart the game after changing mods." if installed else "Available to install.")
        install_button.state(["disabled" if installed else "!disabled"])
        remove_button.state(["!disabled" if installed else "disabled"])

    def source_page():
        key = catalog[selection.get()]
        webbrowser.open(f"https://gamebanana.com/mods/{key}" if MODS[key].file_id else EP_PACK)

    def install_selected():
        key = catalog[selection.get()]
        path = None
        if not MODS[key].file_id:
            path = filedialog.askopenfilename(title="Select the ZIP downloaded from the PPSSPP forum",
                                              filetypes=[("ZIP archives", "*.zip")])
            if not path:
                return
        selection.state(["disabled"])
        install_button.state(["disabled"])
        remove_button.state(["disabled"])
        status.set("Downloading and installing…" if path is None else "Importing texture pack…")

        def run(variant=None):
            try:
                install_mod(key, game_dir, variant, Path(path) if path else None)
                results.put("")
            except (OSError, ValueError, KeyError, zipfile.BadZipFile, subprocess.SubprocessError) as exc:
                results.put(str(exc))

        def poll():
            try:
                result = results.get_nowait()
            except queue.Empty:
                root.after(150, poll)
                return
            if result.startswith("Choose a --variant from:"):
                variants = result.splitlines()[1:]
                variant = simpledialog.askinteger("Texture variant",
                    "\n".join(f"{index}. {name.strip()}" for index, name in enumerate(variants, 1)),
                    minvalue=1, maxvalue=len(variants), parent=root)
                if variant is not None:
                    thread(variants[variant - 1].strip())
                    return
            elif result:
                messagebox.showerror("Optional mods", result)
            elif MODS[key].kind == "dlc":
                messagebox.showinfo("Climax Theatre", "The patch is downloaded. Follow the Climax Theatre steps "
                                    "in the shared setup guide to patch your ISO and rebuild the game.")
            selection.state(["!disabled"])
            refresh()

        def thread(variant=None):
            threading.Thread(target=run, args=(variant,), daemon=True).start()
            root.after(150, poll)

        thread()

    def remove_selected():
        key = catalog[selection.get()]
        if messagebox.askyesno("Optional mods", f"Remove {MODS[key].title} from this workspace?"):
            try:
                shutil.rmtree(game_dir / "mods" / key)
                refresh()
            except OSError as exc:
                messagebox.showerror("Optional mods", str(exc))

    ttk.Button(frame, text="Source page", command=source_page).grid(row=1, column=0, sticky="ew", pady=(8, 0))
    install_button = ttk.Button(frame, text="Install", command=install_selected)
    install_button.grid(row=1, column=1, sticky="ew", pady=(8, 0))
    remove_button = ttk.Button(frame, text="Remove", command=remove_selected)
    remove_button.grid(row=1, column=2, sticky="ew", pady=(8, 0))
    selection.bind("<<ComboboxSelected>>", refresh)
    refresh()
    root.mainloop()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game-dir", type=Path, help="Override the prepared workspace")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("list", help="List all optional mods")
    manager = commands.add_parser("manager", help="Open the optional mods window")
    manager.add_argument("profile", choices=DISC_IDS)
    install = commands.add_parser("install")
    install.add_argument("mod_id", choices=MODS)
    install.add_argument("--archive", type=Path, help="Use a previously downloaded archive or a PPSSPP pack folder")
    install.add_argument("--variant", help="Exact relative path printed when an archive contains multiple variants")
    remove = commands.add_parser("remove")
    remove.add_argument("mod_id", choices=MODS)
    args = parser.parse_args()
    if args.command == "manager":
        show_manager(args.profile)
        return 0
    if args.command == "list":
        for key, mod in MODS.items():
            print(f"{key:10s} {mod.profile.upper()}  {mod.title}")
        return 0
    mod = MODS[args.mod_id]
    game_dir = (args.game_dir or ROOT / "profiles" / mod.profile / "game").resolve()
    try:
        if args.command == "remove":
            shutil.rmtree(game_dir / "mods" / args.mod_id)
        else:
            install_mod(args.mod_id, game_dir, args.variant, args.archive and args.archive.resolve(strict=True))
    except (OSError, ValueError, KeyError, zipfile.BadZipFile, subprocess.SubprocessError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
