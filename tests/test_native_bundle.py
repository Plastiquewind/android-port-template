"""Exercise the real packager boundary with tiny pinned ELF fixtures."""
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import build_android


class NativeBundleTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.addCleanup(patch.stopall)
        patch.object(build_android, "ROOT", self.root).start()
        patch.object(build_android, "NATIVE", self.root / "ext/android-port-native-libs").start()
        elf = bytearray(20)
        elf[:6] = b"\x7fELF\x02\x01"
        elf[16:20] = b"\x03\x00\xb7\x00"
        self.elf = bytes(elf)
        self.write("ext/android-port-native-libs/dependencies-audio.json", b"{}")
        self.write("ext/android-port-native-libs/tools/build_native_audio.py", b"audio tool")
        self.write("ext/android-port-native-libs/tools/build_dxvk.py", b"dxvk tool")
        self.write("ext/android-port-native-libs/dxvk/wsi_android.cpp", b"android window")
        self.write("ext/android-port-native-libs/dxvk/bridge.cpp", b"typed native adapter")
        self.write("ext/android-port-native-libs/tools/generate_dxvk_bridge.py", b"typed slot generator")
        self.write("ext/android-port-native-libs/build/dxvk/guest_methods.inc", b"guest thunks")
        self.audio = {
            "manifest_sha256": self.digest("ext/android-port-native-libs/dependencies-audio.json"),
            "tool_sha256": self.digest("ext/android-port-native-libs/tools/build_native_audio.py"),
            "runtime": {}, "licenses": {}
        }
        self.dxvk = {
            "build_tool_sha256": self.digest("ext/android-port-native-libs/tools/build_dxvk.py"),
            "wsi_sha256": self.digest("ext/android-port-native-libs/dxvk/wsi_android.cpp"),
            "outputs": []
        }
        for name in ("libopenal.so", "libc++_shared.so"):
            path = "ext/android-port-native-libs/build/native-audio/runtime/" + name
            self.write(path, self.elf)
            self.audio["runtime"][name] = self.digest(path)
        for name in ("libdxvk_d3d9.so", "libc++_shared.so", "libport_dxvk.a"):
            path = "ext/android-port-native-libs/build/dxvk/" + name
            self.write(path, self.elf if name.endswith(".so") else b"!<arch>\n")
            self.dxvk["outputs"].append({"path": path[len("ext/android-port-native-libs/"):], "sha256": self.digest(path)})
        self.write("ext/android-port-native-libs/build/native-audio/licenses/OpenAL-COPYING.txt", b"audio license")
        self.audio["licenses"]["OpenAL-COPYING.txt"] = self.digest("ext/android-port-native-libs/build/native-audio/licenses/OpenAL-COPYING.txt")
        self.write("ext/android-port-native-libs/reference/dxvk/LICENSE", b"dxvk license")
        self.write("ext/android-port-native-libs/reference/dxvk/include/native/directx/COPYING.MinGW-w64.txt", b"headers license")
        self.write("ext/android-port-native-libs/tools/build_turnip.py", b"turnip tool")
        self.write("ext/android-port-native-libs/dependencies-turnip.json", b"turnip inputs")
        self.write("ext/android-port-native-libs/dxvk/turnip.inc", b"custom vulkan loader")
        self.write("ext/android-port-native-libs/dxvk/query_wait.inc", b"pending query wait policy")
        self.turnip = {"build_tool_sha256": self.digest("ext/android-port-native-libs/tools/build_turnip.py"),
                       "input_pins_sha256": self.digest("ext/android-port-native-libs/dependencies-turnip.json"),
                       "outputs": [], "licenses": []}
        for name in ("libadrenotools.so", "libhook_impl.so", "libmain_hook.so", "libfile_redirect_hook.so", "libgsl_alloc_hook.so", "libport_turnip.so"):
            path = "ext/android-port-native-libs/build/turnip-runtime/runtime/" + name
            self.write(path, self.elf)
            self.turnip["outputs"].append({"path": path[len("ext/android-port-native-libs/"):], "sha256": self.digest(path)})
        for name in ("adrenotools.txt", "linkernsbypass.txt", "Turnip.txt"):
            path = "ext/android-port-native-libs/build/turnip-runtime/runtime/licenses/" + name
            self.write(path, b"custom driver license")
            self.turnip["licenses"].append({"path": path[len("ext/android-port-native-libs/"):], "sha256": self.digest(path)})
        # vkd3d-shader, the device's HLSL compiler, is a static library linked into the game's library.
        self.write("ext/android-port-native-libs/tools/build_vkd3d.py", b"vkd3d tool")
        self.write("ext/android-port-native-libs/dependencies-vkd3d.json", b"{}")
        self.write("ext/android-port-native-libs/build/vkd3d/libvkd3d_shader.a", b"!<arch>" + bytes([10]))
        self.write("ext/android-port-native-libs/reference/vkd3d/COPYING", b"vkd3d license")
        self.vkd3d = {"tool_sha256": self.digest("ext/android-port-native-libs/tools/build_vkd3d.py"),
                      "manifest_sha256": self.digest("ext/android-port-native-libs/dependencies-vkd3d.json"),
                      "library": "build/vkd3d/libvkd3d_shader.a", "sha256": self.digest("ext/android-port-native-libs/build/vkd3d/libvkd3d_shader.a"),
                      "headers": {}, "licenses": ["reference/vkd3d/COPYING"]}
        self.receipts()

    def write(self, name, data):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)

    def digest(self, name):
        return hashlib.sha256((self.root / name).read_bytes()).hexdigest()

    def receipts(self):
        for name, value in (("native-audio", self.audio), ("dxvk", self.dxvk), ("turnip-runtime", self.turnip)):
            self.write(f"ext/android-port-native-libs/build/{name}/build-receipt.json", json.dumps(value).encode())
        self.write("ext/android-port-native-libs/build/vkd3d/receipt.json", json.dumps(self.vkd3d).encode())

    def test_complete_bundle_deduplicates_identical_cpp_runtime(self):
        runtime, pins, licenses = build_android.native_dependencies()
        self.assertEqual(set(runtime), {"libopenal.so", "libc++_shared.so", "libdxvk_d3d9.so", "libadrenotools.so", "libhook_impl.so", "libmain_hook.so", "libfile_redirect_hook.so", "libgsl_alloc_hook.so", "libport_turnip.so"})
        self.assertIn(self.root / "ext/android-port-native-libs/build/dxvk/libport_dxvk.a", pins)
        self.assertIn(self.root / "ext/android-port-native-libs/build/vkd3d/libvkd3d_shader.a", pins)
        self.assertEqual(len(licenses), 7)

    def test_modified_turnip_driver_is_rejected(self):
        self.write("ext/android-port-native-libs/build/turnip-runtime/runtime/libport_turnip.so", self.elf + b"changed")
        with self.assertRaisesRegex(ValueError, "hash mismatch"):
            build_android.native_dependencies()

    def test_modified_runtime_is_rejected(self):
        self.write("ext/android-port-native-libs/build/native-audio/runtime/libopenal.so", self.elf + b"changed")
        with self.assertRaisesRegex(ValueError, "hash mismatch"):
            build_android.native_dependencies()

    def test_conflicting_cpp_runtimes_are_rejected_even_with_valid_individual_pins(self):
        path = "ext/android-port-native-libs/build/dxvk/libc++_shared.so"
        self.write(path, self.elf + b"different valid DSO")
        self.dxvk["outputs"][1]["sha256"] = self.digest(path)
        self.receipts()
        with self.assertRaisesRegex(ValueError, "Conflicting native runtime"):
            build_android.native_dependencies()

    def test_wrong_architecture_is_rejected(self):
        path = "ext/android-port-native-libs/build/dxvk/libdxvk_d3d9.so"
        self.write(path, self.elf[:18] + b"\x3e\x00")
        self.dxvk["outputs"][0]["sha256"] = self.digest(path)
        self.receipts()
        with self.assertRaisesRegex(ValueError, "AArch64 ELF64"):
            build_android.native_dependencies()

    def test_missing_com_adapter_is_rejected(self):
        self.dxvk["outputs"].pop()
        self.receipts()
        with self.assertRaisesRegex(ValueError, "lacks"):
            build_android.native_dependencies()


if __name__ == "__main__":
    unittest.main()
