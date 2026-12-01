"""Build one on-device host test of tests/ (a C file that #includes a production source) for ARM64.

The test is linked with every object of the current lib<library>.so build except the production sources it
includes itself (it wins duplicate definitions: its objects come first), so the rest of the host runtime and the lifted game
are the production ones. Objects come from <--objects> (default: the build/<task>/obj cache).

usage: build_host_test.py tests/test_x.c --objects build/<task>/obj --output build/<task>/tests/test_x
"""
import sys
import argparse
import os
from pathlib import Path
import re
import subprocess
from build_android import WRAPS

sys.path.insert(0, str(Path(__file__).resolve().parent))
import port

ROOT = port.GAME   # the game repository (tools/port.py)
SDK = port.android_sdk()
NDK = port.android_ndk()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("test", type=Path)
    p.add_argument("--objects", type=Path, required=True)
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--define", action="append", default=[])
    p.add_argument("--exclude", action="append", default=[],
                   help="object stems left out too, e.g. android_main when the test stubs its symbols")
    a = p.parse_args()
    clang = NDK / "toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe"
    text = a.test.read_text(encoding="utf-8")
    included = {Path(m).name for m in re.findall(r'#include "\.\./(?:host|android/game)/([a-z0-9_]+\.c)"', text)}
    included |= {Path(m).name for m in re.findall(r'#include "\.\./reference/mojoshader/([a-z0-9_]+\.c)"', text)}
    skip = {Path(n).stem for n in included} | set(a.exclude)
    # Cached originals can coexist with rewritten units; use the production link's exact object list.
    link_inputs = a.objects.parent / "link.rsp"
    objects = [Path(line.strip().strip('"')) for line in link_inputs.read_text().splitlines() if line.strip()]
    objects = [o for o in objects if o.stem not in skip]
    flags = ["--target=aarch64-linux-android29", "-O1", "-g", "-fno-strict-aliasing", "-fwrapv", "-ffp-contract=off",
             "-DRECOMP_X87_WINDOW", "-Iext/android-win32-d3d9-host/runtime", "-Iext/android-win32-d3d9-host/host", "-Iext/android-port-native-libs/dxvk", "-Iext/android-port-native-libs/build/dxvk", "-Iandroid/game", "-Igenerated", "-Iext/android-win32-d3d9-host/reference/mojoshader",
             "-DPORT_ANDROID_APP", "-std=gnu11", "-w"] + ["-D" + d for d in a.define]
    a.output.parent.mkdir(parents=True, exist_ok=True)
    rsp = a.output.with_suffix(".rsp")
    rsp.write_text("\n".join('"' + o.as_posix() + '"' for o in objects))
    runtime = ROOT / "ext/android-port-native-libs/build/native-audio/runtime"
    cmd = [str(clang), *flags, str(a.test), "@" + str(rsp), "-o", str(a.output), "-Wl,-z,max-page-size=16384",
           "-Wl,--allow-multiple-definition", *["-Wl,--wrap=" + w for w in WRAPS], str(ROOT / "ext/android-port-native-libs/build/dxvk/libport_dxvk.a"), "-L" + str(runtime),
           str(ROOT / "ext/android-port-native-libs/build/vkd3d/libvkd3d_shader.a"), "-Wl,--exclude-libs,libvkd3d_shader.a",
           "-lc++_shared", "-lm", "-ldl", "-llog", "-landroid", "-lEGL", "-lGLESv3", "-laaudio", "-lz"]
    if "android_main" in skip:
        cmd.append("-Wl,--defsym=void_dxvk_native_window=0")   # the app entry's window for DXVK; never reached
    subprocess.run(cmd, cwd=ROOT, check=True)
    print(a.output)


if __name__ == "__main__":
    main()
