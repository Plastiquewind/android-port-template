# android-port-launcher

A launcher template for Android ports of PC games: every port builds it into its own APK, and a game describes
itself in one file, `android/port.json`. Nothing in the launcher's code names a game.

What a player gets:

- **Game files** from a folder or a ZIP archive: copied, moved or unpacked into place, or played straight from a
  stored (uncompressed) ZIP. The system picker is used where it works, a built-in file browser where it does not
  (DocumentsUI disabled or missing).
- **Several distributions** (editions) of one game in one APK, each with its own files, renderers and Play button.
- **Renderer choice** (OpenGL ES, DXVK on the system Vulkan driver, DXVK on a bundled Turnip driver, or the player's
  own Turnip package), with a native Vulkan probe in a separate process and reasons in words when a mode is not
  available.
- **Options** on five pages (Game, Display & graphics, Controls, Diagnostics, About), cleanup of files the game
  does not use, texture conversion for GPUs without S3TC (through a game-provided backend).
- **Update checks** through the port's GitHub releases, passed on to the game, and the port's version and links.
- English, Russian, German and Polish. Target SDK 37, Java 8 language level, no Gradle, no AndroidX.

## How it works

The Java sources live in the template package `port.launcher`. At build time `tools/launcher.py` rewrites them into
the game's own package (`<application id>.launcher`), expands two markers in the game's manifest and writes
`port.json` and `build.json` into the APK's assets. The launcher hands everything to the game through the game
process's environment (`PORT_*`, see `native/port_env.h`), so the game's native code needs no JNI and does not
depend on the package name.

**Processes.** The launcher, its file browser and its background service run in `:launcher`, the Vulkan probe in
`:probe`, the game in its own process. The launcher finds the distributions' activities through `PackageManager`
without loading the game's classes, so the game's native libraries never load in `:launcher`. A normal game exit
returns to the launcher and ends the game process, so the next start is clean.

**Hand-over.** State lives in small property files under `files/launcher/`, written with fsync and rename under a
file lock, which both processes read the same way. The launcher records the start and opens the distribution's
activity; the game calls `Launch.attach()` before its native code starts.

| Class | Role |
|---|---|
| `LauncherActivity` | The screen: header with the version, pages, permissions, distributions, game files, background work, renderer, options, textures, storage, updates, About |
| `Spec` | `assets/launcher/port.json` and `build.json` |
| `Texts`, `Ui` | Strings in four languages and texts from `port.json`; the theme, cards, buttons, the Play button effect, edge-to-edge |
| `State`, `Storage` | Cross-process property files; all-files access, volumes, SAF document to path, permissions |
| `Pickers`, `FileBrowserActivity` | The system picker or the built-in browser |
| `Zip`, `Deflate64`, `Install`, `StoredArchive` | ZIP and ZIP64 with Deflate and Deflate64; finding a distribution's parts, the import plan, copy/move/unpack with rollback; the index of a stored ZIP played in place |
| `Cleanup` | Categories of unused files, preview, all-or-nothing removal |
| `Gpu`, `Renderers`, `Probe`, `TurnipDriver` | GPU and Vulkan capabilities, which modes are available and why; the probe service; the player's own Turnip package |
| `Updates` | `update.json` checks: version, package and signing certificate |
| `Launch` | Starting a distribution, and the API the game calls |
| `Work`, `WorkProgress` | Long work in a `dataSync` foreground service |
| `PortHooks`, `TextureBackend` | Extension points the game implements |

## Layout

| Path | What |
|---|---|
| `android/src/port/launcher/` | The launcher |
| `native/` | `port_env.h` (what the game process receives), `zipmount.c`/`.h` (read-only layer over a stored ZIP), `vulkan_probe.c` and `vulkan_requirements.h` (the driver probe) |
| `tools/launcher.py` | Checks `port.json`, renders the sources, expands the manifest markers, writes the assets, builds the probe library |
| `tools/icons.py` | Checks adaptive icons ([docs/ICONS.md](docs/ICONS.md)) |
| `tools/update_manifest.py`, `ci/update-manifest.yml` | Builds `update.json` from the releases and attaches it to the latest one ([docs/UPDATES.md](docs/UPDATES.md)) |
| `examples/editions.port.json` | A specification with three distributions (base game, expansion, classic edition) |
| [docs/INTEGRATION.md](docs/INTEGRATION.md) | Adding the launcher to a game: `port.json` reference, manifest, build, game API, native side |
| [docs/PLAY_BUTTON.md](docs/PLAY_BUTTON.md) | The Play button's colours and effect |

## Checks

```powershell
python tests/run_tests.py                                   # Java selfcheck, zipmount, the probe with the NDK, the tools
python tools/launcher.py check --spec GAME/android/port.json
python tools/icons.py check GAME/android/app/res
```

## Using it in a game repository

```powershell
git subtree add --prefix ext/android-port-launcher https://github.com/Plastiquewind/android-port-launcher.git main --squash
git subtree pull --prefix ext/android-port-launcher https://github.com/Plastiquewind/android-port-launcher.git main --squash
```

Then follow [docs/INTEGRATION.md](docs/INTEGRATION.md). The
[Batman: Arkham City Android port](https://github.com/Plastiquewind/BatmanArkhamCityRecomp) is a complete example:
its `android/port.json` and `android/app` (activity and hooks); its APK is built by
[android-port-build](https://github.com/Plastiquewind/android-port-build).

## Origin and license

Derived from [phys-winner](https://github.com/phys-winner)'s launcher base for static-recompilation ports
(GPL-3.0-or-later), extended for the Arkham City port with the page layout, options per page and the Play button's
`playEffect`. GPL-3.0-or-later (`LICENSE`).
