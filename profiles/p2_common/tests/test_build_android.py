import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ANDROID_DIR = Path(__file__).resolve().parents[1] / "packaging/android"
TOOLS_DIR = Path(__file__).resolve().parents[1] / "tools"
sys.path.insert(0, str(ANDROID_DIR))
sys.path.insert(0, str(TOOLS_DIR))

import build_android  # noqa: E402
import package_debug  # noqa: E402
import setup_build as setup  # noqa: E402


class BuildAndroidTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.home = Path(temporary.name)

    def test_android_manifest_pins_checksums(self):
        manifest = json.loads((ANDROID_DIR / "android_sources.json").read_text(encoding="utf-8"))
        for key in ("jdk", "commandlinetools", "ffmpeg", "sdl_aar", "sdl_src"):
            self.assertRegex(manifest[key]["url"], r"^https://")
            self.assertRegex(manifest[key]["sha256"], r"^[0-9a-f]{64}$")
        self.assertGreaterEqual(len(manifest["msys_packages"]), 10)
        for pkg in manifest["msys_packages"]:
            self.assertRegex(pkg["file"], r"^.+-\d.+x86_64\.pkg\.tar\.zst$")
            self.assertRegex(pkg["sha256"], r"^[0-9a-f]{64}$")

    def test_sdk_discovery_prefers_exact_and_falls_back_cleanly(self):
        sdk = self.home / "sdk"
        (sdk / "ndk/27.0.12077973/build/cmake").mkdir(parents=True)
        (sdk / "ndk/27.0.12077973/build/cmake/android.toolchain.cmake").touch()
        picked = build_android._pick_version_dir(
            sdk / "ndk", build_android.PREFERRED_NDK, "build/cmake/android.toolchain.cmake", "NDK"
        )
        self.assertEqual(picked.name, "27.0.12077973")

        (sdk / f"ndk/{build_android.PREFERRED_NDK}/build/cmake").mkdir(parents=True)
        (sdk / f"ndk/{build_android.PREFERRED_NDK}/build/cmake/android.toolchain.cmake").touch()
        exact = build_android._pick_version_dir(
            sdk / "ndk", build_android.PREFERRED_NDK, "build/cmake/android.toolchain.cmake", "NDK"
        )
        self.assertEqual(exact.name, build_android.PREFERRED_NDK)
        self.assertEqual(build_android.discover_android_sdk(sdk, self.home), sdk.resolve())

    def test_java_discovery_finds_managed_nested_jdk(self):
        nested = self.home / "Toolchain/jdk/jdk-21.0.7+6/bin"
        nested.mkdir(parents=True)
        (nested / "javac.exe").touch()
        with patch.dict(os.environ, {"JAVA_HOME": ""}, clear=False), patch("shutil.which", return_value=None):
            found = build_android.discover_java_home(None, self.home)
        self.assertEqual(found, nested.parent.resolve())

    def test_transfer_readme_mentions_both_adb_and_mtp_paths(self):
        apk = self.home / "p2is-abc-android.apk"
        game = self.home / "game"
        guide = self.home / "INSTALL.txt"
        build_android._write_transfer_readme(guide, apk, game, "p2is")
        text = guide.read_text(encoding="utf-8")
        self.assertIn("io.github.saumayd.persona2.p2is", text)
        self.assertIn("Android/data/io.github.saumayd.persona2.p2is/files/game/", text)
        self.assertIn("--install", text)

    def test_package_debug_validates_arm64_elf_header(self):
        arm64_so = self.home / "libarm64.so"
        x64_so = self.home / "libx64.so"
        arm64_hdr = bytearray(20)
        arm64_hdr[0:6] = b"\x7fELF\x02\x01"
        arm64_hdr[18:20] = (183).to_bytes(2, "little")
        arm64_so.write_bytes(bytes(arm64_hdr))
        x64_hdr = bytearray(arm64_hdr)
        x64_hdr[18:20] = (62).to_bytes(2, "little")
        x64_so.write_bytes(bytes(x64_hdr))
        self.assertTrue(package_debug.is_aarch64_elf(arm64_so))
        self.assertFalse(package_debug.is_aarch64_elf(x64_so))

    def test_generate_game_skips_codegen_when_inputs_match(self):
        install = self.home / "install"
        game = install / "game"
        generated = install / "generated"
        compiler = self.home / "Compiler"
        ucrt = self.home / "ucrt"
        game.mkdir(parents=True)
        generated.mkdir(parents=True)
        compiler.mkdir(parents=True)
        (ucrt / "bin").mkdir(parents=True)
        elf = game / "EBOOT.ELF"
        recomp = compiler / "psp_recomp.exe"
        elf.write_bytes(b"elf")
        recomp.write_bytes(b"recomp")
        (generated / "generated_registry.cpp").write_text("// ok", encoding="ascii")
        token = setup.prep.sha256_file(elf) + "\n" + setup.prep.sha256_file(recomp)
        (generated / "inputs.txt").write_text(token, encoding="ascii")

        args = SimpleNamespace(
            work=self.home,
            ucrt=ucrt,
            cmake=self.home / "cmake.exe",
            ninja=self.home / "ninja.exe",
        )
        calls = []
        with patch.object(setup, "run", side_effect=lambda cmd, **kw: calls.append([str(c) for c in cmd])):
            out = setup.generate_game(args, install, game)
        self.assertEqual(out, generated)
        self.assertEqual(len(calls), 2)
        self.assertFalse(any("psp_recomp.exe" in cmd[0] for cmd in calls))

    def test_powershell_scripts_parse_cleanly(self):
        ps_exe = Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32/WindowsPowerShell/v1.0/powershell.exe"
        if not ps_exe.is_file():
            self.skipTest("Windows PowerShell unavailable")
        scripts = [
            TOOLS_DIR / "setup_bootstrap.ps1",
            TOOLS_DIR / "package_setup.ps1",
            ANDROID_DIR / "android_bootstrap.ps1",
            ANDROID_DIR / "package_android_setup.ps1",
        ]
        quoted = ", ".join("'" + str(s).replace("'", "''") + "'" for s in scripts)
        probe = (
            f"foreach ($p in @({quoted})) {{ "
            "$err = $null; [void][System.Management.Automation.Language.Parser]::ParseFile($p, [ref]$null, [ref]$err); "
            "if ($err.Count -gt 0) { Write-Error ($err | Out-String); exit 1 } }"
        )
        res = subprocess.run([str(ps_exe), "-NoLogo", "-NoProfile", "-Command", probe],
                             capture_output=True, text=True)
        self.assertEqual(res.returncode, 0, msg=res.stderr)


if __name__ == "__main__":
    unittest.main()
