# Third-party notices

The Win32/Direct3D 9 compatibility host in `host/` and the ARM64 runtime headers in `runtime/` come from
phys-winner's Heroes V port, itself based on their The Void port, by way of their Unreal Tournament 3 port
(<https://github.com/phys-winner/pc_decomp_ut3>, GPL-3.0-or-later) and the Batman: Arkham City Android port
(<https://github.com/Plastiquewind/BatmanArkhamCityRecomp>), where the game-specific parts were moved out. That
authored port code is GPL-3.0-or-later; its license and original notices are retained in `reference/homm5/`.
Upstream-derived portions retain the terms described below. Exact source and copied-file hashes of the host as it
was taken from the Heroes V port are recorded in `dependencies-host.json`.

| Component | Revision/version | License | Retained notice |
| --- | --- | --- | --- |
| MojoShader, including marked local shader-compatibility extensions | `cf2661bcb55d9a8732e86f79922592d7efdf5383` | Zlib | `reference/mojoshader/LICENSE.txt` |
| dlmalloc | 2.8.6, relicensed 2023 | MIT-0 | Notice at the beginning of `reference/dlmalloc/malloc.c` |
| AMD FidelityFX Super Resolution 1.0 (`ffx_fsr1.h`) | 1.0 | MIT | `reference/fsr1/FSR1-MIT.txt` |
| Adapted x87 sliding-window algorithm by sistemas3cecasem | NFSU2 revision `62a1d3a17fc7619b9d32df182b4b47d1a4f2e959` | MIT | Original patch and attribution in `reference/homm5/x87-attribution/` |

MojoShader's copied sources already contain the H5/The Void port's marked local extensions, and the Arkham City
port added marked changes for TEXKILL with a partial write mask or a constant register, as vkd3d-shader writes it.
They are an altered source snapshot and must not be represented as an unmodified upstream release.

The D3D9 fallback texture decoder is part of the copied compatibility host. Android system libraries, the NDK,
Java, Python and installed Python packages are separate development/runtime dependencies with their own notices.

No game's files, code addresses or data are part of this repository: each game supplies them in its own
repository (see `README.md`).
