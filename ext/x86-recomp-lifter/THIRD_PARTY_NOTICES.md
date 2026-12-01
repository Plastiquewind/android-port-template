# Third-party notices

The tools in `tools/` come from phys-winner's The Void and Heroes V ports, by way of their Unreal Tournament 3 port
(<https://github.com/phys-winner/pc_decomp_ut3>, GPL-3.0-or-later) and the Batman: Arkham City Android port
(<https://github.com/Plastiquewind/BatmanArkhamCityRecomp>). They are GPL-3.0-or-later (`LICENSE`).

| Component | Revision/version | License | Retained notice |
| --- | --- | --- | --- |
| pcrecomp analysis and lifting tools (`reference/pcrecomp/tools`) | upstream `904ac3129d0c9d05efbeec19a1dce6abbe7f5d26` with the local lift fixes kept on <https://github.com/Plastiquewind/pcrecomp>, branch `android-port-fixes` | MIT | `reference/pcrecomp/LICENSE` |

Every vendored pcrecomp file is pinned by SHA-256 in `dependencies-lifter.json`. The lifted C these tools write
is derived from the user's own copy of a game and belongs to no repository.
