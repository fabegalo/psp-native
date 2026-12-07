# Standalone ATRAC decoder source

These seventeen source/header files retain their individual LGPL-2.1-or-later
notices, including the original FFmpeg authors. They were obtained from
[PPSSPP ext/at3_standalone at f724f8626abc2885891fb7e373f70a0e41577be0](https://github.com/hrydgard/ppsspp/tree/f724f8626abc2885891fb7e373f70a0e41577be0/ext/at3_standalone).
Exact imported file names and normalized source SHA-256 values are recorded in
[deps.lock.json](../../deps.lock.json). No decoder source changes are applied.
This README is project documentation and is outside that imported file list.

The separately authored BSD-3-Clause compatibility, allocator, logging and C ABI
adapters live in [src/atrac_host](../../src/atrac_host). Upstream `compat.h`,
`compat.cpp`, `at3_decoders.h`, CMake and Common headers are not included.
Only scalar decoder DSP is enabled. No PPSSPP CPU, HLE, GPU or executor is linked.
The complete DLL's combined LGPL obligations remain applicable.

On Windows, configure the repository as described in its README, then run:

```powershell
cmake --build build --config Release --target psp_atrac
```

The output is `build/Release/psp_atrac.dll`, accompanied by
`ATRAC-LGPL-2.1.txt`. The console runtime uses the C ABI in
[atrac_decoder.h](../../src/atrac_decoder.h); a rebuilt compatible DLL can replace
this file. The executable must not statically embed these decoder sources.
Corresponding source includes this directory, the BSD adapters, the public C header,
the repository CMake configuration and [the license](../../licenses/ATRAC-LGPL-2.1.txt).
Preserve these sources and notices with any binary distribution, including changes
and build configuration needed to rebuild the exact decoder.

This integration was explicitly approved as A4 on 2026-12-07. Building the DLL
alone does not establish PSP streaming/loop/delay semantics or game audio playback.
