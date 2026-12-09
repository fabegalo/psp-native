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

**Current status: native runtime integration; no gameplay qualification.** The C++20
importer and approved MIT PSPRecomp core prepare ELF/PRX modules offline. A bounded
native session executes LEGO Batman's original startup through thread/memory/HLE
and graphics initialization. A single machine now owns initial kernel, media,
GE, display, audio and controller services; unimplemented contracts stop explicitly.
The separate ATRAC DLL and Windows H.264 backend decode authorized original media
in codec checks. The original legal screen, 3D DC intro and animated LEGO Batman
title screen have been visually inspected. New Game reaches the original movie,
chapter introduction and first playable Gotham street with its original HUD and
characters. Guest-driven ATRAC playback produces nonzero PCM consumed
by the Windows audio queue, and the maintainer confirmed audible output. Active
controller samples reach original code, and the maintainer confirmed working controls.
The maintainer confirmed reaching gameplay and reported very slow execution.
Sustained correctness and performance remain integration requirements. Firmware/XMB execution
and all-model support remain unqualified. A1–A4 were approved on 2026-12-07.
The later optimization/Direct3D experiment produced reported image corruption
without a demonstrated gameplay speedup. Direct3D has been removed, and the prior
software runtime and diagnostic `/Od /Ob0` AOT library have been restored.
The restored software path again reaches the original Gotham gameplay with
recognizable HUD, scenery and characters. The maintainer confirmed gameplay and
continued slowness. A shared GE return-type bug was then reproduced and fixed:
negative signed-short vertices had been promoted to huge unsigned coordinates.
Software memory views, CPU row workers and batched scanout are opt-in candidates.
One original-scene comparison reduced GE work per list by about 12%; it does not
establish full-speed gameplay. The `/O2` AOT candidate with the corrected renderer
now reaches original Gotham gameplay/HUD through automated menu navigation; timed
analog holds and cross visibly move Batman and produce a jump. Checked wide CPU
reads, sampling with matching texture filters and bounded Windows message polling reduce measured
host costs; the updated runtime again reaches interactive gameplay by automation.
Per-component cost reports and per-draw GE state snapshots lowered measured GE cost per
frame. Host audio now follows the device playback position and PES timestamps stay with
the access unit they belong to, so the original intro movie presents about 30 decoded
pictures per second with real-time ATRAC audio. Row-parallel batches of small draws halved
GE time per list in the Gotham street's in-engine intro cutscene, which rose from about 9 to
14 fps. Generated units now span 4 KiB because MSVC skipped its optimizer for 16 KiB units;
guest CPU time per list there fell by more than half, reaching about 17 fps. Four further
SDK patches, CLUT versions that keep the raster queue across palette reloads and shorter
final raster chunks raised that intro to about 19 fps with four raster lanes; eight lanes,
which rasterize one batch while the GE decodes the next, reach about 24 fps. Actual walking
gameplay in the street after that intro ran at about 15–16 fps with eight lanes after
vectorized skinning and cached per-vertex triangle setup. With the batched draws' geometry
also transformed on the lanes, an audio lock no longer blocking the machine thread and
idle sleeps that end at the next guest deadline, stationary and walking gameplay reach
about 21 fps and the intro about 26–27 fps. Executing display lists on a GE thread beside
the guest CPU (A6) raised automated stationary and walking gameplay to about 29–30 fps.
Line primitives, which the grappling hook draws, now rasterize by the diamond-exit rule;
the maintainer confirmed the hook works in play. Original gameplay speed has not been reached.
Performance and sustained correctness remain unresolved.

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
keys, dumps, saves or proprietary translations are distributed. The MIT PSPRecomp
core is pinned with verified source and patch hashes. [deps.lock.json](deps.lock.json)
separates integrated dependencies from audit-only references.
PPSSPP's GPL execution/HLE/GPU core remains reference-only. A4 explicitly approves
the separately licensed LGPL ATRAC files in a replaceable DLL and the Windows
Media Foundation H.264 API; see [third-party notices](THIRD_PARTY_NOTICES.md).

## Build and prepare

Requirements: Git, PowerShell 7, CMake 3.24+ and Visual Studio 2022 C++ Build Tools
with the Windows SDK. No toolchain is installed automatically. In a developer shell:

```powershell
./scripts/bootstrap.ps1
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel 3
ctest --test-dir build -C Release --output-on-failure
./scripts/import.ps1 -Source 'content/games/your-game.iso'
./scripts/prepare.ps1 -Module '<ELF path reported by import>'
cmake --build build --config Release --target psp-session
./build/Release/psp-session.exe '<prepared-directory>/module.elf' 'content/games/your-game.iso'
```

Put local games in `content/games`, optional homebrews in `content/homebrew` and
firmware in `content/firmware`; bootstrap creates these ignored directories.
Inspection/extraction are also available through `build/Release/psp-native.exe`.
The importer currently accepts files, not directory trees. Encrypted/compressed
entries and PSAR firmware extraction remain explicit unsupported preparation cases.
Native bring-up sessions default to a 60-second diagnostic limit; set
`PSP_NATIVE_SESSION_SECONDS` to an integer from 1 to 3600 for a longer measured run.
They require
the exact module compiled into the executable. A supplied ISO must contain that
same original module. Session startup or an opened host audio device is not a
playability result. See the
[approved architecture](docs/architecture.md#approved-decisions) and [acceptance criteria](docs/testing.md).

For automated original-menu navigation, set `PSP_NATIVE_INPUT_FILE` before starting
the session. The opt-in controller adapter accepts timed PSP button/analog holds
without desktop focus; normal keyboard/gamepad input resumes when the hold expires.
See [controller automation](docs/testing.md#controller-automation) for the local command
format and `scripts/send-input.ps1`. It does not change original game logic.

Offline preparation defaults to `-Optimization release` for `/O2`, with
`-Optimization diagnostic` available for `/Od /Ob0`. The selected mode is
recorded in the new receipt. A dependency-lock change requires a new preparation;
existing libraries and receipts are preserved rather than relabeled.
