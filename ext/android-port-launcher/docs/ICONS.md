# App icons

What a port's icons must satisfy. `python tools/icons.py check <game>/android/app/res` checks it; a failed check
should stop the APK build.

## Format

- **Adaptive icons:** `res/mipmap-anydpi-v26/ic_<id>.xml` (background and foreground) and
  `res/mipmap-anydpi-v33/ic_<id>.xml` (the same plus monochrome). With `minSdk` 26 or higher no raster `mipmap-*dpi`
  folders are needed.
- In the manifest, `android:icon` and `android:roundIcon` name the same adaptive mipmap.
- Layers are **VectorDrawable** only: `path`, `group` (transforms), `clip-path`, solid fills, gradients through
  `aapt:attr`. No rasters, no text as text (letters as outlines), no strokes thinner than 1.5 dp.
- Canvas **108×108 dp**, `viewportWidth`/`viewportHeight` 108 (1 unit = 1 dp, centre (54, 54)).

## Geometry

- **Safe zone:** everything that matters in the foreground lies inside a circle of 66 dp (radius 33 from the
  centre), the only area no mask (circle, squircle, teardrop, rounded square) cuts.
- Radius 33–36 dp: a mask may cut it; only secondary things (glow, the edge of a halo).
- Beyond radius 36 dp: never visible; room for the home screen's parallax.
- Optical size: the main silhouette 48–60 dp along its longer side; heavy shapes (a shield) nearer 52.

## Layers

- **Background:** opaque over the whole 108×108 (otherwise some launchers show black through it). A solid colour or
  a gradient vector without fine detail.
- **Foreground:** transparent around the silhouette; the silhouette's contrast with the background at least 3:1.
- **Monochrome** (Android 13+, themed icons): the system uses only the alpha and paints it in the theme's colour.
  The same silhouette as the foreground; inner details that the colour version draws "in the background colour" are
  cut out here (`fillType="evenOdd"`). Do not reuse the foreground when its meaning depends on colour.
- **Notification:** `drawable/ic_notify.xml`, 24×24 dp, a white silhouette (the monochrome one fitted into 20 dp).

## Distributions

- Each distribution may have its own adaptive icon `ic_<distribution>` for its card, its task in Recents
  (`android:icon` on its activity) and shortcuts.
- Tell them apart by **shape, not only colour** (colour blindness, monochrome mode): a common emblem plus a mark per
  distribution.

## Copyright

Do not use the original game's logos, cover art or artwork: the APK is published. Draw your own abstraction, or
compose the icon at build time from the player's installed game, so the repository holds none of it.

## What `icons.py check` verifies

For every adaptive icon in `mipmap-anydpi-v26`:

- a `mipmap-anydpi-v33` twin with a monochrome layer (an error without one);
- vector layers only, and a background covering the whole 108 dp canvas;
- foreground and monochrome geometry within radius 33, with `<group>` transforms applied (a warning up to 36, an
  error beyond).

Raster launcher icons in `mipmap-*` folders are reported as warnings. Contrast, distinct shapes per distribution and
copyright are for a person to check.
