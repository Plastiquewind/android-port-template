# android-port-app

Shared Java for the game activity of an Android port of a PC game (package `port.app`, Java 8 language level, no
AndroidX). The game's own activity, controls and settings stay in the game's repository; these classes hold nothing
about any game.

| Class | What |
| --- | --- |
| `CrashReport` | Bounded reads and atomic writes of crash journals; readable exit reasons (`ApplicationExitInfo`) |
| `GameFiles` | The game's files as Java reads them: its folder, or a stored ZIP the launcher plays in place (the launcher's `ZMI1` index) |
| `FpsCounter`, `FpsOverlay` | An FPS counter drawn over the game with every renderer, with DXVK's HUD numbers |
| `SystemInfo` | The counter's system lines (CPU clocks and load, GPU, driver); the activity sets `SystemInfo.gpuStrings` for OpenGL ES |
| `TextInputDialog` | A platform text editor over the game for the game's text fields |
| `UiTouchInput` | Pointing at and dragging through an original PC menu with touch, as a mouse would |

The game's build compiles `src/` with its own Java ([android-port-build](https://github.com/Plastiquewind/android-port-build)
does when the game holds this repository as `ext/android-port-app`).

```powershell
python -m unittest tests.test_crash_report tests.test_fps_counter
```

GPL-3.0-or-later (`LICENSE`); from the [Batman: Arkham City Android port](https://github.com/Plastiquewind/BatmanArkhamCityRecomp).
