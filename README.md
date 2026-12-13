# android-port-template

A starting point for an Android ARM64 port of a 32-bit Windows Direct3D 9 game by static recompilation: the game's
x86 code is lifted to C, compiled for ARM64 together with a Win32 / Direct3D 9 host, and packaged with a launcher
into an APK. No x86 emulator runs on the phone. The player supplies their own copy of the game.

This repository holds the game-specific skeleton. Everything shared lives in six repositories, held here under
`ext/` as git submodules (clone with `--recursive`, or run `git submodule update --init` after cloning):

| Folder | Repository | Role |
| --- | --- | --- |
| `ext/android-win32-d3d9-host` | [android-win32-d3d9-host](https://github.com/Plastiquewind/android-win32-d3d9-host) | The Win32 / Direct3D 9 host the lifted code calls |
| `ext/android-port-native-libs` | [android-port-native-libs](https://github.com/Plastiquewind/android-port-native-libs) | DXVK with its Android WSI and bridge, Mesa Turnip, vkd3d-shader, OpenAL Soft (built from pinned sources) |
| `ext/x86-recomp-lifter` | [x86-recomp-lifter](https://github.com/Plastiquewind/x86-recomp-lifter) | The x86-to-C lift and the passes over the lifted code |
| `ext/android-port-launcher` | [android-port-launcher](https://github.com/Plastiquewind/android-port-launcher) | The launcher (game files, renderer choice, options, updates) |
| `ext/android-port-app` | [android-port-app](https://github.com/Plastiquewind/android-port-app) | Shared Java for the game's activity |
| `ext/android-port-build` | [android-port-build](https://github.com/Plastiquewind/android-port-build) | The build, packaging and device tools |

[android-port-devkit](https://github.com/Plastiquewind/android-port-devkit) holds the architecture and the pitfalls
shared by every port, and a Claude Code plugin with skills for the whole workflow (starting a port, analysis and
lift, the device loop, crash triage, re-lifting, Win32 shims, profiling, releases):

```
/plugin marketplace add Plastiquewind/android-port-devkit
/plugin install android-port-devkit@android-port-devkit
```

The [Batman: Arkham City Android port](https://github.com/Plastiquewind/BatmanArkhamCityRecomp) is a complete port
built this way: look there for a full game activity, touch controls, a lift driver, Steam emulation and a game
layer with hooks.

## What is here

| Path | What |
| --- | --- |
| `android/game/` | The game layer: `port_game.h` (paths, executable, log names, Java package, Steam app id), `game.c` (tables and hooks), `build.json` (library and APK names, wraps, optimisation lists), `pe_tables.inc` (generated after the lift) |
| `android/app/` | The manifest, placeholder icons, and a minimal `GameActivity` (surface, start, status, keys, FPS overlay), `PortConfig` and `PortCrypto` (Win32 protected data) |
| `android/port.json` | The launcher's description of the port |
| `config/modules.json` | The modules to lift (empty until you add them) |
| `tools/check_toolchain.py` | Builds the APK with no game lifted yet |
| `.github/workflows/update-manifest.yml` | Builds `update.json` for the launcher's update checks on every release |

## Starting a port

1. **Create the repository** from this template ("Use this template" on GitHub) as a **private** one and clone it.
   Keep it private until the first playable Android version, and delete this README in it (it guides the template,
   not the port). The port's own README, the issue forms and the issue workflows come when it goes public (the
   devkit's `go-public` skill). The port's README says near its top that it is the original Android port of the
   game and that its official builds are published only on its Releases page, so players can tell it from forks.
2. **Name it.** Replace `com.example.port` (the manifest, the Java folder `android/app/src/com/example/port`,
   `port_game.h`'s `PORT_JAVA_PACKAGE` and `PORT_JNI`, `port.json`'s `activity`), the library and APK names
   (`build.json`, `PortConfig.LIBRARY`), the TODOs of `port_game.h`, `PortConfig.java` and `port.json`,
   and `OWNER/NAME` in the comment of `.github/workflows/update-manifest.yml`.
   `PortCrypto`'s key alias and magic values become part of what the game stores: fix them before the first
   release and never change them afterwards.
3. **Set up this machine:** Windows x64, Python 3.11+ (`pip install pefile capstone unicorn pyelftools`), the
   Android SDK (build-tools 36.0.0, platform android-37.0, NDK 27.2.12479018, CMake), a JDK 17+, Git for Windows and
   the Vulkan SDK's `glslangValidator`. Copy `local.example.json` to `local.json` for anything not found on its own.
4. **Check the toolchain:** `python tools/check_toolchain.py`. The first run fetches and builds the native
   libraries (about half an hour); the APK it makes installs, and its launcher opens.
5. **Analyse and lift the game.** Find function starts in the executable and its DLLs with the lifter's analysis
   tools (`ext/x86-recomp-lifter/README.md`), list the modules in `config/modules.json` (name, file, sha256,
   base, exe), and lift them into `generated/` with a driver of your own around `lift_game.collect_functions` and
   `emit_functions` (the Arkham City port's `tools/lift_arkham.py` is one). Then
   `python ext/android-port-build/tools/make_pe_tables.py`.
6. **Fill in the game layer** (`ext/android-win32-d3d9-host/README.md`): registry values, DLL aliases, files to
   hide, text replacements, the frame and state hooks, wraps of game functions.
7. **Build and run:**

   ```powershell
   python ext/android-port-build/tools/build_apk.py
   adb install -r --no-incremental build/apk/game.apk
   ```

   The host logs to `userdata/<PORT_LOG_FILE>` in the app's external files and to logcat under `PORT_LOG_TAG`.
8. **Release:** tag `vMAJOR.MINOR[.PATCH][-dev|-alpha|-beta|-rc]`, build with the release key (`PORT_KEYSTORE`,
   see `ext/android-port-build/README.md`), publish a GitHub release with the APK, and set `app.github` in
   `port.json` for the launcher's update checks (`ext/android-port-launcher/docs/UPDATES.md`).

## Updating the shared repositories

Each submodule is pinned to one commit of its repository; the pin moves only when this repository commits it.

```powershell
git clone --recursive <url>                    # a fresh clone, with the shared repositories
git submodule update --init                    # an existing clone, after a pull that moved or added a pin
git submodule update --remote ext/<name>       # move one shared repository to its latest main
git add ext/<name>; git commit -m "ext/<name>: <what the new pin brings>"
```

A fix to shared code is made inside `ext/<name>`, which is a checkout of that repository: switch it to a branch
(`git -C ext/<name> switch main`), commit there, push it to that repository, then commit the new pin here. Push the
shared commit before the pin, or a clone of this repository cannot fetch what the pin names.

## License

GPL-3.0-or-later (`LICENSE`). The shared repositories and the components they build keep their own licenses and
notices; list them in the port's `THIRD_PARTY_NOTICES.md`, which the launcher shows. The original game's files
belong to their owners and are never part of the repository or the APK.
