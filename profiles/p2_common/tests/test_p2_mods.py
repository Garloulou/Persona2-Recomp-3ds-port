import hashlib
import io
import os
import ssl
import sys
import tempfile
import unittest
import urllib.error
import zipfile
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import p2_mods
import prepare_p2_iso


class ModInstallerTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)

    def archive(self, members):
        path = self.root / "mod.zip"
        with zipfile.ZipFile(path, "w") as output:
            for name, data in members.items():
                output.writestr(name, data)
        return path

    def test_zip_rejects_parent_paths_and_windows_devices(self):
        for name in ("../outside", "C:/file", "textures/NUL.png", "textures/AUX", "textures/name. "):
            with self.subTest(name=name):
                with self.assertRaises(ValueError):
                    p2_mods.zip_path(name)

    def test_variants_require_an_explicit_selection(self):
        for name in ("a", "b"):
            (self.root / name / "NPJH50581").mkdir(parents=True)
        with self.assertRaisesRegex(ValueError, "Choose a --variant"):
            p2_mods.select_pack(self.root, "p2ep", None)
        self.assertEqual(p2_mods.select_pack(self.root, "p2ep", "b/NPJH50581"), self.root / "b" / "NPJH50581")

    @patch("prepare_p2_iso.iso_disc_id", return_value="NPJH50581")
    def test_forum_install_is_isolated_and_refuses_overwrite(self, _iso_disc_id):
        game = self.root / "game"
        game.mkdir()
        (game / "disc.iso").touch()
        archive = self.archive({"NPJH50581/textures.ini": "[hashes]\n",
                                "NPJH50581/UI/t.png": b"image",
                                "NPJH50581/extra.exe": b"ignored"})
        p2_mods.install_mod("ep-ppsspp", game, source=archive)
        installed = game / "mods" / "ep-ppsspp"
        self.assertEqual((installed / "UI" / "t.png").read_bytes(), b"image")
        self.assertFalse((installed / "extra.exe").exists())
        with self.assertRaisesRegex(ValueError, "already installed"):
            p2_mods.install_mod("ep-ppsspp", game, source=archive)

    @patch("prepare_p2_iso.iso_disc_id", return_value="NPJH50581")
    def test_invalid_forum_archive_leaves_no_installed_pack(self, _iso_disc_id):
        game = self.root / "game"
        game.mkdir()
        (game / "disc.iso").touch()
        archive = self.archive({"NPJH50581/textures.ini": "[hashes]\n"})
        with self.assertRaisesRegex(ValueError, "no supported textures"):
            p2_mods.install_mod("ep-ppsspp", game, source=archive)
        self.assertEqual(list((game / "mods").iterdir()), [])

    def test_verified_gamebanana_file_is_selected_and_downloaded(self):
        payload = b"archive"
        mod = p2_mods.Mod("p2is", "textures", "Test", 123, len(payload), hashlib.sha256(payload).hexdigest())
        entry = b'{"_aFiles":[{"_idRow":123,"_sDownloadUrl":"https://gamebanana.com/dl/123","_nFilesize":7}]}'
        target = self.root / "download"
        with patch.dict(p2_mods.MODS, {"fixture": mod}):
            with patch.object(p2_mods, "urlopen", side_effect=[io.BytesIO(entry), io.BytesIO(payload)]) as request:
                p2_mods.fetch_gamebanana("fixture", target)
                self.assertEqual(request.call_args_list[-1].args[0], "https://gamebanana.com/dl/123")
            self.assertEqual(target.read_bytes(), payload)
            with patch.object(p2_mods, "urlopen", side_effect=[io.BytesIO(entry), io.BytesIO(b"badzip!")]):
                with self.assertRaisesRegex(ValueError, "did not match"):
                    p2_mods.fetch_gamebanana("fixture", self.root / "bad")

    @patch("prepare_p2_iso.iso_disc_id", return_value="ULUS10584")
    def test_theatre_rejects_incomplete_quest_folder(self, _iso_disc_id):
        with self.assertRaisesRegex(ValueError, "quest01"):
            p2_mods.apply_theatre(self.root, self.root / "clean.iso", self.root / "quests", self.root)

    @patch("prepare_p2_iso.iso_disc_id", return_value="ULUS10584")
    def test_theatre_preserves_original_if_its_path_is_the_output(self, _iso_disc_id):
        disc = self.root / "disc.iso"
        disc.write_bytes(b"original")
        self.assertEqual(prepare_p2_iso.main(["--profile", "p2is", "--game-dir", str(self.root),
                                            "--iso", str(disc), "--climax-theatre"]), 1)
        self.assertEqual(disc.read_bytes(), b"original")

    def test_urlopen_ignores_empty_ca_bundle_and_retries_windows_roots(self):
        empty_cert = self.root / "cert.pem"
        empty_cert.write_bytes(b"")
        p2_mods.ssl_context.cache_clear()
        self.addCleanup(p2_mods.ssl_context.cache_clear)
        default_paths = ssl.DefaultVerifyPaths(None, None, "SSL_CERT_FILE", str(empty_cert), "SSL_CERT_DIR", None)
        sentinel = io.BytesIO(b"ok")
        fallback_ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        with patch.dict(os.environ, {"SSL_CERT_FILE": str(empty_cert)}, clear=False):
            with patch("p2_mods.ssl.get_default_verify_paths", return_value=default_paths):
                with patch("p2_mods.ssl_context", side_effect=[ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT), fallback_ctx]) as ctx_fn:
                    with patch("p2_mods.urllib.request.urlopen",
                               side_effect=[urllib.error.URLError(ssl.SSLCertVerificationError(1, "verify failed")), sentinel]):
                        response = p2_mods.urlopen("https://example.invalid/patch")
        self.assertIs(response, sentinel)
        if os.name == "nt":
            self.assertEqual(ctx_fn.call_args_list[-1].kwargs, {"force_windows_roots": True})


if __name__ == "__main__":
    unittest.main()
