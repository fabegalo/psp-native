# Third-party notices and dependency policy

Own code and documentation use [BSD-3-Clause](LICENSE). The approved MIT PSPRecomp
root core is fetched locally by bootstrap and linked by the offline tools and
prepared modules. Its notice is retained in [licenses/PSPRecomp-MIT.txt](licenses/PSPRecomp-MIT.txt).
No game profile, firmware, game, key, save or proprietary generated corpus is distributed.

A4 was approved on 2026-12-07. The separate, replaceable `psp_atrac` DLL contains
the explicitly LGPL-2.1-or-later ATRAC3/ATRAC3+ decoder files listed and hashed in
deps.lock.json. Their original copyright/license headers remain intact. Full license:
[ATRAC LGPL 2.1](licenses/ATRAC-LGPL-2.1.txt). Corresponding source and build instructions:
[ATRAC source](third_party/atrac/README.md). The BSD host adapters do not statically
embed the decoder into the console executor. Users may replace the compatible DLL
and rebuild its complete source. No firmware or codec keys are included.

## Release packages

A package redistributes only the following, with their texts under `licenses/`.
Every archive is pinned by URL and SHA-256 in [release-tools.lock.json](release-tools.lock.json)
and verified before use; [scripts/verify_package.py](scripts/verify_package.py) refuses
games, firmware, saves, captures, caches and AOT translations.

| Component | License and how its obligations are met |
| --- | --- |
| psp-native launcher, CLI, importer and runtime sources | BSD-3-Clause ([LICENSE](LICENSE)). |
| PSPRecomp core (sparse source cone at the pinned revision, with the locked patches) | MIT; its `LICENSE` stays in `external/psprecomp`, and `external/psprecomp-source.json` records each file's SHA-256. Title profiles are excluded. |
| ATRAC3/ATRAC3+ decoder | LGPL-2.1-or-later. Shipped as complete source (`third_party/atrac`) and built on the user's computer into the separate, replaceable `psp_atrac` library; no binary of it is in the package. |
| [minimp3](https://github.com/lieff/minimp3/tree/e73087afd1ffbdb66ae22598d419fee8ec667163) (MP3 decoder) | CC0-1.0 (public domain). Shipped as source with its `LICENSE` in `third_party/minimp3` and built on the user's computer. |
| PacketVideo AAC decoder (from Android 4.0.4) | Apache-2.0, `third_party/aacdec/LICENSE`. Many files also keep the ISO/IEC notice that releases the reference code only for products conforming to the MPEG-2/MPEG-4 audio standards; it is used here only as an AAC-LC decoder. Shipped as source and built on the user's computer. |
| Qt 6.8.3 (Core, Gui, Qml, Quick, Svg, image formats, platform plugins) | LGPL-3.0, dynamically linked libraries the user can replace. `licenses/Qt` holds the license texts and third-party attributions of each module and `SOURCES.txt` the exact source archives and their SHA-256. |
| SDL 3.4.22 (Linux and macOS packages) | Zlib; shared library and headers in `sdl3/`, built by CI from the pinned source. `licenses/SDL3/LICENSE.txt`. |
| FFmpeg libavcodec (Linux) | LGPL-2.1-or-later. Not in any package: the user's computer downloads the pinned FFmpeg 8.1.4 source and compiles a shared, replaceable library with only the H.264 decoder; its license text goes with each session. |
| Clang, binutils and development files of Ubuntu 24.04 (Linux) | Not in any package. The user's computer downloads the pinned packages from Ubuntu's archive into a private folder that keeps each package's `copyright` file. |
| X11 helper libraries (Linux packages): libxcb-cursor, -icccm, -image, -keysyms, -render-util, -util, -xkb, libxkbcommon; on ARM64 also libwebp | MIT/X11 terms, libwebp BSD-3-Clause; shared, from Ubuntu 24.04, each with its `copyright` file under `licenses/`. |
| Python 3.15.3 (embeddable on Windows; python-build-standalone 20261215 on Linux and macOS) | PSF-2.0; `licenses/Python/LICENSE.txt`. The portable build also contains OpenSSL (Apache-2.0), expat, libffi, ncurses (MIT), zlib (Zlib), bzip2, libedit, libmpdec, libuuid, Zstandard (BSD), XZ (0BSD) and SQLite (public domain); `licenses/Python/incorporated-software.rst` holds the texts CPython publishes. |
| CMake 3.31.12 | BSD-3-Clause; `licenses/CMake`. |
| Ninja 1.13.2 | Apache-2.0; `licenses/Ninja/LICENSE.txt`. |
| Microsoft C/C++ runtime DLLs | Distributable code under the Visual Studio license terms; `licenses/Microsoft/Redist.txt`. The Microsoft C++ compiler itself is not redistributable and is installed by the user. |

## Sources and references

| Dependency or reference | Observed license / redistribution boundary |
| --- | --- |
| Jessica PSPRecomp root framework (integrated) | MIT, Copyright 2026 PSPRecomp contributors. Root license/provenance inspected; immutable source and the import-emission patch are locked. No profiles or their dependencies are included. |
| sp00nznet psprecomp | MIT, Copyright 2026 sp00nznet. Retain MIT notice for any future reviewed reuse; no code is included. |
| PSPSDK | Root BSD-style three-clause notice, Copyright 2005 adresd, Marcus R. Brown, James Forshaw, John Kelley and Jesper Svennevid. File/toolchain-specific terms still require review. |
| PPSSPP execution core | GPL v2 text and additional notices, including PSPSDK terms. Technical reference only; no GPL CPU, HLE, renderer or executor is included. |
| Standalone FFmpeg ATRAC files distributed in PPSSPP ext/at3_standalone | A4 approved LGPL-2.1-or-later exception, isolated in a replaceable DLL. Seventeen individually licensed files at the locked revision; PPSSPP compatibility/build/Common files are excluded and replaced by own adapters. |
| hrydgard pspautotests | Root LICENSE.txt contains an unfinished placeholder. No repository-wide permissive grant established; no code, binaries or test media are included. |

See the immutable source links and findings in [the audit](docs/reference-audit.md).
This is an engineering provenance assessment, not a complete legal determination.

Before integration, record the immutable commit, URL, role, exact imported files,
their license/notices, transitive dependency revisions/options, and any excluded
components in deps.lock.json. Review full source provenance; a root MIT label does
not automatically license every asset/profile/tool dependency. Keep original notices
beside reused code and reproduce required binary notices. Any patch series records
ordered patch SHA-256 and verified base/result hashes. Verify sources before building;
do not track a mutable branch as a dependency version.

Permissive licensing compatible with BSD-3-Clause is preferred. A copyleft dependency,
including an FFmpeg configuration, requires a concrete license/distribution review
and maintainer decision before integration. No code from PPSSPP is authorized by
calling it a reference. Proprietary firmware, games, keys and derived translations
remain local regardless of the recompiler's license.

## RetroAchievements

Packages include [NativeAchievements](https://github.com/fabegalo/native-achievements) and [rcheevos](https://github.com/RetroAchievements/rcheevos/tree/v12.5.0). The BSD-3-Clause and MIT notices are under `tools/achievements`.
