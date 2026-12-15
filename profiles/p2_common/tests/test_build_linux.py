import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from test_prepare_p2_iso import make_iso
import build_linux


class LinuxBuildTests(unittest.TestCase):
    def test_build_pipeline_reuses_prepared_game_and_generated_code(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for profile, disc in (("p2is", "ULUS-10584"), ("p2ep", "ULJM-06081")):
                with self.subTest(profile=profile):
                    dump = root / f"{profile}.iso"
                    make_iso(dump, disc, b"synthetic")
                    self.assertEqual(build_linux.edition(build_linux.prep.iso_disc_id(dump), set()),
                                     (profile, set()))
                    install = root / profile
                    tool = install / "compiler/psp_recomp"
                    tool.parent.mkdir(parents=True)
                    tool.write_bytes(b"compiler fixture")
                    args = SimpleNamespace(pspdecrypt=None, saves=None, jobs=2)
                    expected = install / "build/bin" / profile
                    commands = []

                    def record(command, **kwargs):
                        commands.append((command, kwargs))
                        if command[0] == tool:
                            (command[-1] / "generated_registry.cpp").touch()

                    with patch.object(build_linux, "run", side_effect=record):
                        self.assertEqual(build_linux.build_install(args, dump, profile, install), expected)
                        self.assertEqual(build_linux.build_install(args, dump, profile, install), expected)

                    self.assertEqual(sum(command[0] == tool for command, _ in commands), 1)
                    self.assertIn(([expected, "--smoke"], {"cwd": expected.parent, "timeout": 60}), commands)
                    self.assertTrue(any(f"-DPSPRECOMP_PROFILE={profile}" in command for command, _ in commands))
                    self.assertEqual((expected.parent / "game/disc.iso").read_bytes(), dump.read_bytes())
                    self.assertTrue((expected.parent / "game/EBOOT.ELF").is_file())
                    self.assertTrue((expected.parent / "configs/nids.csv").is_file())
