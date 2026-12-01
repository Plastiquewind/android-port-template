# android-port-app: notes for agents

Shared Java for the game activity of an Android port (package `port.app`): crash journals, game files from a folder
or a stored ZIP, the FPS counter and overlay, system information, a text input dialog, touch pointing in PC menus.
The game's own activity, controls and settings stay in the game's repository. See `README.md`.

## Build and test

The game's build (`ext/android-port-build/tools/build_apk.py`) compiles `src/` with the game's Java.

```powershell
python -m unittest tests.test_crash_report tests.test_fps_counter
```

## Rules specific to this repository

- **Java 8 language level, no AndroidX.** Classes take what they need from the game through parameters and fields
  (paths, log tags), never by naming the game's package or classes.
- **Crash journals** are written with bounded reads and atomic writes (`CrashReport`): keep both properties, since
  they run in crash and exit paths.

## Rules for every change here

- **Name no game and no port.** This repository is shared by every port built on it. Code, comments, tests,
  examples and docs say "the game"; everything about a particular game lives in that game's repository. The only
  exceptions are the existing credits in `README.md` and `THIRD_PARTY_NOTICES.md`. Before committing, search the diff
  for the names of the games you know about.
- **It lives inside game repositories.** Game repositories hold this one as a git subtree at `ext/android-port-app`, and its
  tools find the game repository two folders up or at `PORT_GAME_ROOT`. Test a change from a game repository that
  holds it (the android-port-template, or a real port), and keep game-repository changes out of the same commit: a
  commit here touches only `ext/android-port-app/` so that `git subtree push` carries it cleanly.
- **Publishing is the maintainer's call.** Commit locally; pushing to the shared repository, tags and releases happen
  only on request.
- Write documentation in plain English prose.

The architecture and pitfalls shared by every port, and agent skills for the whole workflow, are in
[android-port-devkit](https://github.com/Plastiquewind/android-port-devkit).
