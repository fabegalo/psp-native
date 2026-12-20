# psp-native

[Português (Brasil)](README.pt-BR.md) · [Setup guide](https://fabegalo.github.io/native-projects/tutorials/#psp-native) · [Test results](docs/testing.md)

Run PlayStation Portable software on Windows x64 by compiling Allegrex code locally with PSPRecomp.

<p align="center">
  <img src="docs/assets/screenshots/launcher-home.en.png" alt="Launcher home" width="49%" />
  <img src="docs/assets/screenshots/launcher-library.en.png" alt="Library with test content" width="49%" />
</p>

*The launcher and library with synthetic test content.*

## Compatibility

LEGO Batman reached Gotham with sound and controls on the PSP-1000 profile. Development builds also reached the original XMB and combat in Chains of Olympus. Full games remain unverified.

## Build from source

The Windows preview is built from source. Install Visual Studio 2022 C++ Build Tools with the Windows SDK and follow the build instructions below.

<details>
<summary>Build commands</summary>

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

Optional [RetroAchievements SDK](https://github.com/fabegalo/ps2-native/tree/6b54665d69bfaf8d7f33fbc2d7c097aa05721391/integrations/retroachievements) (Windows x64 Release). Configure the launcher and the session's Ninja build with
`-DNativeAchievements_DIR=<SDK>`, adding `"-DCMAKE_PROJECT_psp_native_INCLUDE=$PWD/scripts/achievements.cmake"` to the session build.
Sign in under **Settings → RetroAchievements → Account** for casual play from supported original ISOs.
The XMB, timed runs and input scripts stay offline. Sign out to disable.

`scripts/psp.py` (`identify`, `import`, `prepare`, `play`) is the same automation the
launcher drives; preparations use their own Ninja build under `.local/build`. Put local games
in `content/games`, homebrew in `content/homebrew` and firmware in `content/firmware`; these
folders are ignored. The importer accepts files, not directory trees; encrypted/compressed
boot entries require the optional tool above, and PSAR firmware extraction remains
unsupported. `python scripts/psp.py --help` lists
session options (`--seconds` limits a measured run; `--ge sync`, `--lanes`, `--captures`).
`scripts/package.py` stages a release package outside the source tree and
`scripts/verify_package.py` checks one; see [release process](docs/testing.md#release-packages).

On **Home**, choose **Insert disc** for one ISO, then **Start PSP**.
Choose **Game → UMD** in the original menu. To boot without a game,
choose **Eject** first. If needed, select your extracted 6.61 `flash0`
folder under **Console**.

The launcher prepares missing modules before starting the PSP. **Menu only**
means the disc is readable but the executable requested by the firmware is
not available in the verified catalog. Direct launch remains available in
the CLI. Persistent console data lives in `state/console`.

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

</details>

1. Open **Library** and import your own UMD ISO, PBP, ELF or PRX.
2. Select **Prepare**. Allow about 1.5 GB for the build cache and the prepared game.
3. Use **Play** to launch a supported title. Check **Diagnostics** if a dependency is missing.

Use only files you have permission to use. Games, console firmware and keys are not included.

<details>
<summary>Controls and saves</summary>

| PSP | Keyboard (default) | XInput gamepad |
| --- | --- | --- |
| D-pad | Arrow keys | D-pad |
| Analog stick | I / K / J / L | Left stick |
| Cross / Circle / Square / Triangle | Z / X / A / S | A / B / X / Y |
| L / R | Q / W | LB / RB |
| START / SELECT | Enter / Shift | Start / Back |
| HOME | Esc | Press the right stick (R3) |

Keyboard keys can be remapped in **Controls**; F8 is reserved (raster lanes on/off).

Saves stay on the model's virtual Memory Stick (`%LOCALAPPDATA%\psp-native\state\psp-1000\ms0`).
**Saves** lists them per game, exports a copy to a folder and imports one; an import never
overwrites silently, it keeps the previous save under `save-backups`. **About** checks GitHub
for a newer release of the chosen channel and opens its page; it never downloads or installs.

</details>

[Architecture](docs/architecture.md) · [Evidence](docs/testing.md) · [References](docs/reference-audit.md) · [BSD-3-Clause](LICENSE) · [Third-party notices](THIRD_PARTY_NOTICES.md)
