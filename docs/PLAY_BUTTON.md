# The Play button

The Play button continues the game's palette and tells distributions apart. Its look is data in `port.json`: a
port needs no animator, texture or patch of its own. The code is `ActionButton` in
`android/src/port/launcher/Ui.java`.

## Theme

```json
{
  "theme": {
    "primaryFill": "#1A2533",
    "accentDark": "#4E6A8A",
    "playGlow": "#8FB2D9",
    "playParticles": "#E4EEF8",
    "text": "#EDF1F5",
    "playEffect": "pulse"
  }
}
```

| Field | Draws | Default |
|---|---|---|
| `theme.primaryFill` | The button's fill | `#3A2414` |
| `theme.accentDark` | The steady 2 dp outline | `#9A4A16` |
| `theme.playGlow` | The translucent glow of the fill and the pulsing outline of a ready button | `theme.accent`, then `#E8742A` |
| `theme.playParticles` | The particles and the passing highlight | `theme.text`, then `#F2F4F7` |
| `theme.text` | The label | `#F2F4F7` |
| `theme.playEffect` | A ready button's animation: `sparkle` (pulse, highlight and particles), `pulse` (a slow 5.2 s pulse of outline and fill only), `none` | `sparkle` |

`playGlow` and `playParticles` are opaque `#RRGGBB`; the code computes the alphas. `tools/launcher.py check`
rejects other formats.

Pick the fill from a dark shade of the game's accent, an outline clearly lighter than the fill, a saturated glow
and light particles of the same hue. Check the label against the glow and the highlight: aim for at least 4.5:1.

## One style per distribution

`distributions[].theme` takes `primaryFill`, `accentDark`, `playGlow` and `playParticles`; each missing one comes
from the common theme, and the label keeps `theme.text`:

```json
{ "id": "expansion", "theme": { "primaryFill": "#163044", "accentDark": "#6AADD0", "playGlow": "#A7E2F4", "playParticles": "#F1FCFF" } }
```

Colours belong to their card: choosing another distribution does not repaint the others or the secondary buttons.
**Return to game** keeps the distribution's fill and outline without the ready animation.

## The effect

1. The fill is a `GradientDrawable` (14 dp corners, 2 dp outline) under the standard ripple.
2. `ActionButton.onDraw()` clips to the rounded shape before the label, so nothing leaves the button.
3. A 3.6 s cycle `p`; the pulse `q = (1 − cos 2πp) / 2` moves the fill's alpha from 12 to 34 and the outline's from
   45 to 130 (of 255).
4. With `sparkle`, an 80 dp linear highlight in `playParticles` (alpha 40 at its centre) crosses left to right, and
   six particles rise through the button (radius up to 1.5 dp, alpha up to 190, following `sin πa` of each one's
   age); every second one has a small cross, which reads as snow in cold palettes and sparks in warm ones.
5. A redraw is requested every 33 ms only while the button is enabled, visible and its window focused.
6. With system animations off, a ready button shows a still frame (phase 0.25) and runs no frames.

`ui.attention(play, true)` gives a ready button the effect; `attention(button, false)` is a plain accent pulse
(the import hint).

## Example palettes

Fill, outline, glow, particles:

| Look | Fill | Outline | Glow | Particles |
|---|---|---|---|---|
| Night blue (with `playEffect: pulse`) | `#1A2533` | `#4E6A8A` | `#8FB2D9` | `#E4EEF8` |
| Amber energy | `#3A2414` | `#9A4A16` | `#E8742A` | `#FFD6A0` |
| Winter blue and snow | `#163044` | `#6AADD0` | `#A7E2F4` | `#F1FCFF` |
| Copper and amber sparks | `#3C2118` | `#B8733E` | `#F2AD58` | `#FFE0A4` |
| Ice and snow | `#142D3D` | `#568DA8` | `#9BD9ED` | `#ECFBFF` |
| Teal glow | `#123D3A` | `#287C70` | `#6FD0B8` | `#C9FFF0` |

## Checks

```powershell
python tools/launcher.py check --spec GAME/android/port.json
python tests/test_play_button.py
```

The PC checks run the drawing code on a recording canvas and check palettes, inheritance, stopping and the spec
format. On a device, look at each distribution, a long translated label, animations off, and return from the
background; a Java build alone does not show that.
