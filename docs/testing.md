# Validation and acceptance

Current evidence (2026-12-07): Windows x64 Release builds of the content CLI and
approved upstream tools; bounded content regressions and upstream regressions;
read-only inspection of the user's three game ISOs and two firmware PBPs; import
and native execution of LEGO Batman's original plain ELF/PRX startup through kernel,
AV modules, audio-device reservation, controller configuration and GE initialization.
Codec checks decoded original authorized ATRAC/PSMF media. The original copyright/
legal screen, original 3D DC intro and animated original title screen were visually inspected in the
software-rendered output. Guest-driven ATRAC now supplies nonzero PCM to Windows
playback, and the maintainer confirmed audible game output. Active controls were
read by original code, and the maintainer subsequently confirmed working controls.
START reached a menu-effect SAS pitch request, which exposed the missing resampler.
After the shared fix, the original New Game / Load Game / Options menu opened.
New Game then exercised the original movie loop and advanced to the first chapter's
3D introduction. Video images from both sequences were visually inspected.
After the fog fix, the first Gotham street rendered with the original HUD/characters.
The maintainer confirmed reaching gameplay and reported very slow execution.
Sustained correctness, auditory quality, performance, firmware execution and complete gameplay remain
unqualified.
The acceptance matrices below remain requirements, not passes.

## Observed integration evidence

| Check | Actual result / limit |
| --- | --- |
| ISO content | Chains of Olympus, Ghost of Sparta and LEGO Batman were read without mounting or copying whole game trees. Their main EBOOTs are packaged; LEGO's BOOT.BIN is plain ELF. |
| Real ELF analysis | LEGO module nu2api_psp: 183 imports; 70,376 relocations, zero invalid/unsupported relocations; 9,280 function seeds after executable-section refinement. Analysis reports unsupported instruction occurrences too; these are not implemented merely because code generation exists. |
| Offline AOT | The initial corpus contained 216 units. Refining mixed code/data segments produces 199 C++ units and 183 import wrappers from the same original module. Both the diagnostic `/Od /Ob0` library and a fresh Release `/O2` preparation compiled successfully; the latter entered original native startup. The compiled-module receipt is not a gameplay certificate. |
| Native progression | Original startup exercised memory/thread synchronization, AV modules, Memory Stick callbacks, async disc reads, GE lists and controller reads. Legal/3D intro/title images and the original New Game menu were visually inspected. New Game executed the original MPEG refill/decode/drain/cleanup loop and reached the first playable Gotham street with original HUD/characters. The maintainer confirmed gameplay and very slow execution. Sustained correctness remains unqualified. This is direct game-module startup, not firmware boot. |
| Codec backends | A4-approved standalone ATRAC DLL decoded 65,536 samples/channel with nonzero PCM from original media; Windows Media Foundation decoded 32 original AVC frames. These were codec probes, not guest-produced playback or game rendering. |
| ATRAC loop contracts | Original-media probes complete two exact-length resident finite / streamed infinite passes, match restart PCM, and require file-offset rewind through the guest ring. A nonlooping original track returns the real no-loop error. A two-frame decoder preroll is compared with sequential original decoding. Internal streaming loops with a tail still require second-buffer integration. |
| MPEG HLE bridging | A separate service probe using original media produced 32 colored AVC pictures and 44 ATRAC frames with nonzero PCM. Prepared test callbacks block/resume, preserve GP/caller context and wrap/refill the guest ring. This probe uses an authored service caller; the original-game movie execution is listed separately above. |
| SAS resampling | PCM/VAG regressions cover fractional pitch across grains, midstream pitch changes, pause, loop-boundary interpolation, finite ends and maximum-pitch startup spanning grains. Hardware differential timing/envelope qualification remains required. |
| First-level GE blocker | Loading the first level reached enabled fog and stopped explicitly. The shared GE now has vertex fog saturation, screen-linear interpolation, RGB blend and through-mode bypass regressions. The original flow then reached the Gotham street with HUD/characters; the maintainer confirmed gameplay, with very slow execution. Full float24/plane arithmetic and sustained correctness remain unqualified. |
| Performance investigation | The initial diagnostic AOT/software runtime reached gameplay but was slow. Subsequent optimized AOT, Direct3D and software optimization experiments did not establish an equivalent gameplay image or controlled speedup; the maintainer reported corruption and rejected Direct3D. The previous runtime and preserved diagnostic library were restored together in a clean build: 14 focused tests passed and the original DC intro rendered. A receipt with a deliberately incorrect library SHA-256 was rejected before linking. All 202 generated output hashes match between diagnostic and optimized preparations. On 2026-12-08 the restored diagnostic AOT plus opt-in read candidate again reached Gotham gameplay; the maintainer confirmed gameplay and continuing slowness. The street/HUD/characters were captured and inspected without the large Direct3D deformation. This establishes restoration of that observed scene, not full graphics or speed qualification. Intro profiling indicated software GE dominates, but changing-scene intervals are not comparative FPS measurements. |
| Candidate GE reads | Const contiguous physical reads match scalar device reads over unaligned RAM, EDRAM mirrors and scratchpad aliases, cache writeback and live device updates. Region-boundary failures and executable-write guards remain intact. The two GE modes produce the same rolling RAM/VRAM sequence digest and counters across the focused graphics suite. The candidate remains opt-in. It reached original Gotham gameplay with recognizable street/HUD/characters; the maintainer reported continued slowness. No controlled gameplay speedup is established. |
| Signed GE vertices | A new 256×128 scene reproduced the fast accessor's return-type defect: float vertices rendered 18,432 pixels while equivalent negative signed-short vertices rendered none. Restoring `uint16_t` makes negative 8/16-bit XYZ match the float image in checked/direct and serial/four-lane paths. A through-mode case covers negative X/Y with depth 65,534. All 20 focused tests pass after the fix. Native corrected-scene/gameplay verification continues separately. |
| Software worker candidate | Checked serial, live-view serial and four-lane rendering produce identical complete RAM/VRAM and counters in the graphics/feedback fixture. It covers indexed palettes/reload, depth/stencil/blend, horizontal/vertical feedback, CPU cache visibility, executable guards, worker exceptions/reuse and floating-environment propagation. The older graphics sequence also retains its prior rolling RAM/VRAM digest. Real-scene throughput and sustained correctness remain separate gates. |
| Same-session GE timing | In a stationary original Gotham scene, four-lane GE work averaged about 151 ms per completed list versus 171 ms serial (roughly 12% lower GE cost). The two sampled windows had about 438k/434k written pixels and 59.1k/58.3k triangles per list. This is an approximate scene comparison with small animation changes, not bit-identical benchmark input or guest FPS. Whole-game performance remains insufficient/unqualified. |
| Clipping allocations / Release candidate | One/two/three vertices behind the near plane produce 6,912 / 2,304 / 0 pixels before replacing heap polygons with four bounded stack vertices. The new path passes those cases, the prior rolling RAM/VRAM image digest and all 20 focused tests. A separate native executable links the receipt-verified `/O2` corpus; on 2026-12-08 timed controller automation reached original Gotham gameplay/HUD and produced visible left/right movement, camera tracking and a jump. This establishes that observed interactive scene, not sustained correctness or a controlled performance gain. |
| PC keyboard delivery | Queued taps, held keys, simultaneous input and focus-loss tests pass. The original native game consumed six button samples after a short tool-generated press with the corrected adapter; previously the counter stayed zero. Tool-generated input then selected the original New Game flow and reached the chapter introduction and Gotham gameplay. |
| Timed controller automation | On 2026-12-08 the opt-in adapter drove the receipt-verified `/O2` candidate through original title START, New Game/cross, the original movie and chapter introduction, and loading-screen START into Gotham gameplay with the original HUD. Held analog right/left visibly moved Batman and tracked the camera; cross produced a visible jump. Native acceptance logs and fresh window captures confirm those actions without manual key presses. START/cross/analog timeout and parser/publisher regressions pass. Execution remains slow; no physical-controller or full gameplay certification follows from this virtual-input check. |
| Wide CPU reads | Byte/wide differential checks cover unaligned cache-line crossings, RAM/EDRAM/scratchpad, cached/uncached aliases, mirror wraps and rejected region-end reads. Existing dirty-cache, physical-device visibility and executable-guard checks remain active. One million repeated cached word reads measured about 71 ms before and 13 ms after coalescing; this is an authored memory probe, not a gameplay FPS result. All 22 tests passed after the memory change. |
| Filter selection | Perspective minification/magnification scenes compare all four nearest/bilinear min/mag combinations against the corresponding uniform-filter images. Complete RAM/VRAM and counters remain equal between checked, live-view serial and four-lane paths. The legacy graphics sequence retains digest `230a765d85c18ae0`. |
| Updated native performance candidate | A fresh `/O2` preparation with patch 13 reproduced all 202 generated output hashes, compiled, and received a new verified lock/library receipt. Reusing the old dependency receipt was explicitly rejected. The updated software runtime reached original Gotham gameplay/HUD, with visible analog movement and a jump; fresh captures were inspected. All 22 tests passed with the final window-polling change. F8 input disabled/re-enabled GE workers through the real window queue. Native main-thread cache lookup samples fell from about 8% to 3–4%; separate 300-sample stacks attributed 35 Windows calls to the host message pump before the polling bound and 10 after it. These are varying first-level scenes, not deterministic FPS comparisons. Texture/raster work and full-speed gameplay remain unresolved. |
| Runtime cost attribution | Each `Perf` second reports exclusive host time for guest AOT, scheduler, host pump, GE, presentation, idle, kernel, audio, video, I/O and other HLE work, plus GE draws/pumps/stall breaks, MPEG access units/pictures/video PTS, PCM per channel, the last opened file and every file opened during that second. `PSP_NATIVE_HLE_COUNTS` adds the most frequent imports. These are host diagnostics, not PSP cycle timing. |
| Per-draw GE state | Fragment/texture snapshots, exact inline helpers and prefix-only CLUT re-decoding keep the rolling raster digest `e2da5a9ac327f30e` in checked and direct reads; 240 randomized partial CLUT reloads match full decoding. A confounded Gotham comparison (the newer stationary scene had 2.2x the triangles) measured about 39% less GE time per frame, 9.7 fps and 103 ms frametime. Gotham gameplay remains far below original speed. |
| Host audio pacing | The original intro movie advanced 0.55 s of video PTS per second while its ATRAC and SAS channels received about 25.6k and 19.2k samples/s. A standalone waveOut probe sustained only ~26k frames/s with four 256-frame buffers unless the device position was polled, and completions arrived in batches; mixing per completed buffer also emptied two-block 256-sample channels. The mixer now follows the device playback position in small steps, 2,048 frames ahead, through eight buffers. The same movie then decoded 28-30 pictures and 21-22 ATRAC units per second, PTS advanced 1.0 s/s, and both active channels received ~44.1k samples/s. A focused test requires gapless 64/256/2,048-sample blocking outputs and detects batched mixing. Latency and auditory quality remain unqualified. |
| Movie presentation | The game's movie player keeps each AVC unit's PTS and drops a picture once audio leads it by two frames. Every access unit had received the latest PES timestamp, freezing video PTS within each GOP, so only two or three pictures per GOP were drawn. With a PES timestamp attached only to the first unit commencing in its packet, register-clamped sprite sampling (35.2 to 8.7 GE ms per list) and decoded pictures written through one physical view (video 209 to 48 ms/s), Gotham-route runs on 2026-12-09 presented 29-30 lists and 29-30 decoded pictures per second after the movie's first three seconds, with about 88.3k host PCM samples/s (44.1 kHz stereo), under 2-4 cores of external load. |
| GE trims and raster batches | Exact per-draw/per-pixel trims and lanes claiming row chunks lowered GE time per list in the Gotham street's in-engine intro cutscene from 97.0 to 92.6 ms. Row-independent draws sharing a color/depth layout now rasterize as one row-parallel batch; a four-lane regression renders a texture written earlier in the batch, a texture overwritten after an earlier draw sampled it and vertices read from pixels a batched draw wrote, and must equal serial rendering (removing any of the three checks fails it). On 2026-12-09, under 1-4 external cores, the intro (about 8k draws, 31k triangles and 0.67M written pixels per list) fell to 46.7/47.9 GE ms per list in two runs and rose from 9.1 to 14.4/14.1 fps; the following window, from the intro's last seconds into early walking gameplay, rose from 7.8 to 11.2/10.8 fps. Runs whose route missed the preloaded gameplay music (see Gotham route phases) idled into actual gameplay instead (about 14.7k draws and 59 ms of guest CPU per list); there, batching lowered GE time per list from 65 to 55 ms and the rate from 8.1-8.3 to 9.2 fps. A lock-free chunk claim with a spinning caller showed no gain within either segment and was not kept. Original gameplay speed is not reached. |
| Optimized AOT units | MSVC skipped its optimizer for 16 KiB unit functions (C4883): 198 of 199 reserved 157 KB of stack at the median. A fresh preparation with 4 KiB units compiled all 793 units without C4883 or other warnings, received a verified receipt and passed every test except a new codegen check written for the sixteenth patch. Its first rendered triangle matched earlier runs. In the street's intro, guest CPU per list fell from 23.1 to 10.3 ms, and in the following window into early walking gameplay from 47.7 to 19.6 ms; the rates rose from 14.4 to 16.9 fps and from 11.2 to 16.5 fps, with GE unchanged at about 49/39 ms per list. A main-thread profile then attributed 60% of samples to the GE, 19% to waits in ntdll, 7% to out-of-line cached guest loads/stores and 3% to generated code. Original gameplay speed is not reached. |
| SDK patches 15–18 and CLUT versions | A fresh preparation under the eighteen-patch lock compiled all 793 units without C4883 or other warnings and received a verified receipt; all 26 tests pass. On 2026-12-09, with 0.9–2.2 external cores busy, the street's intro (about 8.1k draws, 31k triangles and 0.67M written pixels per list in every run) was compared with a same-session run of the previous build: 16.5 → 18.7/18.7 fps, guest CPU 10.3 → 9.7/9.3 ms and GE 49.8 → 43.6/42.5 ms per list with four lanes. With CLUT versions every remaining queue landing occurs when pump() returns, 42–52 times per list, and the lanes write 98–99.9% of the pixels. Without the shrinking worker chunks one run measured 44.9 GE ms per list. Chain depth 48 measured 9.1–9.2 guest ms per list against 9.3–9.7 at depth 1, within run-to-run spread, and was not adopted. A main-thread profile in the intro attributes 66% of samples to the GE (48% rasterizing, 15% geometry), 14% to waits and sleeps in ntdll and 7.5% to generated guest code. Original gameplay speed is not reached. |
| Gotham route phases and raster overlap | Perf lines now list every file opened in each second (`opened=`). They show that the game opens the gameplay music beside the street's in-engine intro cutscene, whose audio opens about 33 s before the level's animation file that starts walking gameplay, so the earlier music marker began the stationary window in the intro in some runs and in actual gameplay in others. The route now waits for the animation file; the quiet-street and stationary figures in the rows above are that intro. On 2026-12-09, with 0.3–0.7 external cores busy, alternating same-session runs with eight lanes compared the previous build with batches that the lanes rasterize while the GE decodes the next draws: intro 23.2/23.0 → 24.0/23.7 fps (GE 29.7/29.6 → 27.5/27.8 ms per list, about 8.1k draws per list), stationary gameplay 14.6/13.9 → 15.0/14.8 fps (GE 41.7/41.5 → 40.2/40.0 ms) and walking 14.9/14.5 → 15.5/15.7 fps (GE 40.5/40.9 → 36.9/37.8 ms). Four lanes of the previous build measured 19.1 fps in the intro and 14.1/13.9 fps stationary/walking. Gameplay spends about 23 ms of guest CPU per list against 9 ms in the intro. A gameplay main-thread profile attributes 46% of samples to the GE (vertex decoding 12%, lighting 9%, geometry and triangle setup 12%), 22% to generated guest code and 19% to waits in ntdll. All 26 tests pass. Original gameplay speed is not reached. |
| Per-draw lighting vectors and vertex runs | Normalizing view, directional, halfway and spotlight vectors once per draw and decoding a non-indexed draw's vertices from one checked run keep results bit-exact; a lighting check swaps two directional lights between slots, a triangle reads its vertices from the last row of a batch the lanes still rasterize, and the parallel suite also runs with direct GE reads. All 27 tests pass. On 2026-12-09, with 0.3–1.6 external cores busy, alternating eight-lane runs lowered stationary gameplay GE time from 40.0–40.4 to 38.4/38.6 ms per list and raised lists per second by about 3%; walking and the intro stayed within run-to-run spread. In the gameplay profile light() fell from 8.7% to 6.5% of main-thread samples and raw_pointer() from 2.1% to 0.9%; vertex decoding stays at 12%, mostly skinning that truncates to 24 bits after every operation. |
| Vectorized skinning and triangle setup | On x86-64, SSE2 runs the three rows of each skinned position and normal sum side by side, repeating the scalar formula's multiplies, adds and 24-bit truncations in order; a differential test compares one million random cases, including signed zeros, denormals and overflow, bit for bit. Triangle setup takes clip-plane rejection bits and screen positions recorded once per vertex, and the seeded raster digest keeps the exact VRAM, depth, stencil and counters. All 28 tests pass. On 2026-12-09, with 0.3–0.7 external cores busy, alternating eight-lane runs measured: skinning lowered stationary gameplay GE time from 38.3/38.7 to 36.7/36.8 ms per list (13.5–13.6 to 14.0 lists per second) and intro GE time from 27.5/27.8 to 27.0/27.1 ms; the per-vertex setup then lowered them from 36.6/36.7 to 36.2/36.2 ms and from 27.2/27.3 to 26.9/26.9 ms, reaching 15.5–15.8 fps stationary and 24.1 fps in the intro. Walking varied more between runs than between builds. With skinning alone, the GE fell from 45% to 41% of main-thread samples in the gameplay profile and vertex decoding from about 13% to 10%; waits in ntdll stayed near 19%. Original gameplay speed is not reached. |
| Memory and scheduling | Executable writes are rejected through aliases, AOT views, bulk writes and device paths. Focused checks cover thread-local ABI, native-loop preemption, CB/device waits and interrupts restoring the original context. |
| Data-cache visibility | Focused checks require cached writes to remain hidden from physical devices until writeback, stale CPU reads after device writes until invalidation, and dirty lines overwriting uncached writes. Replacement/locking/cycle behavior and all-model geometry remain unqualified. |
| Shared blocker | Before the patch, generation repeated one direct-import call indefinitely. Same-unit/cross-unit ELF fixtures now require correct import handoff and termination within five seconds. |
| VFPU compile blocker | The real module reached a register-255 static assertion. A second emitter patch preserves its synchronous interlock boundary and emits explicit stops for other reserved transfers; assertions remain intact. Native optimized compilation was interrupted after the failure; diagnostic modules use `/Od /Ob0`, without a performance claim. |
| Unprepared-target blocker | Native compilation exposed references to units absent from the emitted corpus. Exact native target handoff replaces those references; independent J/JAL fixtures verify the target PC and absence of phantom unit symbols. No interpreter is introduced. |
| Firmware inputs | Both supplied PBP packages declare UPDATER_VER 6.61; ordinary/Go inputs have different payloads and BOOTABLE metadata. PBP bounds and metadata were inspected; signatures, PSAR extraction, installed flash modules and boot were not validated. |
| Persistence/output | No save/reload, original HOME return, full auditory-quality check or physical controller qualification yet. Initial directory/callback/capacity services use the local Memory Stick state folder. |

Local source identities, module analysis, catalogs, translations and build receipts
remain ignored. Metadata/version inspection does not establish firmware authenticity.

## Controller automation

Set an absolute `PSP_NATIVE_INPUT_FILE` path before launching `psp-session`. Use a
fresh file for each session. The adapter reads at most 256 bytes every 50 ms when
the host pump runs. Commands are five unsigned decimal fields:

```text
SEQUENCE BUTTONS ANALOG_X ANALOG_Y DURATION_MS
1 8 128 128 700
```

Sequences must increase within a session. Buttons use the PSP mask (START=8,
cross=16384, up=16, right=32, down=64, left=128); analog axes range from 0 to 255,
with 128 neutral. Holds last 1–10000 ms from acceptance. Duration zero requires
buttons=0 and both axes=128 and immediately restores physical input. A timed neutral
command suppresses physical input until expiry. Holds expire even if the file is
removed; unchanged files never repeat a hold. Invalid input is explicitly rejected.

Publish atomically with PowerShell 7, using a private path under `.local/automation`:

```powershell
./scripts/send-input.ps1 -File "$PWD/.local/automation/session.input" -Sequence 1 -Buttons 8 -DurationMs 700
```

The script reports submission. Wait for `Host automation accepted: id=1` in the
native session log, allow the hold to expire, and inspect a fresh original-game
capture before issuing a state-dependent command. A single command slot is used;
overwriting it before acceptance may discard the previous command. This is virtual
controller evidence, separate from physical-controller qualification. No original
menu, game logic, HLE result or progression flag is replaced.

The focused test covers START/cross holds, axis limits, expiry, stale/replayed IDs,
neutral release, missing/deleted files and malformed/oversized commands. The command
publisher is checked for atomic output, rejected button/release values and path
containment. Real original-menu progression is recorded separately from these checks.

## Focused correctness checks

| Area | Required checks |
| --- | --- |
| Content | Malformed/truncated/oversized ELF/PBP/PRX and containers, overflow-safe ranges, paths and mount isolation, content hashes, modules beyond the main EBOOT, import/export library/version identity. |
| AOT/Allegrex | Branch/delay slots and likely branches, indirect entries, exceptions, COP0/COP1, ABI/stack/GP/HI/LO, unaligned accesses and memory aliases. Unknown opcodes/NIDs/targets must fail explicitly. |
| VFPU | Prefix consumption and retention, register/matrix aliasing, saturation/masks, bit conversions, NaNs/denormals/rounding and transcendental tolerances derived from hardware. |
| Invalidation | CPU/DMA writes through aliases, guest cache operations, module relocation/unload/reload, stale direct chains and import callbacks; known variants execute and unknown variants stop. Change source, ABI, compiler or patch to prove stale receipts are rejected. |
| Runtime | Thread priorities/waits, callbacks, IRQ masking, timers, PRX lifecycle, NID errors and device ordering in virtual time; no host wall-clock substitution for guest ordering. |
| Media Engine | Mailbox/shared memory/DMA/IRQ ordering and original ME program execution separately from HLE codec output; startup/reset and scheduler interaction. |
| GE/display | List control flow/stalls, SIGNAL/FINISH and callbacks, framebuffer/readback feedback, transfer ordering, clipping, skinning/morphing, curves, texture/CLUT/swizzle formats, blend/depth/stencil/alpha/fog, vblank and display buffer switches. |
| Audio/video | Exact queue/buffer consumption, latency/blocking and underruns, nonzero PCM, audible host playback, ATRAC stream/seek/loop behavior, video frame/audio synchronization. A buffer counter or generated tone does not validate original game audio. |
| Storage/models | Read-only originals, model-correct absent devices, UMD events/timing, ms0/ef0 distinction, save/load, flash overlay isolation, interrupted writes/recovery and HOME persistence. |

Use PSPSDK headers and independently built samples with verified individual rights.
The requested pspdev/pspautotests URL is unavailable; the discovered hrydgard corpus
has an unresolved root license. Do not vendor it or its media as permissively
licensed. Authorized local differential use and per-file rights must be established;
PPSSPP reference observations remain distinct from physical PSP observations.

## Real-software matrix

The acceptance scenarios below are **not passed**. LEGO has partial native startup
evidence as listed above; it has no gameplay qualification. Titles/revisions,
firmware and durations use authorized local inputs; no compatibility is inherited
from upstream or from successful import/compilation.

| Scenario | Acceptance evidence |
| --- | --- |
| Homebrew A: display/GE + controller | Identify/load original executable/modules; offline AOT compile; guest-rendered output changes in response to input through the real guest API. Include a repeatable progression action. |
| Homebrew B: threads + VFPU + PCM | Independently different program, actual scheduler/VFPU use, guest-produced PCM played through the host audio device, input-driven progression. No source port or replacement game loop. |
| Game A | Exact title ID/revision/hash, all encountered modules, sustained interactive gameplay beyond its menu, original effects/audio/input and save/reload. |
| Game B | Different original title exercising another service/graphics workload; same generic pipeline and runtime, no title logic replacement. |
| Original VSH | Firmware version/generation/hash; original VSH modules and resources; real navigation/output. Identify direct VSH entry separately from reset boot. |
| XMB→game→HOME→XMB | Original game selection, prepared-module transition, game interaction/audio, original exit/HOME behavior, original VSH return, persistent Memory Stick/ef0 and save reload across two cycles and application restart. |
| POWER ON | Entry from reset, original boot firmware/IPL chain as applicable, kernel/module initialization and original VSH; no direct-vsh receipt relabeled as boot. |
| Suspend/resume | Original callbacks, paused clocks/device queues/IRQs/DMA, resumed audio/video/input and unchanged persistent data; explicitly unsupported until exercised. |
| Five hardware profiles | Separately demonstrate correct RAM partitions, firmware generation, storage/media and absent/present peripherals. A menu selection is not hardware support. |

For a session record source/firmware/tool/runtime revisions, host configuration,
renderer, steps/duration, visible progression, input source, audio production versus
playback, saves and stop reason. Separate headless pixels, software-rendered window
output, real-GPU output, virtual input and physical-controller evidence. Keep useful
compact measurements; proprietary captures, RAM and translations stay private.

Run the smallest regression for each coherent change, then the affected original
integration flow. Builds and synthetic regressions do not establish playability.
Documentation changes require local link, content and diff checks only. There is
no CI badge or test count until real checks exist and have actually run.
