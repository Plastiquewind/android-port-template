#!/bin/sh
# Held gamepad presses on the connected device ($@: KEYCODE names without the prefix, e.g. BUTTON_A DPAD_DOWN),
# PAD_HOLD ms each (150), PAD_GAP s apart (1.5); then, after PAD_WAIT s (2), a screenshot to build/pad.png of the
# game repository (PORT_GAME_ROOT, else the one that holds this repository as ext/android-port-build).
# Instant presses get lost in games that sample the pad once a frame.
export MSYS_NO_PATHCONV=1
A="${ADB:-adb}"
GAME="${PORT_GAME_ROOT:-$(dirname "$0")/../../..}"
for k in "$@"; do "$A" shell "input gamepad keyevent --duration ${PAD_HOLD:-150} KEYCODE_$k"; sleep "${PAD_GAP:-1.5}"; done
sleep "${PAD_WAIT:-2}"
mkdir -p "$GAME/build"
"$A" exec-out screencap -p > "$GAME/build/pad.png"
