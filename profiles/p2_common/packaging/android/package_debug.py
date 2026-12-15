"""Package an ARM64 Persona 2 developer APK with SDLActivity."""
import argparse
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile
from zipfile import ZipFile


def run(*args):
    subprocess.run([str(arg) for arg in args], check=True)


def is_aarch64_elf(library: Path) -> bool:
    with library.open("rb") as handle:
        header = handle.read(20)
    return header[:6] == b"\x7fELF\x02\x01" and header[18:20] == b"\xb7\x00"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", choices=("p2is", "p2ep"))
    for option in ("native", "sdl_source", "sdl_library", "android_jar", "build_tools", "output"):
        parser.add_argument("--" + option.replace("_", "-"), type=Path, required=True)
    parser.add_argument("--ffmpeg-prefix", type=Path)
    parser.add_argument("--ffmpeg-source", type=Path)
    args = parser.parse_args()
    if bool(args.ffmpeg_prefix) != bool(args.ffmpeg_source):
        parser.error("provide both the Android FFmpeg prefix and its source directory")
    tools = args.build_tools.resolve(strict=True)
    output = args.output.resolve()
    if output.suffix.lower() != ".apk":
        parser.error("the output filename must end in .apk")
    for library in (args.native, args.sdl_library):
        if not is_aarch64_elf(library):
            parser.error(f"expected an ARM64 ELF library: {library}")
    output.parent.mkdir(parents=True, exist_ok=True)
    app = f"io.github.saumayd.persona2.{args.profile}"
    title = {"p2is": "Persona 2 Innocent Sin", "p2ep": "Persona 2 Eternal Punishment"}[args.profile]
    sdl = args.sdl_source.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix=".android-", dir=output.parent) as temp:
        work = Path(temp)
        manifest = work / "AndroidManifest.xml"
        manifest.write_text(f"""<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="{app}" android:versionCode="1" android:versionName="0.1-dev">
    <uses-sdk android:minSdkVersion="29" android:targetSdkVersion="35" />
    <application android:label="{title}" android:icon="@mipmap/launcher"
                 android:debuggable="true" android:allowBackup="false"
                 android:theme="@android:style/Theme.Material.NoActionBar.Fullscreen">
        <activity android:name="org.libsdl.app.SDLActivity" android:exported="true"
                  android:screenOrientation="sensorLandscape"
                  android:configChanges="keyboard|keyboardHidden|navigation|orientation|screenLayout|screenSize|smallestScreenSize|uiMode">
            <intent-filter>
                <action android:name="android.intent.action.MAIN" />
                <category android:name="android.intent.category.LAUNCHER" />
            </intent-filter>
        </activity>
    </application>
</manifest>
""", encoding="utf-8")
        classes = work / "classes"
        classes.mkdir()
        android_jar = args.android_jar.resolve(strict=True)
        java = sorted((sdl / "android-project/app/src/main/java").rglob("*.java"))
        if not java:
            parser.error("SDL Android Java sources are missing")
        activity = next((path for path in java if path.name == "SDLActivity.java"), None)
        if activity is None:
            parser.error("SDLActivity.java is missing from the SDL Android sources")
        source = activity.read_text(encoding="utf-8")
        original_thread = 'new Thread(new SDLMain(), "SDLThread")'
        if source.count(original_thread) != 1:
            parser.error("unsupported SDLActivity thread declaration")
        # Generated Allegrex calls can nest across large AOT units.
        tuned_activity = work / activity.name
        source = source.replace(
            original_thread, 'new Thread(null, new SDLMain(), "SDLThread", 64L * 1024 * 1024)')
        haptics = """
    public void p2TouchFeedback() {
        runOnUiThread(() -> getWindow().getDecorView().performHapticFeedback(
                android.view.HapticFeedbackConstants.KEYBOARD_TAP));
    }
"""
        # SDLActivity.java also declares helper classes. Insert into SDLActivity itself.
        activity_start = source.find("public class SDLActivity")
        activity_body = source.find("{", activity_start)
        if activity_start < 0 or activity_body < 0:
            parser.error("could not locate the SDLActivity class")
        tuned_activity.write_text(source[:activity_body + 1] + haptics + source[activity_body + 1:],
                                  encoding="utf-8")
        java[java.index(activity)] = tuned_activity
        run("javac", "--release", "11", "-classpath", android_jar, "-d", classes, *java)
        class_jar = work / "classes.jar"
        with ZipFile(class_jar, "w") as archive:
            for path in sorted(classes.rglob("*.class")):
                archive.write(path, path.relative_to(classes).as_posix())
        run(tools / "d8.bat", "--min-api", "29", "--lib", android_jar, "--output", work, class_jar)
        raw = work / "raw.apk"
        resources = work / "launcher-resources.zip"
        icons = Path(__file__).resolve().parent / "icons" / args.profile
        run(tools / "aapt2.exe", "compile", "--dir", icons, "-o", resources)
        run(tools / "aapt2.exe", "link", "-I", android_jar, "--manifest", manifest, "-o", raw, resources)
        project = Path(__file__).resolve().parents[4]
        with ZipFile(raw, "a") as archive:
            archive.write(work / "classes.dex", "classes.dex")
            archive.write(args.native, "lib/arm64-v8a/libmain.so")
            archive.write(args.sdl_library, "lib/arm64-v8a/libSDL3.so")
            archive.write(project / "LICENSE", "assets/licenses/Persona2.txt")
            archive.write(sdl / "LICENSE.txt", "assets/licenses/SDL3.txt")
            stb = (project / "profiles/mhp3rd/third_party/stb_image.h").read_text(encoding="utf-8")
            stb_license = stb[stb.index("This software is available under 2 licenses"):]
            archive.writestr("assets/licenses/stb_image.txt", stb_license.rsplit("*/", 1)[0].strip() + "\n")
            archive.write(project / "profiles/mhp3rd/third_party/tiny_aes/UNLICENSE",
                          "assets/licenses/tiny-AES-c.txt")
            if args.ffmpeg_prefix:
                for name in ("libavcodec.so", "libavutil.so"):
                    archive.write(args.ffmpeg_prefix / "lib" / name, "lib/arm64-v8a/" + name)
                archive.write(args.ffmpeg_source / "COPYING.LGPLv2.1",
                              "assets/licenses/FFmpeg-LGPL.txt")
                archive.writestr("assets/licenses/FFmpeg-SOURCE.txt",
                                 "FFmpeg is dynamically linked under LGPL 2.1 or later.\n"
                                 "Source: https://github.com/FFmpeg/FFmpeg/tree/n7.1.5\n"
                                 "Android build recipe: profiles/p2_common/packaging/android/build_media.sh\n")
        aligned = work / "aligned.apk"
        run(tools / "zipalign.exe", "-P", "16", "4", raw, aligned)
        key = output.parent / "persona2-dev.keystore"
        if not key.exists():
            keytool = shutil.which("keytool")
            if keytool is None and os.environ.get("JAVA_HOME"):
                keytool = Path(os.environ["JAVA_HOME"]) / "bin/keytool.exe"
            if not keytool:
                version = subprocess.run(["java", "-XshowSettings:properties", "-version"],
                                         check=True, capture_output=True, text=True)
                home = re.search(r"(?m)^\s*java.home = (.+)$", version.stderr)
                if home:
                    keytool = Path(home[1].strip()) / "bin/keytool.exe"
            if not keytool or not Path(keytool).is_file():
                parser.error("put keytool on PATH or set JAVA_HOME to your JDK")
            run(keytool, "-genkeypair", "-keystore", key, "-storepass", "android", "-keypass", "android",
                "-alias", "androiddebugkey", "-keyalg", "RSA", "-validity", "3650",
                "-dname", "CN=Persona 2 Development")
        signed = work / "signed.apk"
        run(tools / "apksigner.bat", "sign", "--ks", key, "--ks-pass", "pass:android", "--out", signed, aligned)
        run(tools / "apksigner.bat", "verify", signed)
        signed.replace(output)
    print(output)


if __name__ == "__main__":
    main()
