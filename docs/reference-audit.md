# Reference audit

Audit date: 2026-12-07. This is a source/documentation audit, not independent execution
or a complete correctness/security/license certification. Revisions are pinned in
[deps.lock.json](../deps.lock.json). Upstream claims are distinguished from inspected behavior.

## Comparison

| Reference | Architecture and translation | Runtime, services and output | Integration assessment |
| --- | --- | --- | --- |
| [PPSSPP](https://github.com/hrydgard/ppsspp/tree/f724f8626abc2885891fb7e373f70a0e41577be0) | Integrated emulator with MIPS interpreter/JIT infrastructure, Allegrex/VFPU semantics and multiple GPU implementations; not an offline AOT executor. | Broad kernel/NID HLE, module lifecycle, GE/display, audio, storage and input. MediaEngine.cpp uses FFmpeg APIs; that class is not proof of executing the physical ME CPU. | Technical oracle only. Its GPL code cannot become BSD-only project code by translation or renaming. Per-file permissive material would need its own verified provenance. |
| [jessicanataliagta/PSPRecomp](https://github.com/jessicanataliagta/PSPRecomp/tree/f6e7d415c7f447b934cc3865a31eb725f353d659) | MIT C++20 core; ELF32/PRX loading and relocations, decoder/analyzer, C++ AOT, address dispatch, GPR/FPR/VFPU state and prefix helpers. | Core has import registration and memory, but its architecture assigns HLE, scheduling integration, renderer/audio/input and native replacements to title profiles. First advertised profile: GTA Vice City Stories. | Recommended candidate for a core evaluation, not an approved or complete generic PSP runtime. Do not import the VCS profile, its generated proprietary corpus, game addresses or replacements. |
| [sp00nznet/psprecomp](https://github.com/sp00nznet/psprecomp/tree/14749c1f9a94cecf55070d676ce80bc61cf49a5f) | MIT C11 toolkit, Allegrex-to-C emitter, container reader, VFPU helpers, address dispatch and a runtime consumed by per-game hosts. | Includes partial HLE, software GE rasterizer and opt-in cooperative host threads. README reports WTF microgame progression, but this audit did not reproduce it. Source discards audio output; module startup contains title-proven fixed addresses; unknown operations may continue. | Useful independent reference and possible source of individually reviewed MIT components. Adopting the runtime unchanged would violate requested generic execution, fidelity and explicit-failure contracts. |
| [PSPSDK](https://github.com/pspdev/pspsdk/tree/36472d406d8428c71247bfeb037b994c0c094750) | SDK targeting real PSP, not a PC runtime or recompiler. Headers, import stubs, PRX startup/linking and samples document ABI and API surfaces. | GU emits GE commands on PSP; API declarations are not host implementations. Useful for independently built homebrews and hardware observations. | Root BSD-style three-clause license is permissive; inspect every imported file and tool dependency rather than assuming the whole development toolchain has that license. |
| [Requested pspdev/pspautotests](https://github.com/pspdev/pspautotests) | Requested URL returned GitHub 404. | Public working upstream found at [hrydgard/pspautotests](https://github.com/hrydgard/pspautotests/tree/e614d1e058b931a2a728923e71456ddf37449516): PSP test sources, executables and expected output. | Root LICENSE.txt is only an unfinished placeholder, not a permissive grant. No corpus is vendored. Individual test rights and assets need resolution before redistribution. |

## Concrete findings affecting the design

1. **Continuing past unsupported CPU operations is unsafe.** In sp00nznet's
   [src/traps.c](https://github.com/sp00nznet/psprecomp/blob/14749c1f9a94cecf55070d676ce80bc61cf49a5f/src/traps.c),
   psp_syscall and psp_unimplemented print bounded diagnostics, increment counters
   and return. The emitter calls them for untranslated operations. These paths
   would need real dispatch or an explicit stop; a counter is not implementation.
2. **Audio blocks are not audible sound.** Its
   [src/hle/misc.c](https://github.com/sp00nznet/psprecomp/blob/14749c1f9a94cecf55070d676ce80bc61cf49a5f/src/hle/misc.c)
   output routine increments a counter without consuming the sample buffer.
   The same file has successful no-op callbacks/power services. Its
   [src/module.c](https://github.com/sp00nznet/psprecomp/blob/14749c1f9a94cecf55070d676ce80bc61cf49a5f/src/module.c)
   uses fixed startup stack/TCB/reentrancy addresses justified by one title.
3. **Partial GE must not masquerade as fidelity.** Its
   [src/hle/ge.c](https://github.com/sp00nznet/psprecomp/blob/14749c1f9a94cecf55070d676ce80bc61cf49a5f/src/hle/ge.c)
   documents missing near-plane clipping, drops affected primitives and tracks
   unknown commands. An initial rasterizer cannot inherit a fidelity claim from
   drawing a scene. Effects, list synchronization, callbacks and memory visibility
   require independent coverage.
4. **The C++20 core needs generalization, not a title host transplant.** Jessica's
   [architecture](https://github.com/jessicanataliagta/PSPRecomp/blob/f6e7d415c7f447b934cc3865a31eb725f353d659/docs/ARCHITECTURE.md)
   deliberately puts game integration in profiles. Its
   [ELF loader](https://github.com/jessicanataliagta/PSPRecomp/blob/f6e7d415c7f447b934cc3865a31eb725f353d659/src/elf32.cpp)
   rejects PBP/encrypted ~PSP inputs, so a generic content layer must prepare them
   separately. Its [cache policy](https://github.com/jessicanataliagta/PSPRecomp/blob/f6e7d415c7f447b934cc3865a31eb725f353d659/include/psprecomp/codegen_policy.hpp)
   treats CACHE as a no-op in coherent host memory. That is insufficient evidence
   for original cache visibility or AOT invalidation of modified executable pages.
5. **VFPU support is not VFPU equivalence.** Both candidates implement vector
   operations/prefixes. Neither inspection nor decoder coverage establishes all
   aliasing, prefix consumption, NaN/denormal, saturation, rounding, conversion,
   matrix/transcendental and exception behavior on real Allegrex. Differential
   tests must cover these before fidelity claims; avoid host fast-math assumptions.
6. **The physical Media Engine is a separate CPU contract.** The
   [hardware documentation](https://www.psdevwiki.com/psp/Media_Engine) describes a
   second MIPS CPU with COP0/COP1 and VME interactions. Do not repeat the simplified
   single-CPU description in sp00nznet's README or give the ME the main CPU's VFPU
   automatically. A codec HLE service does not establish ME firmware execution.
7. **Original VSH execution is now a documented reference path.** PPSSPP's
   [XMB guide](https://www.ppsspp.org/docs/getting-started/how-to-run-the-xmb/)
   describes launching user-supplied firmware and returning from supported content;
   it labels the feature for 1.21/development builds. This is evidence that authentic
   VSH plus selective HLE is a viable architecture to study, not proof of reset/IPL
   boot or our own XMB→retail PSP game→HOME cycle. Its
   [module loader](https://github.com/hrydgard/ppsspp/blob/f724f8626abc2885891fb7e373f70a0e41577be0/Core/HLE/sceKernelModule.cpp)
   tracks VSH module startup and arguments across LoadExec resets. We must specify
   equivalent observable contracts independently, without copying GPL code.
8. **Codec licensing requires a separate integration decision.** PPSSPP's
   [MediaEngine.cpp](https://github.com/hrydgard/ppsspp/blob/f724f8626abc2885891fb7e373f70a0e41577be0/Core/HW/MediaEngine.cpp)
   uses libavcodec/libavformat. Neither AOT candidate supplies demonstrated generic
   ATRAC/video/ME fidelity here. No FFmpeg build or other copyleft codec is selected
   implicitly; exact configuration, license and distribution obligations require
   review and explicit approval if outside the permissive policy. A4 subsequently
   approved the separately replaceable LGPL-2.1-or-later ATRAC DLL and Windows Media
   Foundation H.264 backend. Only the 17 individually licensed standalone decoder
   files listed in the lock are integrated; platform shims are independently owned.
   Corresponding source and the complete LGPL notice are included. The GPL CPU,
   HLE, GPU and executor remain excluded.

## Sibling architecture audit

Read local AGENTS/README material from all six sibling projects. x360-native at
05256ee660b7debaf2105f8a9d7b0dcca3752dcc defines the shared seven boundaries;
ps2-native at 0ece34022f1d2801e7de1c3d34be8febbe0e5d6f and ps3-native at
06d39c01657256432a6cc5c5cf68b579e2e70ae8 are not assumed to have identical internals.
The applicable pattern is pinned upstream integration,
shared runtime ownership, truthful gameplay evidence and approval of new internal
architecture. xone-native explicitly permits a locally recreated system UI in its
own project; that exception does not apply here. megadrive-native and snes-native
require offline variants and explicit misses. snes-native's local checkout has no
commit/remote yet, so its documents are context, not a pinned upstream dependency.

No sibling runtime was executed or modified. After A1–A3 approval, the MIT root
core was integrated through a sparse local checkout, pinned source hashes and a
tracked patch; profiles remain excluded. No proprietary code or binaries are
published. Native startup now exercises initial kernel, devices, GE initialization,
display setup and audio queue submission. Nonblack framebuffer presentations are
now measured; the original legal screen and later 3D DC intro were visually inspected.
Guest-driven ATRAC produces nonzero PCM consumed by Windows playback.
The maintainer confirmed audible output and working controls; original button reads
then advanced through the original menu, movie playback and chapter introduction.
The first playable Gotham street rendered with HUD and characters; the maintainer
confirmed gameplay, with very slow execution in the initial diagnostic build.
Sustained correctness, performance, auditory quality and complete gameplay,
firmware boot and physical timing remain unqualified.

The real LEGO Batman module exposed an infinite auto-emitter loop: a direct JAL
to an import emitted a return but continued the generation loop at the same PC.
The regression also exposed same-unit imports being treated as local code labels.
The tracked patch terminates emission at the import boundary and prioritizes
imports over local labels. Independent same-/cross-unit ELF fixtures cover the
failure. This repairs shared code generation, not game logic or an HLE service.

Native compilation then exposed MFV with destination zero and selector 255 being
lowered to an invalid register template. PPSSPP's
[technical interlock observation](https://github.com/hrydgard/ppsspp/blob/f724f8626abc2885891fb7e373f70a0e41577be0/Core/MIPS/ARM64/Arm64CompVFPU.cpp)
was consulted without importing its code. The independent emitter patch preserves
an ordering barrier for that form on the synchronous VFPU backend and emits explicit
unsupported stops for other out-of-range transfers. Hardware pipeline/cycle behavior
is still unvalidated. Fixtures cover the interlock and reserved read/write selectors;
the static assertion was preserved rather than weakened.

The original module also exposed direct chains naming units that were never emitted.
The third patch uses an exact native lookup for targets absent from the prepared
entry map, materializing the actual target PC first. Unknown targets remain explicit
runtime failures. Independent J/JAL fixtures cover missing targets; no synthetic
function, instruction interpreter or title-specific address replacement is added.

Further original startup exposed mixed executable/data PRX segments, guest cache
visibility, scheduler checkpoints and missing ADDI lowering. Ordered patches 4–8
protect executable writes, preserve native preemption points, refine executable
section ranges, model CPU data-cache versus physical-device visibility, and lower
signed immediate addition with overflow detection. All eight patches were replayed
in order against the pinned pristine source and every intermediate/final hash was
verified. The ninth adds VFPU integer packing, using the instruction contracts in
the [PSP VFPU documentation](https://pspdev.github.io/vfpu-docs/#vi2ucq): signed
narrowing, negative clamping for unsigned outputs, source swizzle and destination
masks with prefix consumption. It was also replayed from pristine source with all
hashes verified. No upstream emulator implementation is incorporated. Contract
regressions remain distinct from actual gameplay acceptance.

The first longer session reached Allegrex's real 16 KiB scratchpad, absent from
the candidate's main-RAM/EDRAM map. The tenth patch adds this separate directly
accessed region at `0x00010000`, following the
[hardware memory map](https://www.psdevwiki.com/psp/index.php?section=3&title=Tachyon).
It does not replace an original allocator or redirect its addresses into main RAM.
GE face orientation is cross-checked with the
[PSPSDK front-face contract](https://github.com/pspdev/pspsdk/blob/36472d406d8428c71247bfeb037b994c0c094750/src/gu/sceGuFrontFace.c);
the register inverts the public GU order and projected screen Y increases downward.

Patches eleven and twelve add instruction-cache hit-invalidate miss handling and
aligned physical uncached VFPU quad writeback. Prepared-code hits and cached
streaming stores still stop explicitly. All twelve patches replay from the pinned
pristine source with intermediate/final hashes checked. VFPU flush/sync are ordering
boundaries in the synchronous backend, not evidence of hardware pipeline timing.

The thirteenth patch coalesces 16/32-bit CPU reads within one cache line into one
checked lookup. Uncached contiguous reads use the same physical storage; cache-line
crossings and EDRAM mirror wraps retain byte-wise fallback. It does not remove the
CPU cache or make device writes coherent with dirty CPU lines. All thirteen patches
replay from the pinned source with intermediate/final hashes verified. A fresh AOT
preparation is required by the changed dependency lock; old receipts are preserved.

The fourteenth patch checks a cached CPU access's range only when its line misses: a
resident line already passed that check when it was filled. Unwatched cached stores
that fit one line update it in place, leaving the line state and hit/miss statistics
the generic writer produced. Write watches, line crossings and executable guards keep
the earlier order. All fourteen patches replay from the pinned source with
intermediate/final hashes verified, and the changed lock again requires a fresh AOT
preparation.

The fifteenth patch takes resident data-cache hits inline in generated loads and
stores. Line tags hold canonical addresses of cached lines, so comparing the raw
address leaves uncached segments, kernel aliases, the scratchpad, line crossings and
misses to the out-of-line paths. A hit ages the line and counts as `cache_line()`
did; unwatched stores still pass the executable guard before marking it dirty. All
fifteen patches replay from the pinned source with intermediate/final hashes verified.

The sixteenth patch lowers MUL.S, FPU compares and the VFPU float-to-integer NaN test
without MSVC's out-of-line classification calls: of two non-NaN operands only
infinity times zero yields NaN, and only NaN compares unequal to itself. MUL.S still
writes Allegrex's default NaN for that product. All sixteen patches replay with
intermediate/final hashes verified.

The seventeenth keeps the per-block scheduler checkpoint inline with the same counter
and stop checks in the same order, leaving one out-of-line boundary per scheduler
interval. All seventeen patches replay with intermediate/final hashes verified.

The eighteenth flags each 4 KiB page of main RAM that holds protected code or precedes
such a page. A store of at most one page whose first page is unflagged skips the
range list; longer spans, other regions and flagged pages keep the exact check. All
eighteen patches replay from the pinned source with intermediate/final hashes
verified, and the changed lock requires a fresh AOT preparation.

The independently written software GE uses hardware observations documented in the
[vertex pipeline](https://www.ppsspp.org/docs/psp-hardware/gpu/ge-vertex-pipeline/),
[lighting](https://www.ppsspp.org/docs/psp-hardware/gpu/lighting/) and
[raster pipeline](https://www.ppsspp.org/docs/psp-hardware/gpu/raster-pipeline/)
references for carried attributes, clipping, material/light contracts and projected
texture Q. No GPL renderer implementation or numerical lookup table is incorporated.
Host reciprocal/rsqrt and floating-point interpolation remain fidelity limits;
focused contract tests do not establish bit-exact GE behavior or gameplay.

The [display-list control observations](https://www.ppsspp.org/docs/psp-hardware/gpu/display-lists/)
also distinguish the two hardware CALL levels from firmware SIGNAL call stacks.
The shared implementation restores the offset with each return, retains BASE,
compares physical stall addresses and resets the offset when starting a new list.
The regression uses nested lists with changed offsets and mixed address aliases;
no original game display list is embedded in the test or replaced at runtime.

ATRAC loop points are parsed from RIFF `smpl`, with `fact` sample offsets and
decoder latency kept separate. The [sceAtrac contracts](https://www.ppsspp.org/docs/development/ppsspp-internals/atrac/)
and pinned PSPSDK header inform return codes and refill/sample coordinates; only
facts are used. Resident finite and streamed infinite loops are exercised with
authorized original audio, including exact sample counts, refill rewinds and matching
restart PCM. This is separate from the maintainer's confirmation of audible game output.

MPEG integration uses the pinned PSPSDK import declarations and PSMF framing facts
to execute guest refill callbacks and return decoded AVC pictures/ATRAC PCM through
shared memory. Original-media service probes exercise ring wrap and blocking
callbacks; no PPSSPP MPEG/HLE executor code is incorporated. The pinned
[SAS technical reference](https://github.com/hrydgard/ppsspp/blob/f724f8626abc2885891fb7e373f70a0e41577be0/Core/HW/SasAudio.cpp)
describes two-tap linear pitch interpolation and initial key-on delay. An independent
streaming implementation keeps phase and adjacent samples in each runtime voice;
no GPL mixer code or interpolation tables are incorporated. Physical PSP differential
validation of startup timing and full envelope arithmetic is still required.
