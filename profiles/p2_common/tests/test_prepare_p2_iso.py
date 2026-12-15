import contextlib
import io
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import prepare_p2_iso as prep  # noqa: E402


def param_sfo(key, value):
    name = key.encode() + b"\0"
    data = value.encode() + b"\0"
    return (struct.pack("<4s4I", b"\0PSF", 0x101, 36, 36 + len(name), 1)
            + struct.pack("<HHIII", 0, 0x204, len(data), len(data), 0) + name + data)


def make_iso(path, disc_id, voice):
    sector = 2048
    raw = bytearray(24 * sector)

    def record(name, lba, size, directory=False):
        data = bytearray(33 + len(name) + (len(name) % 2 == 0))
        data[0] = len(data)
        struct.pack_into("<I", data, 2, lba)
        struct.pack_into("<I", data, 10, size)
        data[25] = 2 if directory else 0
        data[32] = len(name)
        data[33:33 + len(name)] = name
        return data

    def put(lba, data, start=0):
        offset = lba * sector + start
        raw[offset:offset + len(data)] = data

    sfo = param_sfo("DISC_ID", disc_id)
    eboot = b"\x7fELF" + b"synthetic executable"
    put(16, b"\x01CD001\x01")
    put(16, record(b"\0", 17, sector, True), 156)
    put(17, record(b"PSP_GAME", 18, sector, True))
    put(18, record(b"PARAM.SFO", 20, len(sfo)) + record(b"SYSDIR", 19, sector, True))
    put(19, record(b"EBOOT.BIN", 21, len(eboot)))
    put(20, sfo)
    put(21, eboot)
    put(22, voice)
    path.write_bytes(raw)


class SetupTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.output = io.StringIO()
        redirect = contextlib.redirect_stdout(self.output)
        redirect.__enter__()
        self.addCleanup(redirect.__exit__, None, None, None)

    def test_import_both_profiles_and_skip_occupied_slot(self):
        for profile, folder_name, data_file in (
            ("p2is", "ULUS105840000", "P2PTUMI.SAV"),
            ("p2ep", "ULJM060810000", "P2PBATU.SAV"),
        ):
            folder = self.root / "stick" / "PSP" / "SAVEDATA" / folder_name
            folder.mkdir(parents=True)
            (folder / "PARAM.SFO").write_bytes(param_sfo("SAVEDATA_DIRECTORY", folder_name))
            (folder / data_file).write_bytes(b"PSP")
            (folder / "ICON0.PNG").write_bytes(b"icon")
            destination = self.root / profile
            prep.import_saves(self.root / "stick", destination, profile)
            slot = destination / folder_name
            self.assertEqual((slot / data_file).read_bytes(), b"PSP")
            self.assertTrue((slot / "ICON0.PNG").is_file())
            (slot / data_file).write_bytes(b"PC")
            prep.import_saves(folder, destination, profile)
            self.assertEqual((slot / data_file).read_bytes(), b"PC")
            self.assertEqual((folder / data_file).read_bytes(), b"PSP")
        with self.assertRaises(ValueError):
            prep.import_saves(folder, self.root / "wrong-title", "p2is")

    def test_external_python_decryptor_validates_output_before_replacing_elf(self):
        iso = self.root / "source.iso"
        make_iso(iso, "ULUS-10584", b"")
        image = bytearray(iso.read_bytes())
        image[21 * 2048:21 * 2048 + 4] = b"~PSP"
        iso.write_bytes(image)
        script = self.root / "local decryptor.py"
        game = self.root / "out"
        args = ["--profile", "p2is", "--iso", str(iso), "--game-dir", str(game),
                "--python-decrypt-script", str(script)]
        elf = b"\x7fELF\x01\x01" + bytes(12) + b"\x08\x00"
        script.write_text(f"import sys\nfrom pathlib import Path\n"
                          f"assert Path(sys.argv[1]).read_bytes().startswith(b'~PSP')\n"
                          f"Path(sys.argv[2]).write_bytes({elf!r})\n", encoding="utf-8")
        self.assertEqual(prep.main(args), 0)
        script.write_text("import sys\nfrom pathlib import Path\n"
                          "Path(sys.argv[2]).write_bytes(b'invalid')\n", encoding="utf-8")
        self.assertEqual(prep.main(args), 1)
        self.assertEqual((game / "EBOOT.ELF").read_bytes(), elf)

    def test_reprepare_replaces_old_disc_reference(self):
        old = self.root / "old.iso"
        new = self.root / "new.iso"
        dest = self.root / "disc.iso"
        old.write_bytes(b"old")
        new.write_bytes(b"new")
        prep.stage_disc_image(old, dest, False)
        prep.stage_disc_image(new, dest, False)
        self.assertEqual(dest.read_bytes(), b"new")
        self.assertEqual(old.read_bytes(), b"old")

    @unittest.skipUnless(os.getenv("P2_TEST_XDELTA3") or shutil.which("xdelta3"), "xdelta3 is unavailable")
    def test_french_setup_stages_translated_disc_without_mutating_source(self):
        from types import SimpleNamespace
        import setup_build as setup

        xdelta3 = os.getenv("P2_TEST_XDELTA3") or shutil.which("xdelta3")
        base, translated = self.root / "base.iso", self.root / "translated.iso"
        make_iso(base, "ULES-01557", b"original")
        make_iso(translated, "ULES-01557", b"translated")
        cache = self.root / "Downloads"
        cache.mkdir()
        delta = cache / "P2IS_FR_Beta_v.0.3.4.xdelta"
        subprocess.run([xdelta3, "-e", "-s", str(base), str(translated), str(delta)], check=True)
        original = prep.sha256_file(base)
        args = SimpleNamespace(work=self.root, dump=base, xdelta=xdelta3,
                               pspdecrypt=None, python_decrypt_script=None)
        game = self.root / "game"
        with patch.dict(setup.SOURCES, {"is_french": {"sha256": prep.sha256_file(delta)}}):
            setup.prepare_game(args, "p2is", {"french"}, game, original, None)
        self.assertEqual((game / "disc.iso").read_bytes(), translated.read_bytes())
        self.assertEqual(prep.sha256_file(base), original)
        self.assertTrue((game / "EBOOT.ELF").read_bytes().startswith(b"\x7fELF"))

    @unittest.skipUnless(os.getenv("P2_TEST_XDELTA3") or shutil.which("xdelta3"), "xdelta3 is unavailable")
    def test_full_undub_setup_uses_patched_iso(self):
        xdelta3 = os.getenv("P2_TEST_XDELTA3") or shutil.which("xdelta3")
        base, modified, delta = (self.root / n for n in ("base.iso", "modified.iso", "undub.xdelta"))
        make_iso(base, "ULUS-10584", b"old audio fixture")
        make_iso(modified, "ULUS-10584", b"new audio fixture")
        subprocess.run([xdelta3, "-e", "-s", str(base), str(modified), str(delta)], check=True)
        game = self.root / "profiles" / "p2is" / "game"
        game.mkdir(parents=True)
        original = base.read_bytes()
        with patch.object(prep, "REPO_ROOT", self.root):
            args = ["--profile", "p2is", "--iso", str(base)]
            self.assertEqual(prep.main(args), 0)
            self.assertEqual(prep.main(args + ["--undub-patch", str(delta), "--xdelta3", xdelta3]), 0)
        self.assertEqual((game / "disc.iso").read_bytes(), modified.read_bytes())
        self.assertEqual(base.read_bytes(), original)
        self.assertTrue((game / "EBOOT.ELF").read_bytes().startswith(b"\x7fELF"))


if __name__ == "__main__":
    unittest.main()
