# Adding the launcher to a game

The launcher is a template: on every build its Java sources are copied into the game's own package
(`<application id>.launcher`), and everything that differs between games, without logic, is data in the game's
`android/port.json`. Logic the game needs (where it keeps its renderer choice, extra file checks, texture
conversion) goes into two optional interfaces the game implements.

## 1. Add it

```powershell
git subtree add --prefix ext/android-port-launcher https://github.com/Plastiquewind/android-port-launcher.git main --squash
```

A game's build usually looks for it in this order: a `PORT_LAUNCHER` environment variable, the subtree folder, a
checkout beside the project.

## 2. `android/port.json`

Check it with `python ext/android-port-launcher/tools/launcher.py check --spec android/port.json`. Texts can be
plain strings or `{"en": …, "ru": …, "de": …, "pl": …}`.

| Field | Meaning |
|---|---|
| `schema` | `1` |
| `app.label` | The app's name (notifications, banners) |
| `app.title`, `app.subtitle` | The launcher's header |
| `app.javaPackage` | The launcher's package; default `<manifest package>.launcher` |
| `app.logTag` | The game's logcat tag (for reference) |
| `app.storage` | The port's folder in shared storage: `{storage}` = `/sdcard/<storage>` |
| `app.github` | `owner/repo`; empty: no GitHub link and no update checks |
| `app.updates` | `false`: no update checks even with `github` set |
| `app.languages` | The interface languages offered, a subset of `en`, `ru`, `de`, `pl` |
| `app.hooks` | The game's class implementing `PortHooks` (optional) |
| `app.allFilesAccess` | The game reads files by path outside the app's folders, so the launcher asks for all-files access (default `true`) |
| `app.localNetwork` | A LAN game: asks for `ACCESS_LOCAL_NETWORK` (Android 17) before the first start |
| `app.autoLaunch` | The app icon starts the last game directly when its previous start of this build reached its first frame |
| `app.processes.launcher`, `app.processes.probe` | Process names (defaults `:launcher`, `:probe`) |
| `app.licenses` | Asset files and folders (ending in `/`) for the Licenses screen: a path or `{"path": …, "title": …}`; `licenses/` is always added |
| `app.mountSidecarLimitMB` | How many MB of compressed files a stored ZIP may need unpacked beside it to be played in place (256) |
| `theme.*` | `background` (gradient colours), `card`, `cardStroke`, `cell`, `accent`, `accentDark`, `primaryFill`, `playGlow`, `playParticles`, `playEffect`, `text`, `muted`, `error`, `good`, `titleFont` (`sans-serif-medium`, `serif-bold`, …), `backgroundImage` (an app drawable drawn over the gradient, cropped to the window), `backgroundShade` (a colour over that image, default `#99000000`); see [PLAY_BUTTON.md](PLAY_BUTTON.md) |
| `distributions[]` | The game's distributions, below |
| `renderers` | `default`, and `modes[]`: `id`, `kind` (`gles`, `vulkan` or `turnip`), `title`, `description`, `vulkan` (`"1.3"`), `minSdk`, `adreno` (`[600, 799]`), `libraries` (what must be in `nativeLibraryDir`), `driver` (required for `turnip`: the driver library the probe loads through adrenotools), `needsBC` (the game needs BC1–3 textures; default `true`) |
| `options[]` | `key`, `type` (`bool`, `choice`, `range`, `text`), `default`, `title`, `hint`, `page` (`game`, `display`, `controls`, `diagnostics`, `about`; default `game`), `only` (distribution ids), `choices` (`value`, `title`; more than three become a list in a dialog); for `range` also `min`, `max`, `step`, `unit`; `defaultMinRamGiB` (a `bool` defaults to on only with at least this much RAM), `arm64Only` |
| `cleanup.categories[]` | `id`, `part`, `title`, `hint`, `globs` (`*`, `?`, `**`; `folder/` for a whole folder; case-insensitive) |
| `textures.backend` | The game's class implementing `TextureBackend` (DXT to ETC2/ASTC) |
| `hints.gameFiles`, `hints.options` | Hints in the Game files card and under the options |

A distribution:

| Field | Meaning |
|---|---|
| `id` | `[a-z0-9_]+` |
| `title`, `version` | For its card |
| `activity` | The full name of the game activity this distribution starts |
| `theme` | Its Play button's colours: `primaryFill`, `accentDark`, `playGlow`, `playParticles` |
| `renderers` | Which of `renderers.modes` it offers |
| `intro` | `{"default": true}` shows a "Skip intro movies" switch |
| `parts[]` | Its files: `id`, `title`, `folder` (a template: `{storage}`, `{files}`, `{private}`), `fixed` (the game reads the part only from that folder, so an import copies, moves or unpacks there), `marker` (the path that identifies the part in a folder or archive), `required` (what must be there; folders end in `/`; case-insensitive), `needed` (what an import takes; default everything), `mount` (allow playing straight from a stored ZIP) |

Parts of several distributions in the same folder of an archive (an expansion installed over the base game) are
unpacked once, with what each needs, into the first one's folder, and all of them use it. A folder chosen with
**Folder…** is likewise assigned to every distribution found in it.

## 3. The manifest

- `targetSdkVersion 37`; on `<application>`, `android:icon` and `android:roundIcon`, and for games
  `android:appCategory="game"` (otherwise Android 16+ ignores the orientation on tablets).
- Two markers, expanded by `tools/launcher.py`:
  - `<!-- launcher:manifest -->` inside `<manifest>`: permissions (all-files access, notifications, the `dataSync`
    foreground service, wake lock, `ACCESS_LOCAL_NETWORK`, `INTERNET` with updates) and `<queries>` (pickers,
    browser, DocumentsUI packages, which targetSdk 30+ cannot see otherwise);
  - `<!-- launcher:application -->` inside `<application>`: `LauncherActivity` (MAIN/LAUNCHER),
    `FileBrowserActivity`, `Work$WorkService`, and with Vulkan modes the probe service (`android:process=":probe"`).
- Remove `MAIN/LAUNCHER` from the game's activity: the launcher is the entry point. `exported="true"` can stay for
  `am start` from tools. Permissions the game already declares are not repeated; the result is checked as XML.
- With `minSdkVersion` below 30 (Android 8–10, no all-files access) the launcher adds `READ/WRITE_EXTERNAL_STORAGE`
  with `android:maxSdkVersion="29"` and, if missing, `android:requestLegacyExternalStorage="true"`.
- No `--` inside XML comments (aapt2 refuses them).

## 4. The build

```python
sys.path.insert(0, str(LAUNCHER / "tools"))
import launcher as port_launcher
prepared = port_launcher.prepare(ROOT / "android/port.json", ROOT / "android/app/AndroidManifest.xml", stage / "launcher")
shutil.copytree(Path(prepared["assets"]) / "launcher", assets / "launcher")          # port.json, build.json
run(aapt2, "compile", "--dir", ROOT / "android/app/res", "-o", stage / "resources.zip")
run(aapt2, "link", "-I", android_jar_37, "--manifest", prepared["manifest"], "-A", assets, stage / "resources.zip", "-o", base_apk)
sources = game_sources + [Path(p) for p in prepared["sources"]]                    # javac --release 8
if prepared["probe"]:                                                                # Vulkan modes present
    probe = port_launcher.build_probe(stage / "probe", prepared["package"])          # into lib/arm64-v8a/
```

`build_probe(folder, package, ndk=None)` compiles `native/vulkan_probe.c` with the NDK's clang (API 30,
`-Wl,-z,max-page-size=16384` for 16 KB pages) and returns the path of `libportprobe.so`; the NDK is found through
`ANDROID_NDK_HOME`, `ANDROID_NDK_ROOT` or the SDK. From a console:
`python tools/launcher.py probe --package <package> --out <folder>`. The library registers its JNI on
`<package>.Probe` and is loaded only in `:probe`.

`build.json` (versionName, versionCode, commit, time) is shown in the header and in About. Check the icons with
`python ext/android-port-launcher/tools/icons.py check android/app/res` ([ICONS.md](ICONS.md)).

## 5. The game's activity

```java
import <package>.launcher.Launch;

launch = Launch.attach(this);              // onCreate, before native code: PORT_* in the process environment
launch.distribution();                      // the distribution's id
launch.renderer();                          // the renderer the launcher chose (also the "renderer" extra)
launch.folder("game");                      // a part's folder
launch.option("key");                       // an option's value
launch.skipIntro();
launch.language();                          // the launcher's interface language (empty: the system's)
launch.starting();                          // the game really starts (clears an earlier refusal)
launch.failed(reason);                      // the game refused to start: the launcher shows reason, auto-launch is off
launch.firstFrame(rootFrameLayout);         // first frame shown: the start counts, an update banner may show
launch.exited(code);                        // the game ended: 0 returns to the launcher (the game process ends)
launch.exiting(0, next);                    // the same when native code calls exit() itself right after a JNI
                                            // callback; next: a distribution to start at once, or null
Launch.openLauncher(this, launch.distribution());   // "Launcher" in the game's menu
Launch.openLauncher(this, "other", true);   // "Switch game": start that distribution like Play, or show what it lacks
Launch.ready(context);                      // ids of the distributions whose files are in place
```

The launcher treats a game as running ("Return to game", auto-launch returns to it) only while its process lives.

- **Back with targetSdk 36+:** Android 16+ calls neither `onBackPressed()` nor sends `KEYCODE_BACK`. Register
  `getOnBackInvokedDispatcher().registerOnBackInvokedCallback(...)` (API 33+) and keep the old path for devices
  with predictive back off.
- **`PortHooks`** (the class in `app.hooks`): `renderer()`/`setRenderer()` when the game keeps the renderer choice
  in its own settings; `prepare()` adds extras to the start intent; `missing()` reports what a part lacks beyond
  `required` (e.g. the files of the language chosen in the game); `migrate()` runs once per process before the
  player's choices are read, so a game that had a launcher of its own can hand its settings over with
  `Launch.adopt(context, map)` (keys `part.<distribution>.<part>`, `option.<key>`, `intro.<distribution>`,
  `renderer.<distribution>`, `last`; only what the player has not chosen here yet is taken).
- **`TextureBackend`** (the class in `textures.backend`): `scan`, `convert`, `undo`, `cancel`, `progress`,
  `message` over the game's own container; the card, the background work and the progress are the launcher's.
  Optionally `removeOriginals()` frees space after a conversion.

## 6. The game's native code

- `native/port_env.h` lists what the game process receives: `PORT_DISTRIBUTION`, `PORT_VERSION_NAME`/`CODE`,
  `PORT_LANGUAGE`, `PORT_RENDERER`, `PORT_SKIP_INTRO`, `PORT_PART_<ID>`, `PORT_OPTION_<KEY>`, `PORT_TURNIP_DRIVER`
  (the player's own Turnip library, a full path; empty for the bundled one), `PORT_UPDATE_VERSION`/`PAGE`, and for
  a part played from a stored ZIP `PORT_MOUNT_<ID>` (the index) and `PORT_MOUNT_FD_<ID>` (an open descriptor).
  Every part folder gets an empty `.nomedia` file (when it is unpacked, and at each start for folders installed
  earlier), so the game's own images do not show up in the device's gallery.
- `native/zipmount.c`/`.h`: a read-only layer over a stored ZIP: `zm_from_env("game")`, `zm_find` (case-insensitive,
  `\` or `/`), `zm_pread`, `zm_map`, `zm_list`, `zm_sidecar_path`. A host's file layer consults it before plain
  paths (in [android-win32-d3d9-host](https://github.com/Plastiquewind/android-win32-d3d9-host): `files.c`).

### The player's own Turnip driver

For `turnip` modes on Adreno the renderer card shows the driver with **Own driver…** and **Use the bundled one**
(`TurnipDriver.java`). It takes an adrenotools package (a ZIP with `meta.json`, whose `libraryName` names the
library; without it, the archive's only `.so`) or an AArch64 library itself. The file is copied to
`files/launcher/turnip/`; its name and fingerprint are part of the probe report's key, so the probe runs again
for it. The game receives its full path as `PORT_TURNIP_DRIVER` and passes folder and name to
`adrenotools_open_libvulkan`.
