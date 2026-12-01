# android-port-launcher: notes for agents

The launcher every port builds into its own APK: game files from a folder or ZIP, distributions, renderer choice with
a Vulkan probe in a separate process, options on pages, cleanup, update checks. A game describes itself in
`android/port.json`; nothing in the launcher's code names a game. See `README.md` and `docs/INTEGRATION.md`.

## Build and test

The Java lives in the template package `port.launcher`; `tools/launcher.py` rewrites it into the game's package at
build time (the game's `ext/android-port-build/tools/build_apk.py` calls it).

```powershell
python tests/run_tests.py                                   # Java selfcheck, zipmount, the probe with the NDK, the tools
python tools/launcher.py check --spec <game>/android/port.json
python tools/icons.py check <game>/android/app/res
```

`tests/LauncherSelfcheck.java` covers the Java logic without a device; extend it with every behaviour change.

## Rules specific to the launcher

- **Java 8 language level, no Gradle, no AndroidX**, target SDK 37. Strings come in English, Russian, German and
  Polish (`Texts`); a new string needs all four.
- **Game-neutral spec.** New behaviour a game needs becomes a `port.json` field or an extension point (`PortHooks`,
  `TextureBackend`), documented in `docs/INTEGRATION.md` and checked by `tools/launcher.py`. Fixtures and examples use
  invented games.
- **Processes.** The launcher runs in `:launcher` and must never load the game's native libraries; the Vulkan probe
  runs in `:probe`. Cross-process state goes through the property files of `State` (fsync, rename, file lock).
- **Do not cache transient failures.** A probe the system refused to start (app in the background, screen off) is
  retried on resume or focus, not stored as the build's result; only real driver errors and crashes are cached.
- **The game's environment** (`native/port_env.h`, `PORT_*`) is a contract with every game's native code: add
  variables, do not rename or remove them.

## Rules for every change here

- **Name no game and no port.** This repository is shared by every port built on it. Code, comments, tests,
  examples and docs say "the game"; everything about a particular game lives in that game's repository. The only
  exceptions are the existing credits in `README.md` and `THIRD_PARTY_NOTICES.md`. Before committing, search the diff
  for the names of the games you know about.
- **It lives inside game repositories.** Game repositories hold this one as a git subtree at `ext/android-port-launcher`, and its
  tools find the game repository two folders up or at `PORT_GAME_ROOT`. Test a change from a game repository that
  holds it (the android-port-template, or a real port), and keep game-repository changes out of the same commit: a
  commit here touches only `ext/android-port-launcher/` so that `git subtree push` carries it cleanly.
- **Publishing is the maintainer's call.** Commit locally; pushing to the shared repository, tags and releases happen
  only on request.
- Write documentation in plain English prose.

The architecture and pitfalls shared by every port, and agent skills for the whole workflow, are in
[android-port-devkit](https://github.com/Plastiquewind/android-port-devkit).
