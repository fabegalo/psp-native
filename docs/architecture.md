# Architecture

Status: requirements and A1–A4 approved by the maintainer on 2026-12-07, A6 on 2026-12-09. The pinned
MIT AOT core and initial shared PSP services execute original module startup.
Original legal/3D intro output and guest-driven nonzero ATRAC PCM are observed.
The maintainer confirmed audible output, working controls and reaching the first
playable level; original HUD/characters were inspected. Execution is very slow.
Sustained correctness, auditory quality, performance, complete gameplay and
firmware boot remain unqualified; initial service coverage is specified below.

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

All five models run (`src/psp_profile.hpp`; `--model`).
[docs/testing.md](testing.md) states what each has been checked with. Hardware facts are cross-checked against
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

A PSP-2000 session starts the 02g flash modules with 64 MiB of RAM and 4 MiB of eDRAM.
Its partitions depend on the boot (sysmem+0x119a8). In a game the user partition keeps its
24 MiB and the extra RAM is partitions 9 (0x0A000000, 24 MiB) and 8 (0x0B800000, 4 MiB).
The XMB has 8 MiB for the kernel, 48 MiB for the user and 8 MiB of volatile memory at
0x0B800000. Skype, which only 64 MiB models offer, is refused when its plugin loads: its
engine rewrites its own code, which offline translation cannot represent. A console starts
with 2 MiB of eDRAM mapped and the browser maps all of it (sceGeEdramSetSize): the window is
then linear, without mirrors, and depth stays in address order, because the GE's byte
arrangement there is not established. The Media Engine runs me_t2img for every mode. The
video encoder answers as with no cable connected.

The PSP-3000 profile is the first board, 03g; 04g, 07g and 09g have other panel, codec and
pops variants and are not selectable. With 02g it shares memory, codec, power and impose. Its
display driver keeps the LCD's colour space and adaptive backlight, which change the panel and
not the host image, and hpremote reports the built-in microphone to user code. Recording
(sceAudioInput) runs on every profile at the converter's real rate and returns silence: no
host microphone is opened. In the XMB, models after the PSP-1000 mount a read-only flash3,
which holds nothing here.

The PSP Go starts from its own update package (`BOOTABLE` 2) and has no UMD drive, so it
refuses discs. System Storage is `ef0:`, a folder beside the Memory Stick's; formatting it, as with
the card, keeps the previous files under `*.before-format-N`. `eflash0a:__hibernation` keeps only
its header (`hibernation.bin`): a game cannot be stored, so HOME > Pause Game sends the original
drivers the events of a sleep and of an immediate waking, and the game goes on. F9 slides the screen, and
closing it shows the original clock and calendar. The Bluetooth radio turns on and searches with no
device around; a registered device stops the runtime. When the settings are corrupted, every model
runs the original repair, whose new file system on `lflash0:0,1` empties the console's flash1.

The PSP Street starts from the same update package as the PSP-1000 to 3000 and shares power, impose
and mesg_led code with 03g. Its display driver has no video encoder and refuses the panel mode
calls 03g adds; hpremote reports no built-in microphone. The original vshmain leaves out the
network columns and settings itself, from the model number.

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

### A7: offline PSP executable containers

Approved by the maintainer on 2026-12-12 for a second original game, starting with
God of War: Chains of Olympus. Resolve supported `~PSP` containers during offline
preparation, before the existing generic AOT pipeline; preserve originals and the
shared runtime. Verify implementation licensing and the no-protection-bypass
constraint before integration. This approval does not qualify gameplay, authorize
committing keys or proprietary translations, or replace original firmware boot.
The adapter invokes a hash-verified standalone `pspdecrypt` 1.0 executable (GPLv3) offline:
`PSP_NATIVE_DECRYPT_TOOL` or, for the launcher and CLI alike, the user's
`psp-native/tools/pspdecrypt.json` registration (a child folder and the pinned SHA-256, as for A14's
reader). Without either, the first use downloads the upstream release archive into that folder and
accepts only the pinned executable. The same tool extracts the user's 6.61 update package once into the
profile (`firmware/<package SHA-256>/F0`, `F1` and a receipt of every file); reuse verifies the receipt and
keeps an altered folder aside. It is not linked or distributed with psp-native; no GPL implementation or key table is copied into the BSD sources.
Catalog provenance binds encrypted-module, tool and output hashes; invalid headers,
tool changes, failed preparation and non-MIPS output cannot replace a valid module.
The session embeds the encrypted original's hash and checks the mounted disc against
it, while still verifying the prepared ELF against its compiled hash. Plain ELF
sessions retain their byte-for-byte disc check; no decryption occurs in a session.

### A8: complete shared kernel HLE for the second game

Approved by the maintainer on 2026-12-12 after Chains of Olympus reached an
unimplemented blocking FPL allocation. Complete the required kernel APIs in the
existing shared HLE, starting with FPL allocation, waits, free and delete, using the
one memory allocator and scheduler. Preserve errors, timeouts and synchronization
with reusable regressions; do not substitute game logic or fabricate success.
Executing the original firmware services instead was considered and not selected
for this bring-up. Original firmware/XMB qualification remains a separate gate.

### A9: shared eDRAM translation

Approved by the maintainer on 2026-12-12 after Chains of Olympus requested
`sceGeEdramSetAddrTranslation(0x800)`. Implement the original translated VRAM views
over one physical eDRAM image in shared memory and the software GE, including depth
access and CPU/GE coherence regressions. Preserve checked GE reads and offline AOT;
there is no Direct3D migration. Recording the mode and stopping at unsupported views
was considered; the complete shared implementation was selected. Rebuild AOT outputs
invalidated by memory headers/ABI and qualify the affected views before direct access.
Use the documented hardware address layouts and observed mirror/width results as
references; PPSSPP implementation code and the pspautotests corpus are not imported.
The width API is described by the pinned PSPSDK and uOFW GE documentation.
The shared implementation uses the hardware default width `0x400` and supports
`0`, `0x200`, `0x400`, `0x800` and `0x1000`. CPU mirrors and GE depth accesses route
to the same 2 MiB image; depth routing follows the color format. A mode change
does not flush CPU cache lines or drain stalled GE lists. Translated views retain
checked accesses rather than lending host pointers across a controller change;
linear views keep their existing direct path. Focused synthetic regressions cover
bit layouts, aliases, cache writeback/invalidation and checked/direct/threaded GE
equivalence; they do not establish original-game rendering fidelity.

### A10: shared HLE for recognized disc modules

Approved 2026-12-13 for the Chains of Olympus bring-up. Handle recognized PRX
load/start/stop/unload and required services in shared HLE, reusing the media
providers and kernel state. Unknown variants remain explicit. This path does
not establish original driver or Media Engine execution via AOT.

### Renderer decision after A5 testing

The maintainer initially approved evaluating Direct3D, then rejected the experiment
because the image was corrupted and performance barely improved. The experiment
was removed. The active renderer is the owned software GE; reintroducing Direct3D
requires a new explicit request. Restore and visually verify the previous runtime
and diagnostic AOT combination before qualifying further performance changes.

### A11: Vulkan evaluation

On 2026-12-13 the maintainer approved testing Vulkan on the RTX 4070 with
quick offline AOT, one PSP memory image and the software GE as the pixel
reference. Compare effects, synchronization and gameplay timing before any
default change. This approval does not extend to Direct3D.

An isolated compute replay of 27,619 triangles from one combat list matched
software coverage, 16-bit depth and pre-texture RGBA at all 6,130,710 sample
positions. The replay excludes texture lookup, fragment tests, blending and
live memory synchronization. The opt-in Vulkan session now processes eligible
triangle batches in order, with software execution for unsupported batches.
PSP_NATIVE_VK_VERIFY=1 compares GPU results against the software path.
Software remains the default pending performance and fidelity qualification.
On 2026-12-16 eight captured combat lists replayed through Vulkan (8 lanes, direct reads) gave the
software digests for every list. Interleaved with software under background load, a list took the same
time (56.5 against 55.6 ms) with 45% fewer CPU cycles: the GE thread limits both. Each second of batches
spent about 24 ms packing, 6 ms recording, 8 ms submitting and 65 ms waiting on the fence (GPU: 9 ms
upload, 37 ms shader, 3 ms download), then 23 ms writing results back (PSP_NATIVE_VK_TIMES).

### A12: shared savedata HLE

On 2026-12-13 the maintainer approved implementing the required
sceUtilitySavedata modes over the shared Memory Stick, preserving existing
saves and validating persistence in an isolated profile. Protected data and
interactive selection require their own verified behavior.
On 2026-12-13 the maintainer approved offline AOT preparation of the
original savedata dialog and its firmware dependencies within the same PSP,
alongside approved HLE. Slot selection must use the original firmware UI.
The same approval covers shared HLE for the required kernel and VSH services
behind the original AOT dialog, PAF and slot-selection logic. Protected writes
remain unavailable until verified.

### A15: independent offline AOT modules

The maintainer approved independent Windows DLLs and corresponding Linux and
macOS shared libraries for original PRX code. Use a versioned C interface with
verified source, load address, artifact and runtime compatibility identities.
Firmware artifacts are reusable across games. A single PSPRecomp runtime owns
dispatch, guest memory, kernel, GE, Media Engine and HLE. Resolve guest exports
by library and NID, retire mappings before unloading and reject stale handles.
Preparation stays offline. Qualify savedata first, followed by XMB and the
firmware/game transition. No host inherits another host's qualification.

The independent host is currently opt-in. `scripts/psp.py prepare-prx`
prepares each original at a specified guest base. `check-prx` rechecks the
cache without compiling. `--vsh-set FLASH0` names the 6.61 01g VSH module set
and bases (`VSH_661_01G`). With `check-prx --start-vsh` it boots them in btcnf
order, runs the queued init callbacks and hands control to the original VSH threads.
The set also holds the plugins, drivers and libraries that the firmware loads as the
user opens items. A path may be prepared at several bases: the load takes the first
free one in the requested partition, and any other placement stops with the free
blocks named. Imports with library attribute 8 follow loadcore: they link when a
module registers the library and wait again once it is unloaded.
Its flash1 and ms0 are disposable unless `--console-state` keeps them in the
local console state, so a registry the firmware wrote persists to the next boot.
vshmain reads `index_<model>.dat` through mesg_led's sceResmgr_9DC14891, a
container (tag 0x0B2B90F0) whose KIRK decryption needs console key material the
project never carries. Maintainer decision (2026-12-14): a plaintext decrypted
outside psp-native is imported with `--decrypted-index` (model, declared size,
line structure, release and SHA-256 checked; the container stays intact) and the
shared sceResmgr returns it in place for that exact container. Without an import,
maintainer decision (2026-12-14) makes the same installation's
`flash0:/vsh/etc/version.txt` the provisional plaintext: historical documentation
(uOFW psp_doc, p. 196) identifies it as index.dat's clear text, and it is used only
when the container tag, model (01g), release (6.61), the declared size (159 bytes)
and the line structure agree. Byte equality for 6.61 is not certified; a model and
container hash pinned in `INDEX_VERSION_TXT` would record that certification.
The display starts in its boot mode. HLE providers the VSH btcnf lists
(avcodec, libatrac3plus) are resident from power-on. sceMeBootStart tracks the
booted ME image, and libraries without module_start start without a thread.
Logical console identity (maintainer decision 2026-12-14). The logical console is one
persistent state (`--console-state`: flash1, ms0 and optional IdStorage) that boots
any game; nothing in it is selected from the running title. Three kinds of data stay
apart: factory data (the user's own IdStorage leaves, certificates, identifiers),
logical-console configuration (registry the firmware writes, settings the user
chooses) and behaviour proven from the originals. Without an import the console has
an unformatted IdStorage and chkreg, mgr and msaudio take their original error paths.
`--import-idstorage DIR` optionally imports the user's own PSP dump (one 512-byte
file per key) into that console: the source is only read; key range, leaf size,
index capacity, the mirrored copies (keys 0x100-0x11F equal 0x120-0x13F, psp_doc
19.2.4) and a complete region table with an end pair chkreg accepts are checked;
exact copies and a SHA-256 manifest stay in the console's local state, are
re-verified on every boot and never enter Git, releases or logs (the import reports
only leaf count and which tables exist). A console never takes a different dump.
sceIdStorage then follows idstorage.prx: ReadLeaf (+0x8E4) and Lookup (+0x1914)
check the key (0x80000100) and range (0x800001FE), report unformatted storage
(0x80000108), a key missing from the index (0x80000025) or copy the leaf.

UMD region, traced with GoW: Chains of Olympus. vshmain reads the disc's PARAM.SFO
`REGION` (0x8000 on all three US games here) and asks sceVshBridge_5C2983C2, i.e.
chkreg's sceChkregCheckRegion (+0x390), for codes 0xF, 0, 1, ... 0xA; it accepts the
disc when the console has a code c whose bit 1<<c is in REGION. CheckRegion loads
the table from keys 0x102-0x106 (each falling back to 0x122-0x126) as 8-byte
(code, flags) pairs, valid only with a (1, 0) or (1, 0x70000000) pair among the
first 256, and answers 1 for a pair (code, 0x80000000). Without IdStorage every
read returns 0x80000108, the loader returns 0x80000025 and the VSH shows "The region
code is not correct". The cause is the missing region table: the UMD media class
(devctl 0x01F20001, game) was accepted, no regional mismatch was evaluated, and
CheckRegion never reads the certificate. The certificate paths (Lookup of key 0x100,
0xB8 bytes at +0x38, then KIRK 0x12 at chkreg+0x20C, failure mapped to 0x80000108)
need the KIRK's built-in verification key; psp-native carries none and stops there,
so importing IdStorage alone does not make those paths pass.

Logical console region (maintainer decision 2026-12-15). A console state without an
original IdStorage is created with a region, fixed from then on and never taken from
the inserted disc (`console.json`; `--console-region`, default `us`: PSP-1000 01g,
North America; `none` keeps a console without IdStorage). The runtime then holds
only chkreg's region table in keys 0x102-0x106 and their copies 0x122-0x126: zero
bytes except the table at +0xB0 (uOFW idstorage.h, matching chkreg's 0xA00-byte buffer
and its certificate buffer right after it), pairs (0x01, 0x80000000) game North
America, (0x0F, 0x80000000) game code 0xF, (0x21, 0x80000000) video North America and
the end pair (0x01, 0). Region 1 is uOFW chkreg.h's SCE_PSP_REGION_NORTH_AMERICA;
media types 0 (game) and 0x20 (video) are what vshmain asks for UMD types 0x10 and
0x20. Code 0xF is proven by the firmware itself: vshmain accepts a disc only for a
code whose bit is in its PARAM.SFO REGION and CheckRegion answers only for pairs with
flags 0x80000000, so every retail console that starts these discs (REGION 0x8000)
lists (0x0F, 0x80000000); uOFW leaves its name open. Video discs of other regions,
and worldwide video, stay refused. The end pair's flags are not certified against a
retail dump: chkreg accepts 0 or 0x70000000 alike and nothing else reads the table.
Every other key (certificates, serials, MACs, keys 0x100/0x101) is absent, so readers
get 0x80000025 where an absent IdStorage answers 0x80000108; such a console is
partial, never a complete or valid IdStorage, and the user's own import replaces it
without mixing. chkreg then accepts the GoW disc for code 0xF and vshmain asks the
drive to validate the same media type and code (umd9660 devctl 0x01E18030, umdman
sceUmdManValidateUMD +0x49EC). The drive compares them with (code, flags) pairs it
reads from the disc itself at insertion (+0x14DC: an ATAPI read of 8 sectors outside
the ISO 9660 user data), answering 1 for a pair whose code is media type | region and
whose flags have bit 31 (+0x2F48). An ISO image lacks that area. Maintainer decision
(2026-12-15): the shared UMD device reconstructs the pairs semantically from the
disc's original PARAM.SFO REGION, never as a byte copy of the physical area: bit c
(the bit vshmain+0x110EC tests for code c) of a game disc (UMD_DATA.BIN category G,
media type 0 at vshmain+0x14A20) becomes (c, 0x80000000) for the codes vshmain asks
(0-0xA, 0xF). A missing or malformed PARAM.SFO or REGION, bits outside those codes and
other media classes stop; imported physical pairs (`import_disc_regions`) would take
precedence. The ISO stays unmodified and the console's region is never changed, so
the drive only accepts what both the disc and the console list (UMD Video keeps its
restriction). The original launch then continues: sceUmdReplaceProhibit, gameboot.pmf
through mpeg_vsh and avcodec, sysmem game information, display hold mode and
LoadExecForKernel 0x120 (sceKernelLoadExecVSHDisc).

LoadExec (approved 2026-12-15) stays inside the existing session supervisor and
runtime. The HLE follows loadexec+0x2384/+0x21E0/+0x29A4: interrupt context, a
non-VSH user level, a null path, `%`, an over-long device name and the boot device's
devctl 0x208811 permission (umd9660 answers 0 for a disc) are checked with the
original error codes; the parameter copy (arguments, key defaulting to "game",
vshmain arguments, configuration) becomes a reboot request and the machine stops.
The supervisor then discards that boot's RAM, kernel, modules and device services
and builds the game boot from a fresh Runtime and Kernel: the UMD stays in the drive,
the console's flash1, Memory Stick, IdStorage or regional configuration persist, and
the game module named by LoadExec must hash to the original module the offline
preparation decrypted. That module was prepared once as a relocatable AOT library at
0x08804000 (`prepare-prx --vsh-set --umd`) and is mapped as the kernel's main module;
no launch compiles anything. Before the game starts, the game-mode pspbtcnf entries
(mode bit 0x2) that have original code here start from their prepared libraries:
registry, utility (savedata dialogs, and the language, buttons, clock format and time
zone chosen in the XMB settings) and `impose_01g`, which owns the HOME screen, its volume bar, clock and
battery status (flash0:/kd/resource/impose.rsc); their init callbacks run as in the
VSH boot. HOME reaches impose through ctrl's special-button callback; impose
intercepts the buttons from the game (ctrl+0x1E70 gives kernel callers the unmasked
sample buffer and user callers the masked one) and draws on display level 0, which
display_01g's vblank handler shows above the application's level 2 until impose
clears it. Cancelling resumes the game where it was; confirming calls
loadexec+0x1920, which notifies the game's exit callback (or keeps the request for a
callback registered later), and the game's sceKernelExitGame reboots into the VSH
the same way, with the firmware PRX libraries reused. sysmem's game information
(0xDC bytes, kernel memory) crosses each reboot when its flags are set
(loadexec+0xAC8, boot parameter type 0x20). The VSH parameter the game boot keeps
as chunk 0 (loadexec+0xB68) reaches vshmain in init's form (init+0xA8C: the block
size in word 0, 0x20 in word 1, words 5 and 6 cleared), so vshmain+0xF5F0 accepts it
and restores the XMB position it saved before LoadExec instead of starting the
inserted disc again; the registry's UMD Auto-Start applies to power on only.
sceKernelExitVSHVSH (0x08F7166C, Restore Default Settings) reboots the VSH the same way.
Formatting `fatms0:` moves the host `ms0` folder to `ms0.before-format-N` beside it and
starts an empty one, so the player's files survive the XMB command.
`PSP_NATIVE_TRACE_ALL_HLE` logs every HLE call with its first arguments, caller
and result for firmware bring-up. For the savedata probe, supply `utility.prx` first,
additional `--prx BASE PATH` pairs from the same F0, `--guest` with the
prepared game directory and `--savedata-catalog` with its UMD catalog entry.
This executes firmware against a mapped game ELF and isolated Memory Stick.
It does not run the game's code or qualify the interactive session.
The empty LISTLOAD probe expects dismissal and the no-data result. With
`--savedata-roundtrip`, start LISTSAVE first, then reopen the same temporary
stick in a fresh LISTLOAD session and compare the payload. A failed save
must stop the test before reload.

### A16: shared KIRK services for savedata

Keep the original utility, PAF and chnnlsv modules on AOT. Implement only
savedata commands verified against a physical PSP in the shared device HLE.
For semaphore NID `0x4C537C72` only the live chnnlsv import can request
`0x0E` (no input, 20 bytes out). [Skiff on PSP-1000](https://github.com/chiva/skiff/blob/6563f3d73edb1dda60e091e75230e3f8f6743b49/docs/development/hardware-findings.md#entropy)
observed the first word through [ARK-5](https://github.com/PSP-Arkfive/ARK-5/blob/996db1e7a8561f75afec42cd499464798957f305/SystemControl/src/sctrl.c#L240-L275).
Host entropy follows the [documented scalar range](https://www.psdevwiki.com/psp/Kirk).
Full output, timing and return status lack direct hardware measurements.
The first protected LISTSAVE command is `0x04` (mode 4, slot 4, 36 bytes
in place including a 16-byte payload). Keep protected writes in game sessions
blocked pending hardware validation. A14 remains limited to authenticated PGD reads.

On 2026-12-14 the maintainer approved a provisional Windows experiment only
for `check-prx --savedata-roundtrip` on a disposable Memory Stick. The checker
may pass commands 4/7 and 5/8 from the live chnnlsv import to a separate local
reference executable (`PSP_NATIVE_SAVEDATA_TOOL`, `PSP_NATIVE_SAVEDATA_SHA256`).
It receives an inherited mapping handle, command and payload size as decimal
arguments and returns the response in place on exit zero. No reference binary,
keys or third-party implementation are distributed. This does not establish
physical PSP compatibility or authorize use with personal saves.

On 2026-12-21 the maintainer extended this to game sessions. A game's savedata
dialog modes run the original utility, dialog, PAF and chnnlsv code by AOT in
the game's own PSP. The chnnlsv commands 4/7 and 5/8 go to the same kind of
separate local, hash-pinned reference executable, built on the user's machine
and registered in the user tools folder (`tools/savedata-kirk.json`: folder and
SHA-256). It is never distributed and keeps no keys outside its own build. Only
the key slots chnnlsv 6.61 passes are accepted. The calling thread waits for each request
as for the KIRK device, so audio and the dialog keep running during a save. Without the reference, the HLE
keeps refusing the firmware dialog modes. Saves written this way are not
certified to load on a physical PSP. The game boot loads `utility.prx` before
impose, as game-mode pspbtcnf does; the utility locks the volatile partition
and loads the automatic dialog, or PAF, its two work pools and then the dialog
modules low in request order, with the dialog's thread stacks from the top.
`prepare-prx --vsh-set --umd` prepares those modules at the matching bases.
GTA: Vice City Stories saved and loaded its game this way after a restart.

### A13: shared kernel startup services

On 2026-12-13 the maintainer authorized extending shared kernel HLE for
startup, including the 6.30–6.50 compiled SDK registration variant. Reuse
the existing kernel state and verified offline AOT.

### A14: local authenticated PGD experiment

On 2026-12-13 the maintainer authorized testing a separate local GPL tool
for authenticated PGD file reads during execution. A7 still governs executable
preparation. The Windows adapter requires an explicit absolute executable path
and SHA-256 pin. An anonymous mapping carries the guest-supplied key, result
length and file bytes. No key files, key recovery or unauthenticated reads.
The local libkirk tool is outside the BSD project and is not distributed.
The optional reader registration lives under the Windows user's application
data in `psp-native/tools/pgd-reader.json`. It names a child folder and an
explicit SHA-256 pin for the installed reader. A game, save, firmware folder
or alternate console profile cannot supply this registration. Explicit host
settings take precedence. The host rechecks the executable at use time.

### A6: GE thread concurrent with the guest CPU

Approved by the maintainer on 2026-12-09 after the gameplay profile showed guest
CPU (about 22.5 ms per list) and GE work (about 20 ms) running back to back on the
machine thread. Display lists execute on one GE host thread while guest threads
run, as the PSP GE runs beside the Allegrex. The guest observes GE progress only
through its contracts: list status, `sceGeListSync`/`sceGeDrawSync`, FINISH
callbacks (still delivered on the machine thread) and memory. A list reports done
only after every pixel it wrote has landed. Command, vertex, index, texture and CLUT
reads use the uncached device path, so guest data reaches the GE as on hardware:
after the guest writes it back from the emulated data cache. Completion time now
depends on host speed, like the PSP's own asynchronous GE; the synchronous pump
remains for tests and same-binary comparisons. Command words published before a list's
stall address are read once, in execution order, when the GE reaches them: a game may
rewrite a called matrix subroutine for its next frame while the host GE is still drawing,
which the faster PSP GE has already passed. Alternatives were overlapping only
lane rasterization with the guest (smaller gain; needs write tracking of textures
and CLUT) and keeping the synchronous contract (about 23–25 fps estimated).

### Launcher, automated preparation and release packages (0.1.0-preview.1)

Requested by the maintainer on 2026-12-10 for the first public preview; it adds no new
execution, HLE or rendering choice. Boundary 1 is a Qt 6.12.1 Quick desktop launcher
(`launcher/`, the sibling projects' structure and visual identity) that manages the
library, firmware slots, saves, model and session settings, controls, diagnostics and
updates. It drives one CLI, `scripts/psp.py` (`identify`, `import`, `prepare`, `play`),
and never parses, translates or executes PSP code itself; the original XMB is not
recreated. `prepare` runs identification, module extraction, analysis, AOT and native
compilation with Ninja and the pinned LLVM `clang-cl` into a private build tree, reuses a
receipt-verified library and session binary whose inputs are unchanged, and never
compiles inside a session. Session options reach the one machine as
`PSP_NATIVE_*` variables (GE thread or synchronous, raster lanes and reads, scale,
volume, key map, captures). Alternatives were a launcher-side reimplementation of the
PowerShell scripts (duplicated logic) and shipping prebuilt sessions (impossible:
sessions embed each user's own translated module).

Linux and macOS sessions use one SDL 3 adapter (`src/host_sdl.cpp`, the audio worker in
`src/psp_audio.cpp`) for the window, keyboard, gamepad and PCM; Windows keeps Win32, waveOut and
XInput. Key codes, gamepad mapping, letterbox and captures are shared (`src/host_common.cpp`).
The KIRK reference tools stay Windows only. The optional achievements host follows the same launcher and session boundaries on Windows, Linux and macOS.

A Windows package holds the launcher, a static-runtime `psp-content` importer, the
project sources a preparation compiles, the pinned PSPRecomp sparse cone with the locked
patches applied (`external/psprecomp-source.json` records each file's SHA-256; CMake
verifies it in place of the git revision check), pinned Python/CMake/Ninja and the
Microsoft C++ runtime. Linux and macOS packages hold the same tools, the Qt runtime and SDL 3
(`sdl3/`). Compilers are installed on the user's computer after the launcher asks
(`psp.py tools`): pinned LLVM and Microsoft's own Build Tools installer on Windows, Apple's
Command Line Tools on macOS, and on Linux a private folder of pinned Ubuntu 24.04 packages
(`scripts/toolset.py`): Clang 18, binutils and a sysroot, 74 MB, without administrator or
system changes. LLVM's own Linux archive was not used because it takes more than 1 GB. The
pins live in `release-tools.lock.json`, apart from
`deps.lock.json`, whose hash AOT receipts bind: updating a packaging tool must not
invalidate a user's prepared libraries. A package never writes its own folder; user
data lives in `%LOCALAPPDATA%\psp-native` (`PSP_NATIVE_DATA_DIR` overrides), so a newer
package keeps the library, settings, firmware, Memory Stick, saves and compatible
preparations. A newer version relinks session binaries; it does not retranslate a
library whose lock and recompiler are unchanged. CI builds and tests all six
targets, each package preparing and running the owned module after a clean install; all
six are published, from a tag of the computed version. The release notes and
`docs/testing.md` say which of them also ran original software.

The version comes from Conventional Commits: `scripts/compute_version.py` applies the
rules of x360-native's `compute-version.ps1` to the whole history, since nothing was
published before. A release tag is the computed version with its channel suffix; CI
builds `<computed>-ci.<run>` and a checkout `<computed>-dev`. CI and
`scripts/package.py` write `VERSION`, which CMake, the CLI, receipts, manifests, the
launcher's About page and the updater read.

### MSVC floating-point model of the AOT core

Chosen by the maintainer on 2026-12-11. MSVC 19.52 (Visual Studio 18) under the default
`/fp:precise` quiets a signaling-NaN bit pattern it folds as a float constant: the
upstream `VUC2I packed byte expansion` check read `0xFF804020` back as `0xFFC04020`, and
generated code that moves a constant into a VFPU register could do the same; MSVC 19.44
did not. VFPU registers are bit containers, so the PSPRecomp core, its tools and tests
and every prepared module build with `/fp:strict` on MSVC. Receipts record
`fp_model: strict`; a library prepared under another model is never reused. The PSP
runtime outside the core keeps the default model. The alternative was requiring the
v143 (Visual Studio 2022) toolset for preparations.

### Preparation compiler and precompiled header

Chosen by the maintainer on 2026-12-21. Windows preparation compiles with the LLVM
23.1.7 release that x360-native pins (`clang-cl`, `lld-link`, `llvm-lib`), pinned by
SHA-256 in `release-tools.lock.json`. The first preparation downloads it into the user's
`tools` folder, keeping only those tools, the intrinsic headers and the builtins
(217 MB), and checks them against a manifest before each use. The x64 Build Tools still
supply the C++ library, CRT and SDK, with the same `/fp:strict` options. MSVC spent 14 s
on a 4 KiB Release unit of GTA, 3.2 s of it parsing headers; clang-cl compiled it in
7.4 s. A precompiled header of the runtime and standard headers, built once per
configuration and reused by every PRX target, removes the header parsing; each module's
identity is defined only in its generated entry file, so all units match it. The
compiler's ID and version are part of each PRX identity, so libraries prepared with MSVC
are rebuilt once. Preparation also runs one compiler per logical CPU while free memory
leaves 1.5 GiB per job after 2 GiB, as x360-native does. The alternatives were keeping
MSVC with a precompiled header only, or more jobs only.

## Current implementation and remaining boundary

A4 approved on 2026-12-07: codec HLE may use a separately built, replaceable
LGPL-2.1-or-later ATRAC3/ATRAC3+ DLL, with corresponding source/notices, and the
Windows Media Foundation H.264 decoder. This does not authorize PPSSPP's GPL core,
CPU execution, HLE or renderer code. Own code remains BSD-3-Clause. Codec buffers,
guest memory, timing, audio and display remain owned by the one console runtime.

A4 extended on 2026-12-21: macOS decodes H.264 with the system's VideoToolbox, and Linux with
FFmpeg's libavcodec, never packaged. A release compiles it on the user's computer from the pinned
LGPL source with only the H.264 decoder (`scripts/toolset.py`); a checkout links the system's.
VideoToolbox returns pictures in decoding order; `src/h264_headers.cpp` reads the few headers
needed to restore output order. Both adapters return a picture as soon as output order allows.
Media Foundation returns the same pictures about twelve access units later, and not after the
same unit on every run. The alternatives were OpenH264 (no B slices) and a packaged FFmpeg.

A4 extended on 2026-12-29: MP3 and AAC-LC use one decoder each on every host, compiled from pinned
sources in `third_party`: minimp3 (CC0, scalar code) and the integer AAC decoder of Android 4.0.4
(Apache-2.0) without its band replication and parametric stereo, whose doubled output (context +0x2D)
stops. ATRAC3 frames of sceAudiocodec use the ATRAC DLL. The alternatives were each system's codec
(Media Foundation, AudioToolbox, FFmpeg): three adapters with different delays to test apart.

A4 extended on 2026-12-14: the avcodec.prx boundary (sceVideocodec, sceAudiocodec,
sceMpegbase) is low-level HLE in MediaServices, so original callers such as
mpeg_vsh.prx run via AOT above it. The CPU half follows the 6.61 avcodec and
me_wrapper code: argument and k1 checks, cache maintenance, the busy-type mask
and error tables. ME memory comes from one shared model of the meimg heap
(first fit from 0x18EA80, 16-byte headers), reset only by a non-shared
sceMeBootStart and on AVCODEC load/unload; the XMB's video player boots me_blimg
(heap at 0x127D80) or, for pictures wider than 480, me_sdimg (heap in main memory at
0x08387900, all eDRAM for pictures). Values the ME firmware computes and
that are not derived (decoder eDRAM need, version, CheckNeedMem sizes, timings,
plane layout) are observed hardware results from the PPSSPP behaviour reference;
unmodelled codecs, modes and services stop. Each decoded picture's planes follow
its own macroblock size inside slots sized by sceVideocodecSetMemory, because the
CSC receives only the plane pointers and the published size (mpeg_vsh+0x140C):
the XMB decodes a disc's 144x80 ICON1.PMF under a 480x272 configuration. The ME program itself does not run:
physical Media Engine execution via AOT remains a separate goal.
The meimg command dispatcher (+0x374) reads the command at 0xBFC00600, its eight
arguments at +0x608 and writes the result to +0x628; commands at or above 0x190
or without a handler return 0x80000003. Its 0x190-entry handler table lies in
ME eDRAM at 0x18A210, inside meimg's second KL4E stream (decompressed to
0x101000 from the pointer the first stream's decompression leaves), which the
decrypted flash image lacks, so handlers are paired with commands only where
their own code proves it. Commands 0x186/0x187 (clock ratios) keep the shared
validation of the meimg setters +0x1B48 and +0x53C/+0x1B90.

`src/content.cpp` and the C++20 CLI perform bounded read-only ISO9660/PBP inspection
and extraction. `scripts/psp.py` is the automation the launcher and packages use; the
PowerShell scripts below remain for development. `scripts/import.ps1` holds originals read-only while hashing and
building a local catalog; it extracts only a recognized plain entry, not whole
game trees. `scripts/prepare.ps1` uses the locked root analyzer and automatic AOT
generator, then compiles a generic module library with CMake. Its receipt is
explicitly `runnable=false`: a compiled module is not qualified gameplay. The local
`psp-session` executable embeds its module SHA-256/load base, checks the original
ELF and optional ISO identity, then enters original code through the generic kernel.
The session builds its memory, kernel and window from the selected hardware profile and is a bounded diagnostic one.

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
Function-pointer discovery also follows a LUI half kept across conditional branches
and calls (in s0-s8, which the Allegrex ABI preserves) through a bounded path walk;
PAF registers handlers that way after intervening calls.
The legacy `prepare.ps1` uses `/O2` by default. Automatic preparation in the launcher
and Python CLI prefers verified Release output, then verified Diagnostic output.
Cold automatic builds use Diagnostic (`/Od /Ob0`, 32 generated files per
unity batch). Both modes retain strict FP and distinct receipts. Completed preparation transactions are preserved.
Independent PRX images (`prepare-prx`, the firmware set and a LoadExec game module) use
the same two modes: Release translates 4 KiB units and compiles them with `/O2 /Ob2`
(`/w14883`), Diagnostic 16 KiB units with `/Od`; the mode is part of each PRX identity,
and `auto` maps a verified Release image before a verified Diagnostic one.
`prepare.ps1 -Resume <local-cache-directory>` resumes only unfinished local work
after checking its source identity. Tools are rebuilt incrementally before generation,
and receipts record their hashes and reject changes to integration inputs mid-run.

The original startup now exercises initial kernel/thread/memory/synchronization
and AV module services, audio channel reservation and GE initialization. The runtime
owns one CPU and one memory/device state; native callbacks and device waits restore
the original full context. Thread-local startup areas follow the PSP ABI rather
than replacing the original program's C library. Unimplemented imports stop.

The fourth patch rejects all unprepared writes to executable sections through CPU,
AOT, aliases, bulk operations and physical device paths. The fifth supplies native
basic-block scheduling checkpoints and exact fault PCs. The sixth refines executable
segments using validated ELF section flags, since PSP PRX segments may contain
mutable data too. The seventh implements a data-cache model and distinct physical
device accesses: cached dirty bytes are not automatically visible to GE/DMA.
Data hit invalidate/writeback/writeback-invalidate are implemented; unsupported CACHE
selectors stop explicitly. The initial
16 KiB/two-way/64-byte-line data-cache model is not cross-model hardware certification.
Instruction-cache timing, locking, verified dynamic variants and module generations
remain required. An unknown executable variant still stops before modification.
The eighth patch implements ADDI decoding and AOT lowering with sign extension and
overflow detection; overflow preserves the destination and stops explicitly, like
the existing signed ADD/SUB paths, pending guest exception delivery.
The ninth adds VI2UC/VI2C/VI2US/VI2S integer packing with raw-bit alias-safe inputs,
swizzle, mask and prefix consumption. Reserved widths/out-of-range swizzles stop.
The tenth adds Allegrex's 16 KiB scratchpad at `0x00010000`, with bounded shared
backing and aliases, bypassing the data cache. It is distinct from RAM and EDRAM.
The eleventh handles instruction hit-invalidate misses outside protected code with
an ordering barrier; a line overlapping prepared executable code still stops pending
verified generation invalidation. The twelfth implements aligned uncached SV.Q WB
through physical memory with whole-quad executable guards. Cached streaming stores
remain unsupported. VFLUSH/VSYNC order the synchronous VFPU backend; VNOP consumes
prefixes. Hardware write-buffer latency and instruction-cache timing are unqualified.

A4's replaceable LGPL ATRAC DLL and Windows Media Foundation decoder process real
original media in separate codec checks. ATRAC streaming, MPEG packet/AU decoding
and SAS PCM/VAG state are integrated with the shared runtime.
Forward RIFF sample loops support finite resident repetition and infinite/end-of-track
streaming repetition through the guest buffer and refill offsets, without archiving
the encoded song in a hidden host buffer. Decoder history is warmed on restart;
resident and streamed original-media probes compare restarted PCM with the first pass.
Tracks without loop metadata return the real no-loop error. Streamed internal loops
with a tail still require the second-buffer contract and return that requirement.
MPEG ring refills execute prepared guest callbacks, preserving GP and full context
across blocking waits. Packet ownership and bounded video/audio assemblers feed
guest ES buffers. As in MPEG-2 systems, a PES PTS/DTS belongs only to the first access
unit commencing in that packet; later units report all-ones timestamps, which original
movie players extrapolate. H.264 pictures and ATRAC PCM return through the shared memory/cache
contracts. Original-media probes exercise ring wrap, AVC/ATRAC decoding and cleanup;
they do not establish playback by the original game's movie loop. MPEG PCM streams,
YCbCr output and additional decode modes remain unsupported.
The approved disc-write retention experiment failed in gameplay, including
new starts in reused banks. SAS reads live PSP memory. Mix timing and Q15
gain follow the hardware observations documented in PPSSPP's SasAudio.cpp.
SAS pitch uses a persistent 12-bit phase and two-tap linear interpolation across
grains, pauses, loops and pitch changes. Initial key-on delay is modeled from
reference observations; hardware timing and complete envelope arithmetic remain
unqualified. Maintainer approved a per-core SAS reverb DSP in the shared HLE.
The wet return uses even frames at half rate, or both frames with the effect off.
Preset response and tail timing still need hardware comparisons. Approved SimpleADSR parameters
feed the same envelope engine. Noise synthesis remains unsupported.
Full GE 3D/fragment rendering remains incomplete.
The software GE handles initialization, stalls, transfers, clears, 2D rectangles and
list control with physical address/stall aliases, two hardware CALL levels and
saved/restored return offsets (BASE persists). Deeper hardware CALLs are skipped
as on the console; firmware SIGNAL extensions remain explicitly unsupported. It supports
triangle/list/strip/fan drawing with world/view/projection, clipping, screen-space
culling, projected texture-matrix coordinates with per-pixel Q division,
perspective texture interpolation, direct/indexed swizzled textures,
CLUT, texture functions and nearest/four-bit bilinear sampling. Initial fragment
stages implement color/alpha/depth/stencil tests, blending, dithering, logic and
masks against physical shared buffers. Four directional/point/spot lights implement
material tracking, attenuation, diffuse/specular color and separate specular output.
Eight-/sixteen-bit geometry indices preserve the vertex base and advance the index
stream; skinning reads up to eight unnormalized u8/u16/float weights and transforms
positions/normals through the shared bone matrices. Fog derives an eight-bit factor
from view-space Z per vertex, clamps before screen-linear interpolation and blends
RGB after fragment tests while retaining alpha. Through mode bypasses fog.
Hardware reciprocal/rsqrt tables,
full float24 matrix/plane arithmetic, morphing, patches, antialiasing, compressed/mipmapped textures
and precise hardware arithmetic/timing remain unqualified or explicitly unsupported.
This is not full graphics or gameplay qualification.

The guest mixer reads one 64-frame DMA block per channel from PSP memory
and accepts one parked writer per channel. The host consumes a bounded stereo
S16 queue at 44.1 kHz. Maintainer approved comparing event-driven shared WASAPI
(PSP_NATIVE_AUDIO_BACKEND=wasapi) with the default waveOut on the same queue.
PSP_NATIVE_PCM_TRACE_DIR enables bounded diagnostic taps in a fresh directory,
with an optional PSP_NATIVE_PCM_TRACE_START delay in seconds. Use
scripts/pcm_metrics.py for levels and mix/device alignment. Rail hits alone
do not prove clipping. Voice taps can span multiple key-ons.
Keyboard/XInput feed controller
sampling. Display reads physical VRAM. Kernel waits, controller sampling and vblank
currently derive from one monotonic host clock, with a common vblank ratio. Calibrated
hardware-cycle timing and performance remain unqualified. Original reset/IPL boot, physical Media Engine execution, persistent
Memory Stick/saves and other hardware profiles remain additional integration work.

Generated units span 4 KiB of guest code. At 16 KiB, MSVC skipped its optimizer for
unit functions (warning C4883), so earlier `/O2` libraries still ran unoptimized unit
code: guest register accesses stayed `std::array::operator[]` calls, and 198 of the
199 unit functions reserved 157 KB of stack at the median (229 KB at most). At 4 KiB
the optimizer runs and the largest frames sampled stay under 1 KB; `/w14883` keeps
any unit it would still skip visible in an MSVC build log.
Emitted statements, entry maps and exact cross-unit transfers are unchanged; more
fixed edges cross units through the existing chaining and dispatch paths. Completed
offline libraries can be linked in a clean Release build
with `PSP_NATIVE_REUSE_PREPARED_LIBRARY=ON`. Configuration checks the receipt's
module/base, library SHA-256, pinned recompiler and complete dependency lock before
reuse. This does not regenerate code or enable compilation during a session.

A candidate GE physical-read path uses the existing const `GuestMemory::raw_pointer`
for one checked contiguous access per vertex, or once for all vertices of a non-indexed
draw, with scalar device-read fallback for mirror/region boundaries. It reads live
canonical storage, not a texture snapshot, and changes no writes, cache policy, AOT code
or geometry math. `PSP_NATIVE_GE_READS=direct` selects the candidate; the default
remains `checked` until original gameplay is qualified. In `checked` mode a draw's
vertex run and index run (up to 64 KiB each) are read with one device copy at the
draw's place in the list, after its hazard checks: the bytes the per-word device reads
would return there. A queued draw keeps its own copy (it takes the copied buffer), so later writes and transfers
cannot reach it; a direct run stays live and a transfer that meets it lands the draw first.
Checked command fetches copy the published commands ahead (up to the stall, at most 256 bytes)
with one device read after each word's hazard check; a primitive, a transfer, landed or flushed
rows and any jump out of the copy refetch, so commands the GE wrote itself are read as written.
On 2026-12-10 the maintainer kept `checked` as the 0.1.0-preview.1 default after the
packaged LEGO Batman route measured 15–19 fps with it and 23–27 fps with `direct`
(docs/testing.md); `direct` stays an opt-in environment setting.
Tests compare unaligned aliases, physical cache visibility and loaded GE sequences.

An additional software-only candidate (`PSP_NATIVE_RASTER_MEMORY=direct`) resolves
live color/depth/texture views again only when a draw changes a register or CLUT they read. A writable view is refused across
executable protection, noncontiguous mirrors or invalid ranges; scalar accesses
retain all guards. Write-watch diagnostics disable these views. Indexed palettes
are decoded only after CLUT load/format changes. Optional `PSP_NATIVE_RASTER_THREADS`
(1–8, default 1) lets the caller and workers claim chunks of independent destination
rows, preserving primitive order within every row; the caller waits only for chunks
already claimed, never for a worker still waking. Chunks shrink with the rows left down
to single rows, and the caller polls the last ones for up to 100 µs before sleeping. Texture feedback and
overlapping color/depth writes remain serial. A triangle draw whose texture spans its own
color or depth rows bounds the texel rows it can sample from its vertices' v/q (every
interpolated value lies between them), with nearest/bilinear margins after wrap or clamp;
when those rows miss every pixel it writes, it queues with the sampled rows as its texture
range. A texture and a target that share rows of one buffer but not columns (a pass
beside its source) are compared as column ranges over rows of one stride, so such a pass
also runs on the lanes. A job keeps the textures it reads as separate ranges, not one hull. Each kept
triangle carries its packed row range, so a row chunk reads only the triangles that meet
it. A draw in a live view without logic operations or stopping blend and
stencil operations uses a compiled fragment variant for its color format, blend and depth
test instead of the general fragment stage. On x86-64, triangles in the state most 3D pixels share
(an 8888 target without alpha or color test, summed blend terms, and no texture or one bilinear level of a
565, 8888 or fully decoded indexed texture that modulates or replaces the color) use one loop per texel
format and blend, `src/psp_ge_spans.hpp`: four pixels at a time, with exact integer edges stepped as doubles
and the general loop's arithmetic, writes and counters. It is compiled for SSE2 and, with Clang and GCC, for
AVX2, chosen at run time. Draws whose pixels may read each other's writes keep the general loop. When a failed depth test cannot change the stencil,
rejected triangle pixels skip their color and texel; depth behind a translated eDRAM mirror is
addressed with the translation width, which cannot change while lists execute. Triangle pixels weigh two
attributes per SSE2 double operation (weights, z and q, u and v, colors) from vertex values widened once per
triangle, in the scalar order and rounding; bilinear 4-bit indexed and 16-bit texels are read from the live view
like 8-bit indexed and 32-bit ones. A GE block transfer lands queued
rows first only when its rectangles meet their color/depth, the destination covers a texture they
sample or the live vertices of a deferred draw, or a rectangle has no single host range. Row-independent draws sharing one
color/depth layout queue and rasterize as one job. Once a job spans enough rows, the
workers start it while the caller decodes the next draws into a second job, which
starts only after the first lands. The GE thread does not land jobs at its command
budget: every 4096 commands it lands the running job once the workers have finished it,
starts the queued one and decodes on, so only a stall, an empty queue, a conflicting draw
or a list end waits for the rows. Draws whose pixels could reach an unsupported
operation stay serial, so no worker reports an error beside the decoder. Queued
indexed draws keep the CLUT colors decoded for them; a reload or format change
decodes into a new version. A queued triangle draw whose vertices and indices form
one checked run leaves its geometry (decoding, skinning, transforms, lighting,
clipping and setup) to the workers: the caller performs the draw's hazard checks and
index reads at its place in the list, keeps the registers and matrices it reads (one register
copy serves consecutive draws with equal ones),
carries its last vertex's uv/normal into the next draw, and covers the scissor
rectangle in the job's overlap ranges. A job also starts once it holds 32 such
draws. In one wake-up the workers (and a landing caller) first transform its queued
draws in any order, each into its own triangles; the last transformed draw opens the
rows they cover, which are then rasterized, so every row still sees primitive order.
An unsupported state found by deferred geometry is reported when its job lands,
before its list reports done; the session stops as for a serial draw at the machine
thread's next pump. Jobs land first when a draw would sample memory
a queued draw writes or write a texture it samples, when color and depth ranges of
different draws meet, before clears and transfers, before the GE fetches commands, vertices,
indices or CLUT entries overlapping their writes, at each list's END, whenever the
executing thread runs out of commands (a stall address or an empty queue), and
also after a failed command.
Workers share canonical memory and inherit the executing thread's floating
environment. Under A6 that thread is the GE thread: the machine thread keeps
running guest code meanwhile and delivers FINISH callbacks and GE failures at its
pumps (after every HLE call); an idle machine thread wakes when a list ends.
`sceGeListSync` and `sceGeDrawSync` waits end only after the FINISH callbacks of
completed lists were delivered, as the PSP's GE interrupt handler runs them before
waking sync waiters; status queries (mode 1) report completion at END.
`PSP_NATIVE_GE_EXECUTION=sync` executes lists in the machine thread's pump()
instead, before guest code, callbacks or display resume, as before A6; tests
compare both modes byte for byte. F8 toggles worker dispatch for
same-session measurements; it does not change guest code or effects. Default raster
memory stays checked pending original-software qualification.

Line lists and strips (types 1 and 2) pair vertices in submission order, clip only at
the near plane and drop a segment whole when either end leaves the screen range.
Pixels follow the diamond-exit rule as the audited PPSSPP reference describes it from
hardware probes (behavior only; no code reused): a pixel is lit when the segment meets
its diamond, |ox|+|oy|<8 subpixels from the center with boundary points only on the
negative minor side, and the end point lies outside it. Flat lines take the second
vertex's colors; attributes interpolate by the distance along the major axis, fog and
through-mode texture coordinates in whole 16-subpixel steps. The GE's fixed-point setup
reciprocal, line antialiasing and mipmapped line filtering are not reproduced (the last
two stop explicitly). Lines draw on the executing thread after earlier batches land.

The 2026-12-08 regression investigation found an unsigned return-type widening in
the GE's 16-bit fast accessor. A conditional expression combining unsigned depth
with signed vertex coordinates then promoted negative X/Y/Z to huge positive values.
The accessor again returns `uint16_t`, matching `GuestMemory::device_load16`.
A new fixture first reproduced missing signed-short geometry and now compares
negative 8/16-bit vertices against float vertices byte-for-byte, in serial and
parallel, including through-mode signed X/Y and unsigned Z. This is a shared GE
fix; the observed deformation must not be attributed to AOT `/O2` without evidence.

Software clipping now uses four bounded stack vertices for the single near plane,
with prepared-triangle capacity reserved once per draw. The previous arithmetic,
vertex ordering and interpolation are retained. Reference cases with one, two and
three vertices behind the near plane establish coverage before and after the
allocation change. The optimized offline AOT candidate with this corrected renderer
has reached the original Gotham HUD and responded to automated movement/jump inputs.
Sustained correctness and performance qualification remain required.

CPU 16/32-bit reads now reuse a single checked cache-line lookup when the complete
access fits that line. Uncached contiguous reads access the same physical bytes;
boundary cases retain checked byte reads. Cache writeback/invalidation, dirty data
and executable protection remain intact. GE texture derivatives are evaluated only
when the configured minification/magnification filters differ; equal filters select
the same sampler directly. No texture filtering, geometry or effect is skipped.
Each GE primitive snapshots its fragment and texture registers once; per-pixel tests,
blending, sampling and writes keep the same arithmetic and order. In direct mode,
vertex decoding and clears use live ranges validated for that draw, and a CLUT load
re-decodes only its reloaded prefix unless the palette format changes.
Cached CPU accesses check their address range only on a line miss, because a resident
line was range-checked when filled; unwatched stores within one line update it in place
with the same line state and statistics. Uncached main-RAM accesses are one host access. Write-watch diagnostics, line crossings and
executable guards keep the previous paths.
Generated loads and stores take data-cache hits inline in the way each set used last,
which changes no recency; a hit in the other way goes out of line and makes it the
recent one. A store hits inline only on a line that is already dirty, holds no protected
code and is not watched; the first store to a line passes the executable guard out of
line. Misses, unaligned accesses, line crossings, uncached segments, kernel aliases, the
scratchpad and write watches keep the out-of-line paths.
Generated MUL.S, FPU compares and VFPU float-to-integer conversion test NaN by
self-comparison instead of out-of-line classification calls; MUL.S still writes the
default NaN when infinity meets zero.
The per-block scheduler checkpoint stays inline with the same counters and stop checks
in the same order; one boundary per scheduler interval leaves it.
A flag per 4 KiB page of main RAM marks protected code and the page before it. Stores
of at most one page that start on an unflagged page skip the executable range list;
all other stores keep the exact check, a binary search over the sorted ranges.

The host window checks its Windows message queue at most once per millisecond;
kernel observations can occur much more often. Rendering/presentation, PSP clocks
and guest controller sampling keep their existing paths. Timed controller command
expiry is still observed on every host pump, independently of message polling.

Guest-only AOT stretches observe host devices at most every 50 µs of host time, reading
the clock every 256 blocks;
every kernel call still ticks immediately. This bounds the added device/interrupt
observation delay inside guest-only code to 50 µs; it is not calibrated PSP interrupt
latency. When every guest thread waits while executable GE commands are queued, the
scheduler keeps pumping the GE instead of sleeping. Otherwise it sleeps until the
earliest thread deadline, at most 1 ms between device polls; on Windows a
high-resolution waitable timer does so, because `Sleep` rounded each 1 ms request
up to about 2 ms even at the 1 ms timer period the session requests for its lifetime.
PSP clocks remain wall-clock based. Perf lines name the imports holding threads
during these sleeps (`idle_waits`).

The PC keyboard adapter retains a queued down/up tap until one host observation.
Controller catch-up samples share that observation so a latest-sample read cannot
discard the tap; losing focus clears held and pending keys. This fixes short native
window inputs lost while software GE blocks the host message pump. It does not
establish calibrated PSP sampling or cycle timing.

An opt-in `PSP_NATIVE_INPUT_FILE` adapter supplies timed button/analog states through
the same host controller observation and guest sampling queue. Each locally issued
command has an increasing sequence and a bounded wall-clock hold, starting when the
host pump accepts it. Expiry restores physical input; unchanged or stale commands
cannot retrigger. The adapter never changes guest execution, memory or service
results. It permits reliable automated original-menu navigation while slow software
rendering makes short desktop key taps unreliable. Normal launches do not poll files.
See the [command contract](testing.md#controller-automation).

UMD file I/O reads the inspected original ISO without mounting or modifying it.
Async open/read/seek/close use queued operations, explicit 64-bit completion results,
busy/error states and kernel device/CB waits. Completion follows actual host I/O;
UMD mechanical latency is not calibrated. Without a disc, `sceUmdActivate` follows
mediaman/umdman: it returns 0 and the drive notifies the UMD callback "not present";
the VSH media detection waits for that notification. USB has no host cable: the
usb.prx bus driver starts and stops and its one state callback hears 0x111
(deactivated, no cable, no connection); class drivers stop explicitly.
Initial Memory Stick directory and insert
callback services use the local model-specific state folder and actual host capacity.
This folder-backed volume is not a certified physical card geometry. Full file
writes, savedata utility requests and save/reload remain required. Savedata status
reports idle before a request; unsupported requests stop rather than fabricate a
dialog or success. Diagnostic unoptimized AOT limits native chaining depth to one
by default to avoid overflowing the Windows stack; all dispatch remains native.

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
