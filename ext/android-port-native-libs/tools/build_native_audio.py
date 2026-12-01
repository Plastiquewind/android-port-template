"""Build the ARM64 audio runtime from source: OpenAL Soft with its Oboe (AAudio) backend and EAX, and the NDK's
libc++_shared.so it links against. Sources come from tools/fetch_sources.py (build/src/openal-soft and
build/src/oboe, checked against dependencies-sources.json); this tool never downloads.

Outputs build/native-audio/runtime/{libopenal.so,libc++_shared.so}, the licenses the APK carries in
build/native-audio/licenses, and build/native-audio/build-receipt.json, which android-port-build's tools/build_android.py pins.
"""
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

import toolchain as local_paths

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "dependencies-audio.json"
BUILD = ROOT / "build/native-audio"
SRC = ROOT / "build/src"


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))
    sources = json.loads((ROOT / "dependencies-sources.json").read_text(encoding="utf-8"))["archives"]
    for name in ("openal-soft", "oboe"):
        stamp = SRC / name / ".fetched-sha256"
        if not stamp.is_file() or stamp.read_text().strip() != sources[name]["sha256"]:
            raise SystemExit(f"{name} sources missing or not the pinned archive: run python tools/fetch_sources.py")
    sdk = local_paths.android_sdk()
    ndk = sdk / "ndk" / manifest["android_ndk_version"]
    llvm = ndk / "toolchains/llvm/prebuilt/windows-x86_64"
    ninja = local_paths.ninja()
    cmake = next(iter(sorted((sdk / "cmake").glob("*/bin/cmake.exe"))), None)
    if cmake is None:
        raise SystemExit("No CMake: install the SDK's CMake package")
    build = BUILD / "cmake"
    prefix = f"-ffile-prefix-map={SRC.as_posix()}=src -ffile-prefix-map={build.as_posix()}=build"
    options = [f"-D{key}={value}" for key, value in manifest["cmake_options"].items()]
    subprocess.run([str(cmake), "-S", str(SRC / "openal-soft"), "-B", str(build), "-G", "Ninja",
                    f"-DCMAKE_MAKE_PROGRAM={ninja}",
                    f"-DCMAKE_TOOLCHAIN_FILE={ndk / 'build/cmake/android.toolchain.cmake'}",
                    "-DANDROID_ABI=arm64-v8a", f"-DANDROID_PLATFORM=android-{manifest['android_api']}",
                    "-DANDROID_STL=c++_shared", "-DCMAKE_BUILD_TYPE=Release",
                    f"-DOBOE_SOURCE={(SRC / 'oboe').as_posix()}", f"-DCMAKE_C_FLAGS={prefix}", f"-DCMAKE_CXX_FLAGS={prefix}",
                    "-DCMAKE_SHARED_LINKER_FLAGS=-Wl,-z,max-page-size=16384", *options], check=True)
    subprocess.run([str(ninja), "-C", str(build), "OpenAL"], check=True)
    config = (build / "config_backends.h").read_text() + (build / "config_simd.h").read_text()
    if "#define HAVE_OBOE 1" not in config or "#define HAVE_NEON 1" not in config:
        raise SystemExit("OpenAL Soft was configured without Oboe or NEON")
    runtime = BUILD / "runtime"
    runtime.mkdir(parents=True, exist_ok=True)
    subprocess.run([str(llvm / "bin/llvm-strip.exe"), "--strip-unneeded", "-o", str(runtime / "libopenal.so"),
                    str(build / "libopenal.so")], check=True)
    shutil.copyfile(llvm / "sysroot/usr/lib/aarch64-linux-android/libc++_shared.so", runtime / "libc++_shared.so")
    exports = subprocess.run([str(llvm / "bin/llvm-readelf.exe"), "--dyn-syms", "--wide", str(runtime / "libopenal.so")],
                             capture_output=True, text=True, check=True).stdout
    for symbol in ("alcOpenDevice", "alcDevicePauseSOFT", "alBufferData", "alGetProcAddress"):
        if symbol not in exports:
            raise SystemExit("libopenal.so lacks " + symbol)
    licenses = BUILD / "licenses"
    if licenses.exists():
        shutil.rmtree(licenses)
    licenses.mkdir(parents=True)
    for name, source in {"OpenAL-COPYING.txt": SRC / "openal-soft/COPYING",
                         "OpenAL-PFFFT-LICENSE.txt": SRC / "openal-soft/LICENSE-pffft",
                         "fmt-LICENSE.txt": next(iter(sorted(SRC.glob("openal-soft/fmt-*/LICENSE")))),
                         "GSL-LICENSE.txt": SRC / "openal-soft/gsl/LICENSE",
                         "Oboe-LICENSE.txt": SRC / "oboe/LICENSE",
                         "LLVM-NDK-NOTICE.txt": llvm / "NOTICE"}.items():
        shutil.copyfile(source, licenses / name)
    (licenses / "SOURCE-PROVENANCE.txt").write_text(
        "".join(f"{sources[name]['note']}\n{sources[name]['url']} (sha256 {sources[name]['sha256']})\n"
                for name in ("openal-soft", "oboe")) +
        "Built from these unmodified sources by tools/build_native_audio.py with the CMake options recorded in "
        "dependencies-audio.json.\n", encoding="utf-8")
    receipt = {"timestamp_utc": datetime.now(timezone.utc).isoformat(), "mode": "source",
               "manifest_sha256": sha(MANIFEST), "tool_sha256": sha(Path(__file__)),
               "sources": {name: sources[name]["sha256"] for name in ("openal-soft", "oboe")},
               "runtime": {p.name: sha(p) for p in sorted(runtime.iterdir()) if p.is_file()},
               "licenses": {p.name: sha(p) for p in sorted(licenses.iterdir())}}
    (BUILD / "build-receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(json.dumps(receipt, indent=2))


if __name__ == "__main__":
    main()
