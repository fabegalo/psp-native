# Maintainer instructions

Use Ponytail full. Read the affected code and current README before editing.
Use English identifiers and Conventional Commits; communicate in the user's language.
Preserve concurrent changes and originals. Work on main unless instructed otherwise.

## Authorized scope and approval

The initial request approves C++20/CMake, Windows x64 first, later Linux x64/macOS
Apple Silicon, BSD-3-Clause own code, generic offline AOT, all five classic models,
the original firmware/XMB and the seven logical boundaries in docs/architecture.md.
On 2026-12-07 the maintainer approved A1–A3: the pinned Jessica PSPRecomp MIT root
core without title profiles, authentic firmware plus explicit faithful HLE, one
machine process and software GE first. Present alternatives and wait for validation
before NEW architectural choices. Record decisions in docs/architecture.md.
Do not request renewed approval for settled choices or routine fixes.
The maintainer also approved A4 on 2026-12-07: a separate replaceable ATRAC
LGPL-2.1-or-later DLL with corresponding source/notices, and Windows Media
Foundation for H.264. This does not authorize PPSSPP's GPL execution/HLE/GE code.
The maintainer rejected the experimental Direct3D renderer after testing and asked
to restore the previous software renderer and improve its performance. Keep the
software renderer; do not reintroduce Direct3D without a new explicit request.

## Shared architecture

One canonical PSP state owns CPU/Media Engine, memory, caches, clocks, DMA, IRQs,
kernel, GPU, audio, devices, storage and system lifecycle. Original and Native/Enhanced
GPU paths share it. The launcher manages content; original firmware owns XMB.
Do not import another project's local-shell or licensing exceptions.
No per-game ports, address-specific logic replacements, fake services reporting
success, skipped effects, JIT or silent interpreted fallback. Unknown executable
variants stop explicitly; no compilation inside an executing session.
HLE services need explicit approved contracts; HLE never authorizes a fake XMB.

## Implementation and evidence

Follow through to the requested original-software behavior; scaffolding, builds,
synthetic tests and menus do not establish gameplay. Fix the first proven shared
blocker and add focused reusable regressions. Distinguish original reset boot,
direct VSH entry, direct game boot, PCM production, host playback, input, progression,
save/reload and suspend/resume. No model inherits certification from another.
Preserve guest ABI, VFPU edge cases, time, physics, framebuffer effects, CPU/GPU
coherence, callbacks, PRX load/unload generations and cache invalidation.

## Dependencies and data

deps.lock.json separates audit-only references from integrated dependencies. Verify
immutable revisions, per-file licensing, transitive sources and notices before
integration. Upstream patches need base/result hashes and ordered patch hashes;
never silently edit an upstream checkout. PPSSPP GPL code is reference-only unless
the maintainer explicitly approves a licensing change. pspautotests currently has
an unresolved root license; do not vendor its corpus under an assumed BSD license.

Keep authorized firmware, games, keys, generated proprietary code, captures, RAM,
saves and personal state local and ignored. Originals are read-only; persistent
state is revision/model-aware and preserved across HOME, recovery and shutdown.
Validate untrusted file sizes, ranges, paths, hashes and module identities.
Do not execute content-supplied scripts or expose user paths in public evidence.

Reuse incremental builds and installed tools. Bound diagnostics to 1 GiB/200 files
(required source translations and build products are separate from diagnostic dumps)
unless the maintainer approves more. No blanket deletion, unsolicited installations,
force-push, tags, releases or unrelated repository edits. Documentation-only changes
need link/content/diff checks, not fabricated runtime tests or empty build targets.
Keep README translations, docs/architecture.md, docs/reference-audit.md and
docs/testing.md authoritative; avoid per-task reports and duplicated roadmaps.
