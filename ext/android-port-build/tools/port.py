"""The game repository these tools build, and where its parts and this machine's tools are.

The game repository is PORT_GAME_ROOT, else the one that holds this repository as ext/android-port-build. It holds:

  android/game/build.json   what the build needs to know about the game (below)
  android/game/             the game layer (port_game.h and its C files), built with the host
  android/app/              the game's activity, manifest (its package) and resources
  android/port.json         the launcher's description of the port (its log tag, renderers)
  config/modules.json       the lifted modules
  generated/                the lifted C
  ext/<shared repository>   android-win32-d3d9-host, android-port-native-libs, x86-recomp-lifter,
                            android-port-launcher, android-port-app (git subtrees)
  tools/game_build.py       optional hooks of the APK build (resources(res) adds generated resources)
  local.json                this machine's settings (gitignored): android_sdk, java_home, keystore, ...

android/game/build.json:

  library          the native library's name: lib<library>.so (required)
  apk              the APK's file name under build/apk/ (default <library>.apk)
  edition          the tag the lifter's summaries and plans carry
  wraps            {lifted name: note} the game layer wraps (--wrap)
  same_unit_wraps  those of the wraps whose callers may share a translation unit with the body
  optnone_lines    {module: lines}: lifted bodies longer than this compile without optimisation
  optnone_default  the same for other modules (12000)
  x87_slot_modules lifted modules whose x87 stack goes into C locals (tools of x86-recomp-lifter)
"""
import json
import os
from pathlib import Path
import re
import shutil

ROOT = Path(__file__).resolve().parents[1]
GAME = Path(os.environ.get("PORT_GAME_ROOT") or ROOT.parents[1]).resolve()

HOST = GAME / "ext/android-win32-d3d9-host"
NATIVE = GAME / "ext/android-port-native-libs"
LIFTER = GAME / "ext/x86-recomp-lifter"
APP = GAME / "ext/android-port-app"
# The launcher: PORT_LAUNCHER, else ext/android-port-launcher, else a checkout beside the game repository.
LAUNCHER = next((path for path in (Path(os.environ["PORT_LAUNCHER"]) if os.environ.get("PORT_LAUNCHER") else None,
                                   GAME / "ext/android-port-launcher", GAME.parent / "android-port-launcher")
                 if path is not None and (path / "tools/launcher.py").is_file()), None)


def _json(path, default=None):
    if not path.is_file():
        if default is not None:
            return default
        raise SystemExit(f"Missing {path}")
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except ValueError as error:
        raise SystemExit(f"{path}: {error}")


BUILD = _json(GAME / "android/game/build.json")
if not re.fullmatch(r"[a-z][a-z0-9_]*", BUILD.get("library", "")):
    raise SystemExit("android/game/build.json: \"library\" must name the native library ([a-z][a-z0-9_]*)")
LIBRARY = BUILD["library"]                       # lib<LIBRARY>.so
LIBRARY_FILE = f"lib{LIBRARY}.so"
APK_NAME = BUILD.get("apk", LIBRARY + ".apk")


def manifest_package():
    text = (GAME / "android/app/AndroidManifest.xml").read_text(encoding="utf-8")
    found = re.search(r'<manifest\b[^>]*\bpackage="([^"]+)"', text)
    if not found:
        raise SystemExit("android/app/AndroidManifest.xml has no package attribute")
    return found[1]


def port_spec():
    return _json(GAME / "android/port.json")


def log_tag():
    """The game's logcat tag (port.json app.logTag)."""
    return port_spec().get("app", {}).get("logTag", LIBRARY)


# ------------------------------------------------------------------ this machine
def local():
    """The game repository's local.json (empty without the file)."""
    return _json(GAME / "local.json", {})


def setting(env, key):
    """A path from the environment variable env, else local.json's key (relative to the game repository)."""
    value = os.environ.get(env) or local().get(key)
    if not value:
        return None
    path = Path(value).expanduser()
    return path if path.is_absolute() else GAME / path


def android_sdk():
    for key in ("ANDROID_SDK_ROOT", "ANDROID_HOME"):
        if os.environ.get(key):
            return Path(os.environ[key])
    return setting("ANDROID_SDK", "android_sdk") or Path(os.environ.get("LOCALAPPDATA", Path.home())) / "Android" / "Sdk"


NDK_VERSION = "27.2.12479018"


def android_ndk():
    if os.environ.get("ANDROID_NDK_HOME"):
        return Path(os.environ["ANDROID_NDK_HOME"])
    return android_sdk() / "ndk" / NDK_VERSION


def llvm_bin():
    return android_ndk() / "toolchains/llvm/prebuilt/windows-x86_64/bin"


def build_tools():
    return android_sdk() / "build-tools/36.0.0"


def android_jar():
    """android-37.0's android.jar, else the newest installed platform's."""
    jar = android_sdk() / "platforms/android-37.0/android.jar"
    if jar.is_file():
        return jar
    return max((android_sdk() / "platforms").glob("android-*/android.jar"),
               key=lambda p: tuple(int(x) for x in p.parent.name[8:].replace("-ext", ".").split(".") if x.isdigit()))


def java_bin():
    home = setting("JAVA_HOME", "java_home")
    if home:
        return home / "bin"
    java = shutil.which("java")
    if java:
        return Path(java).resolve().parent
    raise SystemExit("No JDK: set JAVA_HOME or java_home in local.json")


def adb():
    found = android_sdk() / "platform-tools/adb.exe"
    return found if found.is_file() else Path(shutil.which("adb") or "adb")
