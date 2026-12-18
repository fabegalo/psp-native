<div align="center">

<img src="docs/assets/psp-native-banner.png" alt="psp-native — PlayStation Portable native AOT and original XMB research concept artwork" width="100%" />

</div>

<sub>Concept artwork, not a screenshot from psp-native. The original XMB/VSH runs only in development builds, not in the published package; see the actual implementation status below.</sub>

# psp-native

**Original PlayStation Portable software through static ahead-of-time recompilation.**

[English](README.md) · [Português (Brasil)](README.pt-BR.md) · [Architecture](docs/architecture.md) · [Reference audit](docs/reference-audit.md) · [Validation](docs/testing.md) · [Licenses](THIRD_PARTY_NOTICES.md)

Research project targeting one integrated PSP runtime, generic offline Allegrex/VFPU
AOT and the original firmware/XMB. Own code and documentation: BSD-3-Clause.
Windows x64 is the first target; Linux x64 and macOS Apple Silicon follow.

**Current status: technical preview 0.1.0-preview.1 (Windows x64).** One title has
been played from its original executable: LEGO Batman (ULUS10380), booted directly on the
PSP-1000 profile, reaches its original intro, movies, menus and Gotham gameplay with audio,
controls and the grappling hook. With this package's defaults its Gotham gameplay ran at
about 15–19 fps on the automated route, and at 23–27 fps with the opt-in direct GE reads,
while other programs kept 6–10 host cores busy; quieter runs with direct reads reached
29–30 fps ([evidence](docs/testing.md#observed-integration-evidence)). This is not full-game
compatibility: complete progression, save/reload, suspend/resume, other models and the
original firmware/XMB are not qualified. **This package does not start the original XMB**; the
launcher manages content and never imitates it.

**Development builds (not in the package).** On `main`, the developer probe `check-prx --start-vsh`
enters the user's own 6.61 (01g) VSH directly, not from POWER ON. The original XMB renders,
navigates and plays its sounds, starts God of War: Chains of Olympus from its disc, and HOME
returns to the XMB for the next launch in the same process. Its combat reached a median of about
30 presented frames per second on a quiet host (frame times 33/39/43 ms at the median, 95th and
99th percentiles), and less while other programs load the CPU
([evidence](docs/testing.md#observed-integration-evidence)). This path needs a source build, your
own firmware and a VSH index decrypted outside psp-native, and is not qualified.

## Download and install

Download `psp-native-0.1.0-preview.1-windows-x64.zip` from
[GitHub Releases](https://github.com/fabegalo/psp-native/releases) and compare it with the
SHA-256 that GitHub shows beside it. Extract it to any folder and run `psp-native.exe`; nothing is
installed and the folder is never written. Library, settings, preparations, the Memory Stick
and saves live in `%LOCALAPPDATA%\psp-native`, so a newer package can replace the old folder.
Windows x64 is the only published platform: the session's window, audio, input and video
adapters exist only there. CI builds and tests the other five targets as unpublished
candidates, which have not been validated on their systems (see [release notes](docs/releases/0.1.0-preview.1.md)).

## Requirements

- Windows 10 or 11, x64; a CPU with four or more cores (the GE thread and raster lanes run
  beside the guest CPU). An XInput gamepad is optional.
- Microsoft C++ Build Tools (Visual Studio 2022 or later, "Desktop development with C++"
  with a Windows SDK). Every game is compiled on your computer, and Microsoft does not allow
  its compiler to be redistributed. **Diagnostics** shows what is missing and can start the
  Microsoft installer through winget, only after you confirm it. Python, CMake and Ninja are
  included in the package.
- About 1.5 GB of free disk space for the shared build cache and each prepared game
  (LEGO Batman: 1.1 GB in total).

## Preparing and playing a game

<p align="center">
<img src="docs/assets/screenshots/launcher-home.en.png" alt="psp-native launcher home" width="49%" />
<img src="docs/assets/screenshots/launcher-library.en.png" alt="psp-native launcher library" width="49%" />
</p>

<sub>Launcher screenshots (release package, owned synthetic test content).</sub>


1. **Library → Import…** a UMD ISO, PBP, ELF or PRX that you dumped yourself.
   The launcher identifies it without changing the original file.
2. **Prepare** runs every step automatically: identification, module extraction, analysis,
   offline Allegrex/VFPU translation, native compilation and linking. Progress shows each
   stage; the first preparation of a game is long (LEGO Batman: about two hours with six
   compiler jobs on a 16-thread CPU under background load) and later ones reuse the verified result. A failed step stops with its reason and can be retried.
3. **Play** starts a native session; closing its window ends it. Code is never compiled
   during a session and an unknown executable variant stops explicitly.

Settings for the next session: **PSP models** (only PSP-1000 is functional),
**Video & audio** (window scale, volume, GE on its own thread or synchronous for diagnosis,
raster lanes, optional frame captures) and **Settings** (preparation optimization and jobs).

## Controls

| PSP | Keyboard (default) | XInput gamepad |
| --- | --- | --- |
| D-pad | Arrow keys | D-pad |
| Analog stick | I / K / J / L | Left stick |
| Cross / Circle / Square / Triangle | Z / X / A / S | A / B / X / Y |
| L / R | Q / W | LB / RB |
| START / SELECT | Enter / Shift | Start / Back |
| HOME (the game's own exit request) | Esc | — |

Keyboard keys can be remapped in **Controls**; F8 is reserved (raster lanes on/off).

## Saves and updates

Saves stay on the model's virtual Memory Stick (`%LOCALAPPDATA%\psp-native\state\psp-1000\ms0`).
**Saves** lists them per game, exports a copy to a folder and imports one; an import never
overwrites silently, it keeps the previous save under `save-backups`. **About** checks GitHub
for a newer release of the chosen channel and opens its page; it never downloads or installs.

## Compatibility

| Software | Executable | Result in this preview |
| --- | --- | --- |
| LEGO Batman (ULUS10380, USA) | plain ELF | Direct boot on PSP-1000: intro, movies, menus, Gotham gameplay with audio, controls and grappling hook; about 15–19 fps on the automated route with the default checked GE reads, 23–27 fps with the opt-in direct reads (both under heavy background load). Not certified to the end of the game. |
| God of War: Chains of Olympus (UCUS98653, USA 1.00) | encrypted EBOOT | Optional offline container preparation with an external tool (below); native initialization passes eDRAM setup and reaches original audio PRX loading, which is not implemented. No game frames or gameplay yet. |
| God of War: Ghost of Sparta | encrypted EBOOT | Identified; offline preparation and native execution untested. |
| Original firmware / XMB | 6.61 update PBP | Stored and identified; does not boot from this package. |

Other titles are untested: a successful import or preparation is not compatibility evidence.
The table describes the package; development builds go further, as described above.

## Troubleshooting

- *Missing preparation tools*: open **Diagnostics**, install the C++ Build Tools, then **Check again**.
- *Encrypted executable*: offline preparation can use the separately installed
  [pspdecrypt 1.0 Windows tool](https://github.com/John-K/pspdecrypt/releases/tag/1.0)
  (GPLv3; [corresponding source](https://github.com/John-K/pspdecrypt/tree/e1c1dd6adccc84e0b95c0036d5343237fb06d7d5)).
  Set `PSP_NATIVE_DECRYPT_TOOL` to the absolute path of its `pspdecrypt.exe` before
  opening the launcher or running the CLI, then scan/import the game again. Only the verified official 1.0 Windows
  executable is accepted; psp-native does not download or bundle it. This prepares
  the boot module from your own original locally and does not establish compatibility.
- *Firmware cannot boot*: firmware packages are stored and identified, but the original
  firmware/XMB does not run in this preview. The developer VSH probe prefers
  `flash0:/vsh/etc/index_01g.dat` decrypted outside psp-native (for example from your own
  console): `prepare-prx --vsh-set FLASH0 --decrypted-index index_01g.dat` checks its model,
  size, structure and release against the original container, which stays untouched, and keeps
  it with a SHA-256 receipt in local data. Without it, the same installation's
  `vsh/etc/version.txt` is used provisionally when its release, size and structure match.
- *Slow session*: close other heavy programs, keep the GE on its own thread and raster lanes on
  auto; the synchronous GE is for diagnosis and is slower. The faster direct GE reads remain an
  unqualified candidate: set the environment variable `PSP_NATIVE_GE_READS=direct` before
  opening the launcher to try them, and report differences in the image.
- *A session stops with a reason*: the log in the job panel names the unimplemented contract;
  [report it](https://github.com/fabegalo/psp-native/issues) without attaching games, firmware
  or captures of commercial content.

## Required experience

`POWER ON → original firmware → original XMB/VSH → select game → native game → HOME/exit → original XMB`

The PC management launcher imports, identifies, prepares and starts local content.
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

## Build from source

Requirements: Git, PowerShell 7, Python 3.10+, CMake 3.24+, Ninja and Visual Studio 2022
or later C++ Build Tools with the Windows SDK; Qt 6.8 for the launcher. No toolchain is
installed automatically. In an x64 developer shell:

```powershell
./scripts/bootstrap.ps1
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_PREFIX_PATH=<Qt 6.8 msvc2022_64>
cmake --build build --config Release --parallel 3
ctest --test-dir build -C Release --output-on-failure
python scripts/psp.py play content/games/your-game.iso
```

`scripts/psp.py` (`identify`, `import`, `prepare`, `play`) is the same automation the
launcher drives; preparations use their own Ninja build under `.local/build`. Put local games
in `content/games`, homebrew in `content/homebrew` and firmware in `content/firmware`; these
folders are ignored. The importer accepts files, not directory trees; encrypted/compressed
boot entries require the optional tool above, and PSAR firmware extraction remains
unsupported. `python scripts/psp.py --help` lists
session options (`--seconds` limits a measured run; `--ge sync`, `--lanes`, `--captures`).
`scripts/package.py` stages a release package outside the source tree and
`scripts/verify_package.py` checks one; see [release process](docs/testing.md#release-packages).

For automated original-menu navigation, set `PSP_NATIVE_INPUT_FILE` before starting
the session. The opt-in controller adapter accepts timed PSP button/analog holds
without desktop focus; normal keyboard/gamepad input resumes when the hold expires.
See [controller automation](docs/testing.md#controller-automation) for the local command
format and `scripts/send-input.ps1`. It does not change original game logic.

The launcher and `scripts/psp.py` default to automatic preparation (`--optimization auto`).
They prefer a verified Release library, then a verified Diagnostic library. A new
build uses Diagnostic (`/Od /Ob0`) with MSVC compiling up to 32 generated files per
batch. Select Release (`/O2`) for a longer build that may run faster. Saved choices
are preserved. The receipt records the actual mode. A
dependency-lock change requires a new preparation; existing libraries and receipts are
preserved rather than relabeled. See the [approved architecture](docs/architecture.md#approved-decisions)
and [acceptance criteria](docs/testing.md).
