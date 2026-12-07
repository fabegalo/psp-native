# Third-party notices and dependency policy

Own code and documentation use [BSD-3-Clause](LICENSE). The approved MIT PSPRecomp
root core is fetched locally by bootstrap and linked by the offline tools and
prepared modules. Its notice is retained in [licenses/PSPRecomp-MIT.txt](licenses/PSPRecomp-MIT.txt).
No game profile, firmware, proprietary generated corpus or executable is distributed.

A4 was approved on 2026-12-07. The separate, replaceable `psp_atrac` DLL contains
the explicitly LGPL-2.1-or-later ATRAC3/ATRAC3+ decoder files listed and hashed in
deps.lock.json. Their original copyright/license headers remain intact. Full license:
[ATRAC LGPL 2.1](licenses/ATRAC-LGPL-2.1.txt). Corresponding source and build instructions:
[ATRAC source](third_party/atrac/README.md). The BSD host adapters do not statically
embed the decoder into the console executor. Users may replace the compatible DLL
and rebuild its complete source. No firmware or codec keys are included.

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
