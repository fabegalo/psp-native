# Architecture

Status: requirements and A1–A3 approved by the maintainer on 2026-12-07. The pinned
MIT core and generic content reader are being integrated. Original software
execution, PSP services, GE rendering, audio/input and firmware boot remain unvalidated.

## Seven shared boundaries

| Boundary | Responsibility and ownership contract |
| --- | --- |
| 1. Launcher/import | Manage local content, settings, offline preparation and session start. Never implement a substitute XMB. |
| 2. Content/catalog | Immutable source identities and hashes; model/firmware requirements; ELF/PRX dependency graph, NID library/version identities, storage mounts and preparation receipts. No unnecessary copies. |
| 3. AOT/native execution | Offline Allegrex/VFPU translation, relocation-aware compiled modules, verified code variants and dispatch. No JIT or opcode interpreter fallback. |
| 4. Compatibility runtime/HLE | One console's CPU/ME contexts, address spaces, caches, scheduler, memory, DMA, IRQs/timers, kernel, PRX, syscalls, NIDs, audio, input and devices. HLE coverage is explicit. |
| 5. Original GPU + Native/Enhanced | One canonical GE/display/list state, synchronization, memory effects and timing. Fidelity and enhanced rendering consume the same contracts. |
| 6. Original system/games | User-provided firmware, VSH/XMB modules/resources and original games. Firmware services may use approved faithful HLE; the system UI stays original. |
| 7. Supervisor/host adapters | POWER ON, boot, LoadExec, HOME, reset, shutdown/recovery and later suspend/resume. Host window/audio/controller/filesystem adapters do not own separate PSP state. |

These are logical boundaries, not seven runtimes or mandatory empty directories.
Fix new-title failures in shared components. A hardware profile is not a title port.

## Hardware profiles

Planned profiles, not implemented support. Hardware facts are cross-checked against
the [PSP hardware reference](https://www.psdevwiki.com/psp/Hardware) and
[model matrix](https://www.psdevwiki.com/psp/SKU_Models); exact motherboard/firmware
compatibility and device registers still need validation.

| Profile | Main RAM | Game media / removable storage | Material differences |
| --- | --- | --- | --- |
| PSP-1000 / 01g | 32 MiB | UMD; Memory Stick PRO Duo | Infrared; Wi-Fi; no built-in microphone or video-out. |
| PSP-2000 / 02g | 64 MiB | UMD; Memory Stick PRO Duo | Revised memory/cache use; Wi-Fi; video-out. |
| PSP-3000 / 03g, 04g, 07g, 09g | 64 MiB | UMD; Memory Stick PRO Duo | Built-in microphone and revised display; Wi-Fi; video-out; generation-specific firmware modules. |
| PSP Go / N1000 / 05g | 64 MiB | No UMD; 16 GB internal user storage; Memory Stick Micro M2 | ef0:/ versus ms0:/, Bluetooth, slider, microphone and video-out. |
| PSP Street / E1000 / 11g | 64 MiB | UMD; Memory Stick PRO Duo | No Wi-Fi/Bluetooth; mono built-in speaker; no video-out. |

Main RAM is not all user-allocatable RAM. Preserve kernel partitions and model-specific
UMD cache allocation. System flash and Go user storage are distinct devices. Speaker
layout must not erase a stereo headset contract. A missing peripheral exposes its
real absence/error behavior, not fabricated connectivity. Do not infer register
maps, NAND geometry, device IDs or sceKernelGetModel values from marketing names.

## Required execution and persistence contracts

Offline import identifies containers, executable segments, PRX relocations,
imports/exports, assets and firmware requirements before preparing code. Do not
execute import scripts. Encrypted/compressed inputs require an explicit supported
local preparation path; original files and keys stay outside the repository.

A preparation receipt must bind source hashes, module/segment identity, relocation
base or verified relocation scheme, reachable entries, prepared variants, firmware
and hardware profile, lifter revision, patches, runtime ABI, compiler/options and
host architecture. Publish artifacts transactionally; reject stale receipts.

All writes to executable backing memory, including DMA, aliases, debugger writes,
module loads/unloads and code patches, participate in versioning. Model guest
cache visibility separately from coherent host RAM. An executable lookup verifies
the address, visible bytes, mapping generation and prepared variant. Invalidation
must affect cached direct chains as well as address dispatch, imports and callbacks.
An unknown target/variant stops with module/PC/hash/reason; bounded evidence may
feed a later offline preparation, never compile while the session runs.

One virtual time domain coordinates main Allegrex, ME, GE/display, vblank, DMA,
interrupts, kernel waits, audio queues and peripheral events. Host presentation
and audio clocks may pace execution without changing guest physics or dropping
guest work. CPU/GPU readbacks, framebuffer feedback, list stalls/signals and
cache/DMA visibility need explicit ordering. Do not equate a decoded opcode with
tested semantics or claim all ME instructions match the main Allegrex/VFPU.

NID resolution includes library identity, firmware/version, privilege and module
generation rather than only a global number. HLE must preserve parameters, memory
effects, errors, wait/callback/interrupt ordering and timing. Unknown services stop
or expose a verified real error; successful no-ops are not compatibility.

The supervisor distinguishes original reset/IPL/firmware boot, direct original VSH
entry and direct game boot. Direct VSH is an intermediate milestone, never proof
of POWER ON. Game load/exit follows firmware LoadExec and callback semantics;
returning to XMB is not restarting a fake menu. RAM/kernel/module generations may
reset as real LoadExec requires while model, media, Memory Stick, ef0, save files,
flash overlays and console identity retain correct persistence. Firmware originals
are read-only; mutable flash uses a separately versioned local overlay. Reset and
recovery must not erase saves. Suspend/resume needs device queues, pending DMA/IRQs,
clocks and original power callbacks, not only serialized CPU registers.

## Approved decisions

A1–A3 were explicitly approved in chat on 2026-12-07, including the recommended
hybrid HLE scope, one machine process and software GE first. They authorize
evaluation/integration, not a compatibility claim. No GPL licensing change is approved.

| ID | Recommended proposal | Alternatives and tradeoffs | Shared-architecture impact |
| --- | --- | --- | --- |
| A1 | Evaluate Jessica PSPRecomp's MIT root core at the audited pin for Allegrex/VFPU, ELF/PRX and C++ AOT; provide generic module/service/device integration within the same runtime. Exclude every game profile and native game-function replacement. | sp00nznet has more generic HLE/GE code but requires C11 integration and removal of continue-on-error, title startup assumptions, incomplete output and GPU omissions. A fully independent lifter avoids adaptation but repeats substantial decoding/relocation work. Neither is turnkey. | One canonical machine; no second CPU/runtime to supplement a per-title host. Audit root/transitive file provenance before copying or linking. Cache/invalidation and timing gaps must be fixed in shared components. |
| A2 | Hybrid authentic firmware: AOT original VSH and required original modules/resources; allow explicit faithful HLE for kernel/threads/NID linking, I/O, display/GE submission, controller and PCM services. Start original codec/ME modules through AOT where their contracts are implemented; otherwise report unsupported. | Original firmware services throughout require more privileged boot/hardware work before output. Broader HLE may bring games up faster but needs separately approved codec/ME/system contracts and must not hide missing devices. No permissive generic ATRAC/video solution is certified by this audit. | Shared service/memory/time ownership. ME mailbox, shared memory, DMA, IRQs, codec buffers and timing remain real contracts. Physical ME execution and codec HLE get distinct evidence labels. Original reset/IPL boot remains required and separate from direct VSH integration. |
| A3 | One native machine process per session; offline preparation in a separate tool. Begin with a GE fidelity implementation and Windows host window/PCM/input adapters; add Native/Enhanced only over the same state after comparison. Select an owned software rasterizer first for deterministic GE validation, then a GPU acceleration implementation after its own concrete review. | A D3D12-first renderer better follows Windows performance goals but adds shader/coherence complexity before a reference output exists. Vulkan-first aids later hosts but adds deployment/driver work. Multiple machine processes complicate shared state and HOME lifecycle. | A software renderer is a functional graphics implementation, not real-GPU validation. The first audible/input/video milestone can use it, but GE fidelity needs features/tests and cannot inherit sp00nznet's dropped effects. No host graphics dependency is approved implicitly. |

## Current implementation and remaining boundary

`src/content.cpp` and the C++20 CLI perform bounded read-only ISO9660/PBP inspection
and extraction. `scripts/import.ps1` holds originals read-only while hashing and
building a local catalog; it extracts only a recognized plain entry, not whole
game trees. `scripts/prepare.ps1` uses the locked root analyzer and automatic AOT
generator, then compiles a generic module library with CMake. Its receipt is
explicitly `runnable=false`; there is no prepared-session executor yet.

The core is a sparse local dependency under `external/psprecomp`; bootstrap excludes
profiles, checks its commit, applies only locked patches and verifies 25 source
hashes. Source text hashes normalize CRLF to LF; patch hashes cover literal bytes.
CMake independently rechecks the source and patch hashes before including the SDK.
The import-boundary emitter correction is generic and versioned under patches/.
The second ordered patch handles the VFPU interlock form and explicitly rejects
other reserved transfer selectors. Neither patch relaxes the register assertions.
The third patch sends targets absent from the prepared entry map through exact
native lookup with their original PC; it never names a nonexistent C++ unit or
falls back to interpreting instructions. An unresolved target remains an explicit
runtime stop. These patches repair shared code generation, not game logic.
Generated module libraries currently use diagnostic `/Od /Ob0` compilation on MSVC;
optimized builds remain unqualified. Completed preparation transactions are preserved;
`prepare.ps1 -Resume <local-cache-directory>` resumes only unfinished local work
after checking its source identity. Tools are rebuilt incrementally before generation,
and receipts record their hashes and reject changes to integration inputs mid-run.

The first remaining execution boundary is a real shared runtime: model-correct
allocation/thread startup, HLE imports and module lifecycle, guarded executable
variants/cache invalidation, GE/display, audio/input and synchronized devices.
The current upstream CACHE no-op is not approved fidelity and is not exercised by
a published PSP session. Firmware PSAR/module preparation and ME/codec contracts
remain additional implementation gaps. Neither compilation nor these documents
implement any of those services.

## Implementation gates after approval

1. Integrate the selected core at an immutable revision with notices and verified
   patches, C++20/CMake and focused real-module tests. Establish generic import,
   dependency/relocation/NID identity and native compilation without title hosts.
2. Execute independently built original PSP homebrew with guest-produced frames,
   actual PCM playback and input-driven progression. In the same shared code path,
   validate multiple homebrews and authorized games; stop at real missing services
   and fix them rather than substituting logic or skipping instructions.
3. Prepare the user-supplied firmware graph alongside game integration. Validate
   direct original VSH separately, then XMB→game→HOME→XMB with save/reload and
   persistence. Complete original reset/firmware boot and model-specific hardware
   coverage before claiming POWER ON or all-model support.

The acceptance matrix is in [testing.md](testing.md). Implementation must continue
through related shared blockers; these gates are not permission to stop at import,
compilation, a dummy triangle, an audio counter or a menu.
