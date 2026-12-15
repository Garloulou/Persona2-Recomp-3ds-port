"""Smoke-test the Windows launcher with synthetic ISO and PSP save fixtures."""

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from test_prepare_p2_iso import make_iso, param_sfo


def main(executable: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="p2-launcher-test-") as temporary:
        root = Path(temporary)
        launcher = root / "Persona2Recompiler.exe"
        shutil.copyfile(executable, launcher)
        source = root / "source"
        (source / "profiles" / "p2_common").mkdir(parents=True)
        (source / "CMakeLists.txt").touch()

        def run(*args, code=0):
            result = subprocess.run([launcher, *args], cwd=root, capture_output=True, text=True, timeout=30)
            if result.returncode != code:
                raise RuntimeError(result.stdout + result.stderr)
            return result.stdout

        assert "v1.1" in run("--version")
        assert str(source).lower() in run("--check-tools").lower()
        for ident, profile in (
            ("ULUS-10584", "p2is"), ("ULES-01557", "p2is"),
            ("ULJM-05759", "p2is"), ("NPJH-50329", "p2is"),
            ("ULJM-06081", "p2ep"), ("NPJH-50581", "p2ep"),
        ):
            iso = root / (ident + ".iso")
            make_iso(iso, ident, b"test data")
            result = run("--inspect-iso", str(iso))
            assert f"disc_id={ident}" in result and f"profile={profile}" in result, result

        unknown = root / "unknown.iso"
        make_iso(unknown, "ULES-01511", b"test data")
        assert "Unsupported disc ID" in run("--inspect-iso", str(unknown), code=1)

        for name, profile, file_name in (
            ("ULES015570000", "p2is", "P2PTUMI.SAV"),
            ("ULJM060810000", "p2ep", "P2PBATU.SAV"),
        ):
            slot = root / "stick" / "PSP" / "SAVEDATA" / name
            slot.mkdir(parents=True)
            fixture = slot / file_name
            fixture.write_bytes(b"PSP")
            (slot / "PARAM.SFO").write_bytes(param_sfo("SAVEDATA_DIRECTORY", name))
            assert "copied=1 skipped=0" in run("--import-psp-saves", profile, str(root / "stick"))
            imported = source / "profiles" / profile / "game" / "ms0" / "PSP" / "SAVEDATA" / name / file_name
            assert imported.read_bytes() == b"PSP"
            imported.write_bytes(b"PC")
            assert "copied=0 skipped=1" in run("--import-psp-saves", profile, str(slot))
            assert imported.read_bytes() == b"PC" and fixture.read_bytes() == b"PSP"
        print("Validated v1.1, six ISO IDs, wrong-ID rejection and both save import paths.")


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve())
