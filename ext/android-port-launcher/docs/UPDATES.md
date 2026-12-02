# Update checks through GitHub releases

The launcher, and through it the game, learns about a new version of the port without a server of its own. The
only source of truth is the APK attached to a GitHub release: `update.json` is built from it automatically.

## How it works

- Releases are published **without the pre-release flag**. GitHub then treats the newest one as "latest", and
  `https://github.com/<owner>/<repo>/releases/latest/download/update.json` always leads to the manifest of the
  latest version (a redirect to the release assets, outside the API's rate limits).
- Pre-releases are skipped: test builds can be published with the flag, and players' launchers will not offer them.

```
release with an APK (by hand or through the API)
        │  release published / edited / released / deleted, and every 6 hours on a schedule
        ▼
GitHub Action (ci/update-manifest.yml, copied to the game's .github/workflows/)
        │  tools/update_manifest.py: releases → APKs → aapt2 dump badging + apksigner
        ▼
update.json + versions.json, attached to the release GitHub treats as latest
        │
        ▼
https://github.com/<owner>/<repo>/releases/latest/download/update.json   ← the launcher reads it
```

The schedule catches APKs attached after a release was published, which sends no event. Nothing is uploaded when
the new `update.json` matches the attached one byte for byte.

## `update.json` (schema 1)

```json
{
  "schema": 1,
  "repository": "owner/repo",
  "package": "com.example.port",
  "latest": {
    "versionCode": 20099,
    "versionName": "0.2.0",
    "tag": "v0.2.0",
    "title": "v0.2.0",
    "published": "2026-12-01T12:00:00Z",
    "page": "https://github.com/owner/repo/releases/tag/v0.2.0",
    "apk": {
      "name": "port-0.2.0.apk",
      "url": "https://github.com/owner/repo/releases/download/v0.2.0/port-0.2.0.apk",
      "size": 56000000,
      "sha256": "…",
      "signer": "…",
      "minSdk": 30,
      "abis": ["arm64-v8a"]
    },
    "notes": "the release text (Markdown, up to 4000 characters)"
  },
  "history": [
    {"versionCode": 20099, "versionName": "0.2.0", "tag": "v0.2.0", "published": "…", "page": "…", "notes": "…"}
  ]
}
```

- `latest`: the highest versionCode among releases that are not pre-releases (`null` while there are none).
- `signer`: the SHA-256 of the signing certificate. The launcher warns in advance when a release is signed with
  another key and would not install over the installed version.
- `history`: up to 30 versions; the first 10 carry `notes`, for "what's new since your version".
- New fields are only added compatibly; an incompatible change becomes `schema: 2`.

## Setting it up in the game's repository (once)

1. Copy `ci/update-manifest.yml` to `.github/workflows/update-manifest.yml`. It runs the game's own
   `tools/update_manifest.py` if there is one, else the launcher's at `ext/android-port-launcher/` (change that
   path if the game holds the launcher elsewhere).
2. Settings → Actions → General → Workflow permissions: **Read and write** (uploading assets needs
   `contents: write`).
3. Run it once by hand: Actions → Update manifest → Run workflow. It downloads every release's APK once; its cache,
   `versions.json`, travels with `update.json` afterwards.
4. In the game's `port.json`: `"app.github": "owner/repo"`. The launcher then shows the GitHub link and checks for
   updates.

## versionCode

An update installs over an earlier version only with a higher versionCode. Derive it from the release tag, so a
later release always installs over an earlier one:

```
versionCode = MAJOR*1000000 + MINOR*10000 + PATCH*100 + S
S: dev = 10+N, alpha = 30+N, beta = 50+N, rc = 70+N, final = 99      (N = 0..9)
0.2.0-dev → 20010 · 0.2.0-rc1 → 20071 · 0.2.0 → 20099 · 1.0.0 → 1000099
```

Avoid tags like `v0.22-dev`: by this formula 0.22 sorts above 0.3.

## The client (`Updates.java`)

- **When:** on opening the launcher, at most every 6 hours ("Check for updates automatically"), and always on
  **Check for updates**.
- **Request:** GET `…/releases/latest/download/update.json` (15 s timeout, at most 1 MB); failing that,
  `api.github.com/repos/<repo>/releases/latest` and its `update.json` asset (60 API requests an hour per address).
- **Checks:** `schema == 1`, `package` is the app's package, `versionCode` above the installed one, `minSdk` not
  above the device's Android, the version not skipped by the player.
- **Signature:** a `signer` other than the installed APK's certificate shows a red warning instead of a silent
  install failure.
- **State:** `files/launcher/update.properties` (atomic write under a file lock), which the game process reads too.
- **Interface:** a card "Version X is available (Y installed)", **Download · size** (the browser downloads the APK
  by its direct link), **What's new**, **Skip this version**, at the top of the first page and again in About under
  **Check for updates**, so a check started there shows its result there; About also has the GitHub and Releases
  links.

Installing from inside the launcher (`PackageInstaller`) is not implemented.

## Passing it to the game

- `Launch.attach()` puts `PORT_UPDATE_VERSION` and `PORT_UPDATE_PAGE` into the game process's environment
  (`native/port_env.h`), so a host can announce it in the game's own way.
- Without that, `Launch.firstFrame()` shows a banner "Port update X is available; details in the launcher" over the
  first frame, once per version (a tap closes it; it fades after 7 s).

## Security and privacy

- HTTPS to github.com only; requests carry no device identifiers (User-Agent `<package>/<versionName>`).
- The player downloads the APK from a link they see; its SHA-256 and certificate are published in `update.json`.
- `update.json` holds only what the release already makes public.
