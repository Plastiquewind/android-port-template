"""Build this port's APK with no lifted game yet: the toolchain, the shared repositories, the game layer, the app and
the launcher all have to work before the first lift does.

It writes a stand-in for the lifted code (build/host-smoke: an empty dispatch table and module list), builds the
native library from it with android-port-build, and packages the APK. The first run fetches and builds the pinned
native libraries (DXVK, Mesa Turnip, vkd3d-shader, OpenAL Soft): a few hundred MB and about half an hour.

  python tools/check_toolchain.py            -> build/apk/<apk from android/game/build.json>

The APK installs and its launcher opens; Play has no game to run until the real lift replaces the stand-in.
"""
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
BUILD_TOOLS = ROOT / "ext/android-port-build/tools"


def main():
    smoke = ROOT / "build/host-smoke"
    smoke.mkdir(parents=True, exist_ok=True)
    (smoke / "modules.inc").write_text("/* No lifted modules yet (tools/check_toolchain.py). */\n", encoding="utf-8")
    (smoke / "dispatch.c").write_text('#include "recomp_types.h"\n'
                                      "/* No lifted functions yet (tools/check_toolchain.py). */\n"
                                      "const recomp_dispatch_entry_t recomp_dispatch_table[] = {{0, 0}};\n"
                                      "const uint32_t recomp_dispatch_count = 0;\n", encoding="utf-8")
    sys.path.insert(0, str(BUILD_TOOLS))
    import port
    library = ROOT / "build/android" / port.LIBRARY_FILE
    for command in ([sys.executable, BUILD_TOOLS / "build_android.py", "--generated", smoke, "--shared", "--output", library],
                    [sys.executable, BUILD_TOOLS / "build_apk.py", "--library", library]):
        subprocess.run([str(part) for part in command], cwd=ROOT, check=True)


if __name__ == "__main__":
    main()
