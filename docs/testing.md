# Validation and acceptance

Current evidence: source/documentation inspection only. No test, build or PSP session
has run in this repository. The matrix below is an acceptance specification, not
a record of passes. Hardware/software inputs have not been supplied for execution.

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

Every row is **not run**. Titles/revisions, firmware and durations are chosen with
the user's authorized local inputs; no compatibility is inherited from upstream.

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
