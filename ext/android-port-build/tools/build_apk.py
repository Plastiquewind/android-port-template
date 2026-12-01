"""Build a port's APK: the native library (tools/build_android.py), the shared native libraries, the launcher, the
game's Java and resources, signed for release or with a local debug key.

The game repository and its settings come from tools/port.py. A game can add generated resources (an icon made
from its own installation, a launcher backdrop) in tools/game_build.py: resources(res) is called with the
resource folder before it is compiled, so the repository holds none of the game's art."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import ssl
import struct
import subprocess
import sys
import tempfile
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import port
from build_android import native_dependencies, sha

ROOT = port.GAME
LAUNCHER = port.LAUNCHER


def run(*args):
    subprocess.run([str(arg) for arg in args], cwd=ROOT, check=True)


def strip_for_apk(source, target, strip):
    if source.resolve() == target.resolve():
        raise ValueError("Keep the unstripped library for offline symbols")
    run(strip, "--strip-unneeded", "-o", target, source)


# The launcher lists assets/native-licenses by file name: name each text after its component.
LICENSE_TITLES = {
    "LICENSE": "DXVK.txt",
    "COPYING.MinGW-w64.txt": "MinGW-w64 headers (DXVK).txt",
    "OpenAL-COPYING.txt": "OpenAL Soft.txt",
    "OpenAL-PFFFT-LICENSE.txt": "PFFFT (OpenAL Soft).txt",
    "fmt-LICENSE.txt": "fmt (OpenAL Soft).txt",
    "GSL-LICENSE.txt": "Microsoft GSL (OpenAL Soft).txt",
    "Oboe-LICENSE.txt": "Oboe.txt",
    "SOURCE-PROVENANCE.txt": "Native audio sources.txt",
    "LLVM-NDK-NOTICE.txt": "LLVM libc++ (Android NDK).txt",
    "adrenotools.BSD-2-Clause.txt": "adrenotools.txt",
    "linkernsbypass.BSD-2-Clause.txt": "linkernsbypass.txt",
    "Mesa-license.rst": "Mesa Turnip.txt",
}
# Generic file names of a component's own folder (reference/<folder>/<name>).
FOLDER_LICENSE_TITLES = {
    ("vkd3d", "COPYING"): "vkd3d-shader (LGPL-2.1).txt",
    ("vkd3d", "AUTHORS"): "vkd3d-shader authors.txt",
}


def icon_from_exe(exe, target):
    """The largest image of a Windows executable's first icon group (a PNG), e.g. for the app icon taken from the
    player's installed game at build time (a game's tools/game_build.py calls it)."""
    import pefile
    exe = Path(exe)
    if not exe.is_file():
        raise SystemExit(f"The game's executable for the app icon is missing: {exe}")
    pe = pefile.PE(str(exe), fast_load=True)
    pe.parse_data_directories([pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_RESOURCE"]])
    icons, groups = {}, []
    for kind in pe.DIRECTORY_ENTRY_RESOURCE.entries:
        if kind.id not in (3, 14):   # RT_ICON, RT_GROUP_ICON
            continue
        for entry in kind.directory.entries:
            leaf = entry.directory.entries[0].data.struct
            data = pe.get_data(leaf.OffsetToData, leaf.Size)
            if kind.id == 3:
                icons[entry.id] = data
            else:
                groups.append(data)
    if not groups:
        raise SystemExit(f"{exe.name} has no icon")
    group = groups[0]
    best = None
    for index in range(struct.unpack_from("<H", group, 4)[0]):
        width, height, _, _, _, bits, _, icon = struct.unpack_from("<BBBBHHIH", group, 6 + 14 * index)
        key = (width or 256, bits)
        if best is None or key > best[0]:
            best = (key, icons[icon])
    data = best[1]
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise SystemExit(f"{exe.name}: the largest icon image is no PNG")
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(data)


VERSION_STAGES = {"dev": 10, "alpha": 30, "beta": 50, "rc": 70}


def version_code(name):
    """versionCode from a version name, so a later release always installs over an earlier one:
    MAJOR*1000000 + MINOR*10000 + PATCH*100 + S, S = dev 10+N, alpha 30+N, beta 50+N, rc 70+N, final 99
    (N = 0..9). 0.2.0-dev -> 20010, 0.2.0-rc1 -> 20071, 0.2.0 -> 20099, 1.0.0 -> 1000099."""
    import re
    match = re.fullmatch(r"(\d+)\.(\d+)(?:\.(\d+))?(?:-(dev|alpha|beta|rc)(\d)?)?", name)
    if not match or int(match[2]) > 99 or int(match[3] or 0) > 99:
        raise SystemExit(f"Version {name!r} is not MAJOR.MINOR[.PATCH][-dev|-alpha|-beta|-rc[N]] (MINOR, PATCH up to 99)")
    stage = VERSION_STAGES[match[4]] + int(match[5] or 0) if match[4] else 99
    return int(match[1]) * 1000000 + int(match[2]) * 10000 + int(match[3] or 0) * 100 + stage


def release_version(manifest_text, requested):
    """The version to build: --version, else a vMAJOR.MINOR... tag on HEAD, else the manifest's versionName."""
    if requested:
        return requested.removeprefix("v")
    tag = subprocess.run(["git", "-C", str(ROOT), "describe", "--tags", "--exact-match", "--match", "v[0-9]*"],
                         capture_output=True, text=True)
    if tag.returncode == 0 and tag.stdout.strip():
        return tag.stdout.strip().removeprefix("v")
    import re
    return re.search(r'android:versionName="([^"]*)"', manifest_text)[1]


def game_hooks():
    """The game's tools/game_build.py, or None."""
    path = ROOT / "tools/game_build.py"
    if not path.is_file():
        return None
    import importlib.util
    sys.path.insert(0, str(path.parent))
    spec = importlib.util.spec_from_file_location("game_build", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--library", type=Path, help="Use an already built lib<library>.so")
    parser.add_argument("--output", type=Path, default=ROOT / "build/apk" / port.APK_NAME)
    parser.add_argument("--version", help="versionName such as 0.2.0-dev (default: the v* tag on HEAD, else the "
                        "manifest's); versionCode follows from it")
    args = parser.parse_args()
    strip = port.llvm_bin() / "llvm-strip.exe"
    tools = port.build_tools()
    android = port.android_jar()
    java = port.java_bin()
    library = args.library or ROOT / "build/android" / port.LIBRARY_FILE
    if not args.library:
        run(sys.executable, Path(__file__).resolve().parent / "build_android.py", "--shared")
    library = library.resolve()
    data = library.read_bytes()
    if len(data) < 64 or data[:5] != b"\x7fELF\x02" or struct.unpack_from("<HH", data, 16) != (3, 183):
        parser.error("The APK requires an AArch64 ELF shared library")
    runtime, pinned, licenses = native_dependencies()
    native_pins = {path.relative_to(ROOT).as_posix(): digest for path, digest in pinned.items()}
    built = json.loads(library.with_suffix(".json").read_text())
    if built.get("sha256") != hashlib.sha256(data).hexdigest() or built.get("native_dependencies") != native_pins:
        parser.error("Game library receipt does not match the current native audio/DXVK bundle; rebuild it first")
    out = args.output.resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    # Release signing: a keystore (PORT_KEYSTORE / "keystore" in local.json, alias PORT_KEY_ALIAS / "key_alias",
    # password from PORT_KEYSTORE_PASSWORD, else from the file PORT_KEYSTORE_PASSWORD_FILE /
    # "keystore_password_file"), or a signer config (PORT_SIGNING_CONFIG: JSON with a "signer"
    # object naming dir, apksigner, cert, key and expected_cert_sha256); without either, a local debug keystore.
    # An update installs only over an APK signed with the same key, so releases must always use the same one.
    keystore_path = port.setting("PORT_KEYSTORE", "keystore")
    config = Path(os.environ["PORT_SIGNING_CONFIG"]) if os.environ.get("PORT_SIGNING_CONFIG") else None
    if keystore_path:
        password_file = port.setting("PORT_KEYSTORE_PASSWORD_FILE", "keystore_password_file")
        if os.environ.get("PORT_KEYSTORE_PASSWORD"):
            password = "env:PORT_KEYSTORE_PASSWORD"
        elif password_file and password_file.is_file():
            password = "file:" + str(password_file)
        else:
            parser.error("Release signing needs PORT_KEYSTORE_PASSWORD or a keystore_password_file")
        if not keystore_path.is_file():
            parser.error(f"Release keystore missing: {keystore_path}")
        alias = os.environ.get("PORT_KEY_ALIAS") or port.local().get("key_alias")
        signer = tools / "lib/apksigner.jar"
        sign = ["--ks", keystore_path, "--ks-pass", password] + (["--ks-key-alias", alias] if alias else [])
        certificate_sha = None
    elif config and config.is_file():
        signing = json.loads(config.read_text())["signer"]
        signer_dir = Path(signing["dir"])
        signer = signer_dir / signing["apksigner"]
        certificate = signer_dir / signing["cert"]
        key = signer_dir / signing["key"]
        for required in (signer, certificate, key):
            if not required.is_file():
                parser.error(f"Configured portable signing input is missing: {required}")
        certificate_sha = hashlib.sha256(ssl.PEM_cert_to_DER_cert(certificate.read_text())).hexdigest()
        if certificate_sha != signing["expected_cert_sha256"]:
            parser.error("Configured signing certificate SHA256 mismatch")
        sign = ["--key", key, "--cert", certificate]
    else:
        keystore = ROOT / "build/android/debug.keystore"
        if not keystore.exists():
            keystore.parent.mkdir(parents=True, exist_ok=True)
            run(java / "keytool.exe", "-genkeypair", "-keystore", keystore, "-storepass", "android", "-keypass", "android",
                "-alias", "androiddebugkey", "-keyalg", "RSA", "-keysize", "2048", "-validity", "10000",
                "-dname", "CN=Android Debug,O=Android,C=US")
        signer = tools / "lib/apksigner.jar"
        sign = ["--ks", keystore, "--ks-pass", "pass:android", "--key-pass", "pass:android"]
        certificate_sha = None
    with tempfile.TemporaryDirectory(prefix="apk-", dir=out.parent) as temporary:
        stage = Path(temporary)
        packaged_library = stage / port.LIBRARY_FILE
        strip_for_apk(library, packaged_library, strip)
        packaged_library_sha = sha(packaged_library)
        packaged_library_size = packaged_library.stat().st_size
        if sha(library) != built["sha256"]:
            raise ValueError("Game library changed while preparing the APK")
        classes, dex, assets = stage / "classes", stage / "dex", stage / "assets"
        for directory in (classes, dex, assets):
            directory.mkdir()
        for name, source in (("THIRD_PARTY_NOTICES.md", ROOT / "THIRD_PARTY_NOTICES.md"),
                             ("GPL-3.0.txt", ROOT / "LICENSE"),
                             ("pcrecomp-license.txt", port.LIFTER / "reference/pcrecomp/LICENSE"),
                             ("mojoshader-license.txt", port.HOST / "reference/mojoshader/LICENSE.txt"),
                             ("x87-attribution.md", port.HOST / "reference/homm5/x87-attribution/README.md"),
                             ("fsr1-license.txt", port.HOST / "reference/fsr1/FSR1-MIT.txt")):
            if source.is_file():
                shutil.copy2(source, assets / name)
        native_licenses = assets / "native-licenses"
        native_licenses.mkdir()
        for source in licenses:
            title = FOLDER_LICENSE_TITLES.get((source.parent.name, source.name))
            if not title:
                title = LICENSE_TITLES.get(source.name, source.name)
            target = native_licenses / title
            if target.exists():
                parser.error(f"Two native licenses would share the name {target.name}")
            shutil.copy2(source, target)
        # The launcher: its sources in this game's package, the manifest with its markers expanded,
        # assets/launcher (port.json, build.json) and the icons of android/app/res.
        if LAUNCHER is None:
            parser.error("The launcher base is missing: add it as ext/android-port-launcher (git subtree) or beside the project")
        sys.path.insert(0, str(LAUNCHER / "tools"))
        import launcher as port_launcher
        import re
        manifest_text = (ROOT / "android/app/AndroidManifest.xml").read_text(encoding="utf-8")
        name = release_version(manifest_text, args.version)
        manifest_text = re.sub(r'android:versionCode="\d+"', f'android:versionCode="{version_code(name)}"', manifest_text)
        manifest_text = re.sub(r'android:versionName="[^"]*"', f'android:versionName="{name}"', manifest_text)
        versioned = stage / "AndroidManifest.xml"
        versioned.write_text(manifest_text, encoding="utf-8")
        print(f"version {name} (versionCode {version_code(name)})", flush=True)
        prepared = port_launcher.prepare(ROOT / "android/port.json", versioned, stage / "launcher")
        shutil.copytree(Path(prepared["assets"]) / "launcher", assets / "launcher")
        # The launcher's Vulkan driver check (process :probe) behind the DXVK modes.
        probe = port_launcher.build_probe(stage / "probe", prepared["package"]) if prepared["probe"] else None
        resources = stage / "resources.zip"
        res = stage / "res"
        shutil.copytree(ROOT / "android/app/res", res)
        hooks = game_hooks()
        if hooks is not None and hasattr(hooks, "resources"):
            hooks.resources(res)
        run(tools / "aapt2.exe", "compile", "--dir", res, "-o", resources)
        run(tools / "aapt2.exe", "link", "-I", android, "--manifest", prepared["manifest"],
            "-A", assets, resources, "-o", stage / "base.apk")
        # The game's Java, the shared app classes (android-port-app, when the game holds it) and the launcher.
        sources = sorted((ROOT / "android/app/src").rglob("*.java")) + sorted((port.APP / "src").rglob("*.java"))
        sources += [Path(p) for p in prepared["sources"]]
        run(java / "javac.exe", "--release", "8", "-encoding", "UTF-8", "-cp", android, "-d", classes, *sources)
        run(java / "java.exe", "-cp", tools / "lib/d8.jar", "com.android.tools.r8.D8",
            "--lib", android, "--min-api", "30", "--output", dex, *sorted(classes.rglob("*.class")))
        unsigned = stage / "unsigned.apk"
        shutil.copy2(stage / "base.apk", unsigned)
        with zipfile.ZipFile(unsigned, "a", zipfile.ZIP_DEFLATED) as apk:
            apk.write(dex / "classes.dex", "classes.dex")
            apk.write(packaged_library, "lib/arm64-v8a/" + port.LIBRARY_FILE)
            for name, source in sorted(runtime.items()):
                apk.write(source, "lib/arm64-v8a/" + name)
            if probe is not None:
                apk.write(probe, "lib/arm64-v8a/" + probe.name)
            probe_sha = hashlib.sha256(probe.read_bytes()).hexdigest() if probe is not None else None
        run(tools / "zipalign.exe", "-f", "-P", "16", "4", unsigned, stage / "aligned.apk")
        run(java / "java.exe", "-jar", signer, "sign", *sign, "--out", out, stage / "aligned.apk")
        run(java / "java.exe", "-jar", signer, "verify", "--verbose", out)
        run(tools / "zipalign.exe", "-c", "-P", "16", "4", out)
    if any(sha(path) != digest for path, digest in pinned.items()):
        raise ValueError("Native dependencies changed during APK packaging")
    receipt = {"apk": str(out), "sha256": hashlib.sha256(out.read_bytes()).hexdigest(),
               "library": str(library), "library_sha256": hashlib.sha256(data).hexdigest(),
               "packaged_library_sha256": packaged_library_sha,
               "library_bytes": len(data), "packaged_library_bytes": packaged_library_size,
               "strip_tool_sha256": sha(strip),
               "package": port.manifest_package(), "native_dependencies": native_pins,
               "signer_certificate_sha256": certificate_sha or "debug keystore build/android/debug.keystore",
               "renderers": [m["id"] for m in port.port_spec().get("renderers", {}).get("modes", [])],
               "audio": "OpenAL Soft / Oboe AAudio",
               "launcher": {"package": prepared["package"], "commit": port_launcher.git_commit(LAUNCHER),
                            "probe_sha256": probe_sha},
               "gameplay": "NOT YET VERIFIED"}
    out.with_suffix(".json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(json.dumps(receipt, indent=2))


if __name__ == "__main__":
    main()
