<div align="center">

<img src="docs/assets/psp-native-banner.webp" alt="psp-native — PlayStation Portable native AOT and original XMB research concept artwork" width="100%" />

</div>

<sub>Concept artwork, not a screenshot from psp-native. The original XMB/VSH remains a research goal; see the actual implementation status below.</sub>

# psp-native

**Original PlayStation Portable software through static ahead-of-time recompilation.**

[English](README.md) · [Português (Brasil)](README.pt-BR.md) · [Architecture](docs/architecture.md) · [Reference audit](docs/reference-audit.md) · [Validation](docs/testing.md) · [Licenses](THIRD_PARTY_NOTICES.md)

Research project targeting one integrated PSP runtime, generic offline Allegrex/VFPU
AOT and the original firmware/XMB. Own code and documentation: BSD-3-Clause.
Windows x64 is the first target; Linux x64 and macOS Apple Silicon follow.

**Current status: reference audit and architectural proposals only.** No runtime,
recompiler integration, launcher, build target, original firmware boot or gameplay
has been implemented or validated in this repository. No models are certified.
The implementation choices in the architecture document await maintainer approval.

## Required experience

`POWER ON → original firmware → original XMB/VSH → select game → native game → HOME/exit → original XMB`

The PC management launcher will import, identify, prepare and start local content.
Direct boot must use the same machine, service and storage contracts as XMB launch.
The original XMB runs the user's firmware code and resources; no recreated shell.
Suspend/resume remains an explicit integration target, not an existing feature.

The seven shared boundaries match [x360-native](https://github.com/fabegalo/x360-native),
[ps2-native](https://github.com/fabegalo/ps2-native),
[ps3-native](https://github.com/fabegalo/ps3-native),
[xone-native](https://github.com/fabegalo/xone-native),
[megadrive-native](https://github.com/fabegalo/megadrive-native) and
[snes-native](https://github.com/fabegalo/snes-native). Internal hardware and service
implementations remain PSP-specific. Another project's approved exceptions do not
authorize a substitute PSP interface or copyleft integration.

## Hardware scope

PSP-1000, PSP-2000, PSP-3000, PSP Go and PSP Street share one project with distinct
hardware profiles. RAM, UMD, Memory Stick, Go internal storage, firmware generation
and peripherals must remain model-correct. See the [profile matrix](docs/architecture.md#hardware-profiles).

Allegrex/VFPU, Media Engine, GE/display, memory/caches/DMA, IRQs/timers,
kernel/threads/PRX/NIDs, audio/video, controls, UMD, saves and flash are required
components. Listing a component here does not mean it is implemented.

## Execution contract

Original modules are prepared offline into compiled native artifacts. No JIT or
silent interpreter fallback. Modified executable memory requires verified prepared
variants and coherent invalidation; an unknown variant stops explicitly. Fixes
belong to shared components rather than individual game ports.

Import, module discovery, code generation, compilation, menu output and gameplay
are separate evidence levels. The first functional milestone requires original
software progression with guest-produced video, audible audio and working input.
The next is original XMB → prepared game → HOME → original XMB with persistent saves.

## Content and dependencies

Supply your own authorized firmware and software locally. No firmware, games,
keys, dumps, saves or proprietary translations are distributed. There are no
integrated third-party dependencies yet. [deps.lock.json](deps.lock.json) records
audited reference revisions separately from approved build dependencies.
PPSSPP is a technical reference, not the execution engine or an imported GPL runtime.

There are no build/run commands yet because no executable exists. Approval of the
concrete [architecture proposals](docs/architecture.md#decisions-awaiting-approval)
precedes runtime integration; an empty CMake target would not establish functionality.
