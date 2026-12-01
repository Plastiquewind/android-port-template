# android-port-build

The build tools of an Android ARM64 port of a statically recompiled PC game: they compile the lifted C, the game
layer and the Win32 host into the game's native library, package it with the shared native libraries, the launcher
and the game's Java into a signed APK, and measure and profile it on a device. They hold nothing about any game:
each game describes itself in its own repository, and these tools find it there.

It is one of the repositories a port is assembled from, each held in the game's repository as a git subtree:

| Repository | Role |
| --- | --- |
| [android-win32-d3d9-host](https://github.com/Plastiquewind/android-win32-d3d9-host) | The Win32 / Direct3D 9 host the lifted code calls |
| [android-port-native-libs](https://github.com/Plastiquewind/android-port-native-libs) | DXVK with the bridge, Turnip, vkd3d-shader, OpenAL Soft |
| [x86-recomp-lifter](https://github.com/Plastiquewind/x86-recomp-lifter) | The x86-to-C lift and the passes over the lifted code |
| [android-port-launcher](https://github.com/Plastiquewind/android-port-launcher) | The launcher |
| [android-port-app](https://github.com/Plastiquewind/android-port-app) | Shared Java of the game's activity |
| android-port-build | These tools |

## The game repository

`tools/port.py` finds the game repository (`PORT_GAME_ROOT`, else the one that holds this repository as
`ext/android-port-build`) and reads it:

| Path | What |
| --- | --- |
| `android/game/build.json` | `library` (the native library: `lib<library>.so`), `apk` (its file name), `edition`, `wraps`, `same_unit_wraps`, `optnone_lines`, `optnone_default`, `x87_slot_modules` |
| `android/game/` | The game layer: `port_game.h` and its C files, built with the host |
| `android/app/` | The manifest (its package), the game's Java and resources |
| `android/port.json` | The launcher's description (its `app.logTag`, renderers) |
| `config/modules.json`, `generated/` | The lifted modules and their C |
| `tools/game_build.py` | Optional: `resources(res)` adds generated resources (an icon from the installed game, artwork) |
| `local.json` | This machine (gitignored): `android_sdk`, `java_home`, `keystore`, `key_alias`, `keystore_password_file` |

## Tools

| Tool | What |
| --- | --- |
| `tools/build_android.py` | Compiles `generated/`, the game layer, the host, MojoShader and dlmalloc for ARM64 with the NDK, applying the lifter's call protocol and x87 plans, and links `build/android/lib<library>.so` (`--shared`) or a command-line executable. Objects are cached by content. |
| `tools/build_apk.py` | Builds the library (unless `--library`), the launcher (sources in the game's package, manifest markers, the Vulkan probe), the game's and the shared Java, the resources, and signs `build/apk/<apk>`. The version comes from a `v*` tag on HEAD (`--version` otherwise), and the versionCode from the version, so every later release installs over an earlier one. |
| `tools/build_host_test.py` | Links one host C fixture with the objects of the current build, for a device |
| `tools/make_pe_tables.py` | Writes the game layer's `pe_tables.inc` (the lifted images linked into the library) |
| `tools/shader_pairs.py` | Writes the game layer's `shader_pairs.c` from shader pairs recorded on devices |
| `tools/measure_frames.py` | Frame timing of a running game from SurfaceFlinger, with the game's own DXVK counters |
| `tools/profile_cpu.py`, `tools/gl_share.py` | simpleperf samples of a running game with matching symbols; the GL share of its game thread |
| `tools/gpu_passes.py` | GPU time per render pass from Turnip's `MESA_GPU_TRACES` |
| `tools/test_openal.py` | The host's OpenAL path with the real EAX and AAudio output on a device |
| `tools/pad.sh` | Held gamepad presses over adb and a screenshot |

```powershell
python ext/android-port-build/tools/build_apk.py                 # build/apk/<apk>
python ext/android-port-build/tools/build_android.py --shared    # build/android/lib<library>.so only
```

### Release signing

An update installs only over an APK signed with the same key, so every release must use the same keystore:

```powershell
$env:PORT_KEYSTORE = "keys\release.jks"                      # or "keystore" in local.json
$env:PORT_KEY_ALIAS = "release"                              # or "key_alias"
$env:PORT_KEYSTORE_PASSWORD_FILE = "keys\release.password"   # or "keystore_password_file"; or PORT_KEYSTORE_PASSWORD
```

Without a keystore the APK is signed with a local debug key (`build/android/debug.keystore`).

## Requirements

Windows x64, Python 3.11+ with `pefile`, `capstone` and `pyelftools`, the Android SDK (build-tools 36.0.0, platform
android-37.0, NDK 27.2.12479018), a JDK 17 or newer.

## Tests

```powershell
python -m unittest tests.test_native_bundle tests.test_native_same_unit_calls tests.test_measure_frames
```

## License

GPL-3.0-or-later (`LICENSE`). The tools come from phys-winner's static-recompilation ports by way of the
[Batman: Arkham City Android port](https://github.com/Plastiquewind/BatmanArkhamCityRecomp).
