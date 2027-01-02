# psp-native

[Português (Brasil)](README.pt-BR.md) · [Setup guide](https://fabegalo.github.io/native-projects/tutorials/#psp-native) · [Test results](docs/testing.md)

Run PlayStation Portable software on Windows, Linux and macOS by compiling Allegrex code locally with PSPRecomp.

<p align="center">
  <img src="docs/assets/screenshots/lego-batman.png" width="49%" alt="Batman and Robin on the streets of Gotham" />
  <img src="docs/assets/screenshots/chains-of-olympus.png" width="49%" alt="Kratos fighting in Attica" />
  <br />
  <sub>LEGO Batman and God of War: Chains of Olympus on the PSP-1000 profile in Windows x64.</sub>
</p>

## Compatibility

LEGO Batman, GTA: Vice City Stories and Chains of Olympus have reached gameplay from the original XMB on the PSP-1000 profile. The PSP-2000, PSP-3000 and PSP Street profiles open their own XMB menus and have started LEGO Batman and returned from it. The PSP Go profile opens its XMB menus; without a UMD drive it takes no disc, so no game starts from them; four disc games have run on its hardware profile only through a diagnostic start. Full games remain unverified. Those runs were on Windows x64; Linux x64 has started the original XMB and played LEGO Batman's opening movie, and Windows ARM64, Linux ARM64 and macOS have only run the automated tests. On Linux and macOS, saving through the original dialog and protected disc files are not available yet. Each [release](https://github.com/fabegalo/psp-native/releases) lists what was measured.

## Install

Download the package for your system from [Releases](https://github.com/fabegalo/psp-native/releases) and extract it anywhere. Preparing a game compiles it on your computer; the launcher installs the tools for that when you choose **Install tools**:

- **Windows x64 and ARM64:** downloads the LLVM compiler (about 900 MB) and opens Microsoft's C++ Build Tools installer if they are missing. You accept Microsoft's license and the administrator prompt there.
- **Linux x64 and ARM64** (Ubuntu 24.04, Debian 13 or another desktop with glibc 2.39 or later): downloads a private compiler (about 90 MB) into your user folder. The system is not changed and no password is asked.
- **macOS 14.4 or later:** opens Apple's Command Line Tools installer if they are missing. The app is not notarized: before opening it the first time, run `xattr -dr com.apple.quarantine` on the extracted folder.

`python scripts/psp.py tools` does the same without the launcher.

## Build from source

<details>
<summary>Build commands</summary>

Windows builds use Git, PowerShell 7, Python 3.10+, Ninja and the Windows SDK
and C++ libraries from Visual Studio 2022 or later. The launcher needs Qt 6.12.1.
The first build or game preparation installs LLVM 23.1.7 in your user folder after a SHA-256
check. Both use the same clang-cl and lld-link. A Linux or macOS checkout uses the
system's Clang and needs SDL 3.2 or later for the window (`-DCMAKE_PREFIX_PATH="<Qt>;<SDL3>"`);
on Linux also `libavcodec-dev`, `libssl-dev` and `zlib1g-dev`.
Run `python scripts/cmake_tool.py` to provision the verified CMake 4.5.2 and CTest in
the checkout and print their bin directory. Release packages already include CMake.
In an x64 developer shell:

```powershell
./scripts/bootstrap.ps1
$env:PATH = "$(python scripts/cmake_tool.py);$env:PATH"
python scripts/bootstrap_qt.py windows-x64 --root .local/qt --cache .local/release-cache
python scripts/configure_windows.py -S . -B build/llvm -G Ninja -DCMAKE_BUILD_TYPE=Release -DPSP_NATIVE_LAUNCHER=ON "-DCMAKE_PREFIX_PATH=$PWD/.local/qt/windows-x64"
cmake --build build/llvm --parallel 3
ctest --test-dir build/llvm --output-on-failure
python scripts/psp.py prepare content/games/your-game.iso --flash0 content/firmware/EBOOT.PBP
python scripts/psp.py play content/games/your-game.iso --flash0 content/firmware/EBOOT.PBP
```

For builds with [NativeAchievements](https://github.com/fabegalo/native-achievements), install its Release SDK for the target OS and architecture. Configure the launcher and the session's Ninja build with
`-DNativeAchievements_DIR=<SDK>`, adding `"-DCMAKE_PROJECT_psp_native_INCLUDE=$PWD/scripts/achievements.cmake"` to the session build.

`scripts/psp.py` (`identify`, `import`, `prepare`, `play`) is the same automation the
launcher drives; preparations use their own Ninja build under `.local/build`. Put local games
in `content/games`, homebrew in `content/homebrew` and firmware in `content/firmware`; these
folders are ignored. The importer accepts files, not directory trees. Installing the system
update and preparing a protected EBOOT.BIN use the separate
[pspdecrypt 1.0](https://github.com/John-K/pspdecrypt) (GPLv3, not included). The first use
downloads it from its own release (768 KB) into the user's `tools` folder; only the pinned
executable is accepted. On Linux and macOS it downloads the same version's source, checks it and
compiles it on your computer. On Windows, `PSP_NATIVE_DECRYPT_TOOL` selects your own copy. `python scripts/psp.py --help` lists
session options (`--seconds` limits a measured run; `--ge sync`, `--lanes`, `--captures`).
`scripts/package.py` stages a release package outside the source tree and
`scripts/verify_package.py` checks one; see [release process](docs/testing.md#release-packages).

Add the official 6.61 update for every model except the PSP Go (`EBOOT.PBP`) in **Console**: the first start installs the PSP system from it. The PSP Go has its own 6.61 update. No extracted flash0 is needed. In the library, **Prepare** a game before using **Insert disc**. Select **Start PSP** and choose **Game → UMD**. Eject the disc to start the PSP with an empty drive. A direct-only boot module cannot be inserted.

Windows, Linux and macOS packages built from this revision include [NativeAchievements](https://github.com/fabegalo/native-achievements). Sign in under **Settings → RetroAchievements → Account** for casual play on supported original ISOs. Linux uses the desktop Secret Service for tokens. The XMB, timed runs and input scripts stay offline. Sign out to disable.

For automated original-menu navigation, set `PSP_NATIVE_INPUT_FILE` before starting
the session. The opt-in controller adapter accepts timed PSP button/analog holds
without desktop focus; normal keyboard/gamepad input resumes when the hold expires.
See [controller automation](docs/testing.md#controller-automation) for the local command
format and `scripts/send-input.ps1`. It does not change original game logic.

The launcher and `scripts/psp.py` default to automatic preparation (`--optimization auto`).
They prefer a verified Release library, then a verified Diagnostic library. A new
build uses Diagnostic (`/Od /Ob0`), compiling up to 32 generated files per batch.
Select Release (`/O2`) for a longer build that may run faster. Preparation runs one
compiler per logical CPU while free memory allows (`--jobs` overrides it). Saved choices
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
| Slide the screen (PSP Go) | F9 | — |

Keyboard keys can be remapped in **Controls**; F8 is reserved (raster lanes on/off).

Saves stay on the model's virtual Memory Stick (`%LOCALAPPDATA%\psp-native\state\<model>\ms0`).
**Saves** lists them per game, exports a copy to a folder and imports one; an import never
overwrites silently, it keeps the previous save under `save-backups`. **About** checks GitHub
for a newer release of the chosen channel and opens its page; it never downloads or installs.

</details>

[Architecture](docs/architecture.md) · [Evidence](docs/testing.md) · [References](docs/reference-audit.md) · [BSD-3-Clause](LICENSE) · [Third-party notices](THIRD_PARTY_NOTICES.md)
