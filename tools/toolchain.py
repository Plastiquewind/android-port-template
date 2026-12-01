"""Where this machine keeps the build tools the native builds need, so the repository holds no absolute paths.

Each lookup takes, in order: an environment variable, then local.json (gitignored) of the game repository that holds
this one as ext/android-port-native-libs (PORT_GAME_ROOT names another), then this repository's own local.json, then
the usual places.

- android_sdk(): ANDROID_SDK_ROOT / ANDROID_HOME / "android_sdk"; else %LOCALAPPDATA%/Android/Sdk.
- ninja():       NINJA / "ninja"; else ninja on PATH; else the newest one of the SDK's CMake packages.
- git_usr_bin(): Git for Windows' usr/bin (sh, sed and the other POSIX tools meson's scripts call).
"""
import json
import os
import re
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
GAME = Path(os.environ.get("PORT_GAME_ROOT") or ROOT.parents[1])


def _setting(env, key):
    value = os.environ.get(env)
    if value:
        return Path(value).expanduser()
    for base in (GAME, ROOT):
        path = base / "local.json"
        if not path.is_file():
            continue
        try:
            found = json.loads(path.read_text(encoding="utf-8")).get(key)
        except ValueError as error:
            raise SystemExit(f"{path}: {error}")
        if found:
            found = Path(found).expanduser()
            return found if found.is_absolute() else base / found
    return None


def git_usr_bin():
    """Git for Windows' usr/bin; empty when not found."""
    git = shutil.which("git")
    if not git:
        return ""
    for parent in Path(git).resolve().parents:
        if (parent / "usr" / "bin").is_dir():
            return str(parent / "usr" / "bin")
    return ""


def android_sdk():
    for key in ("ANDROID_SDK_ROOT", "ANDROID_HOME"):
        if os.environ.get(key):
            return Path(os.environ[key])
    return _setting("ANDROID_SDK", "android_sdk") or Path(os.environ.get("LOCALAPPDATA", Path.home())) / "Android" / "Sdk"


def ninja():
    path = _setting("NINJA", "ninja")
    if path:
        return path
    found = shutil.which("ninja")
    if found:
        return Path(found)
    versions = sorted((android_sdk() / "cmake").glob("*/bin/ninja.exe"),
                      key=lambda p: [int(x) for x in re.findall(r"\d+", p.parent.parent.name)])
    if versions:
        return versions[-1]
    raise SystemExit("No ninja: install the SDK's CMake package, or set NINJA or ninja in local.json")
