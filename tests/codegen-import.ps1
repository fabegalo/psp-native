param([Parameter(Mandatory=$true)][string]$Codegen)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Join-Path ([IO.Path]::GetTempPath()) ('psp-native-import-test-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $root | Out-Null
try {
    $bytes = [byte[]]::new(0x6A0)
    function U16([int]$At,[uint16]$Value) { [Array]::Copy([BitConverter]::GetBytes($Value),0,$bytes,$At,2) }
    function U32([int]$At,[uint32]$Value) { [Array]::Copy([BitConverter]::GetBytes($Value),0,$bytes,$At,4) }
    function Text([int]$At,[string]$Value) { $encoded=[Text.Encoding]::UTF8.GetBytes($Value);[Array]::Copy($encoded,0,$bytes,$At,$encoded.Length) }
    Text 0 ([string][char]0x7f+'ELF');$bytes[4]=1;$bytes[5]=1;$bytes[6]=1
    U16 16 2;U16 18 8;U32 20 1;U32 24 0x08804000;U32 28 52;U32 32 0x600
    U16 40 52;U16 42 32;U16 44 1;U16 46 40;U16 48 4;U16 50 3
    U32 52 1;U32 56 0x100;U32 60 0x08804000;U32 64 0x08804000
    U32 68 0x400;U32 72 0x400;U32 76 5;U32 80 16
    U32 0x100 (0x0C000000 -bor ((0x08804200 -shr 2) -band 0x03FFFFFF))
    U32 0x108 0x03E00008;U32 0x300 0x03E00008
    Text 0x184 'import_test';U32 0x1AC 0x088040C0;U32 0x1B0 0x088040D4
    U32 0x1C0 0x08804100;$bytes[0x1C8]=5;U16 0x1CA 1;U32 0x1CC 0x08804120;U32 0x1D0 0x08804200
    Text 0x200 'sceCtrl';U32 0x220 0x1F803938
    $names = "`0.text`0.rodata.sceModuleInfo`0.shstrtab`0"
    Text 0x500 $names
    U32 0x628 1;U32 0x62C 1;U32 0x630 6;U32 0x634 0x08804000;U32 0x638 0x100;U32 0x63C 16
    U32 0x650 7;U32 0x654 1;U32 0x658 2;U32 0x65C 0x08804080;U32 0x660 0x180;U32 0x664 52
    U32 0x678 29;U32 0x67C 3;U32 0x688 0x500;U32 0x68C $names.Length
    $elf = Join-Path $root 'import.elf'
    function Generate([string]$Name,[string]$Base='0x08804000') {
        [IO.File]::WriteAllBytes($elf,$bytes)
        $generated = Join-Path $root $Name
        $info = [Diagnostics.ProcessStartInfo]::new()
        $info.FileName=$Codegen;$info.UseShellExecute=$false;$info.CreateNoWindow=$true
        foreach ($arg in @($elf,'--auto',$generated,$Base,'0x4000')) { $info.ArgumentList.Add($arg) }
        $process = [Diagnostics.Process]::Start($info)
        if (-not $process.WaitForExit(5000)) { $process.Kill($true);$process.WaitForExit();throw 'Code emission did not terminate' }
        if ($process.ExitCode) { throw 'ELF fixture was rejected by codegen' }
        return $generated
    }
    foreach ($target in @(0x08804200,0x08808200)) {
        U32 0x100 (0x0C000000 -bor (($target -shr 2) -band 0x03FFFFFF))
        U32 0x1D0 $target
        $generated = Generate "import-$target"
        $registry = Get-Content -LiteralPath (Join-Path $generated 'generated_registry.cpp') -Raw
        $unit = Get-Content -LiteralPath (Join-Path $generated 'generated_unit_0000.cpp') -Raw
        $boundary = 'ctx.pc = 0x{0:X8}u;' -f $target
        if (-not $registry.Contains('sceCtrl') -or -not $unit.Contains($boundary)) { throw 'Missing import dispatch boundary' }
    }
    foreach ($instruction in @(0x486000FF,0x486100FF,0x48E100FF)) {
        U32 0x100 $instruction
        $generated = Generate "vfpu-$instruction"
        $unit = Get-Content -LiteralPath (Join-Path $generated 'generated_unit_0000.cpp') -Raw
        $expected = if ($instruction -eq 0x486000FF) { 'rt.memory().memory_barrier();' } else { 'reserved VFPU transfer register' }
        if (-not $unit.Contains($expected) -or $unit.Contains('<255u>')) { throw 'Incorrect VFPU interlock or reserved-register lowering' }
    }
    # Both modes route the same address and value through the checked AOT view.
    U32 0x100 0x8CA40008L
    U32 0x104 0xACA4000CL
    $generated = Generate 'shared-access'
    $unit = Get-Content -LiteralPath (Join-Path $generated 'generated_unit_0000.cpp') -Raw
    $registry = Get-Content -LiteralPath (Join-Path $generated 'generated_registry.cpp') -Raw
    $header = Get-Content -LiteralPath (Join-Path $generated 'generated_units.hpp') -Raw
    foreach ($op in 'load32','store32') {
        if (-not $unit.Contains("access_$op(aot_mem, ctx_gpr[5]") -or
            -not $registry.Contains("view.aot_$op(address") -or -not $header.Contains("view.aot_$op(address")) {
            throw "Missing shared or inline memory access for $op"
        }
    }
    U32 0x104 0
    # MUL.S keeps Allegrex's default NaN for inf*0 by testing the product (fpu_lowering_tests checks the equivalence).
    U32 0x100 0x460C6002
    $generated = Generate 'mul-s'
    $unit = Get-Content -LiteralPath (Join-Path $generated 'generated_unit_0000.cpp') -Raw
    if (-not $unit.Contains('ctx_fpr = ctx.fpr.data();') -or -not $unit.Contains('ctx_gpr = ctx.gpr.data();') -or $unit.Contains('ctx.fpr[') -or $unit.Contains('ctx.gpr[')) { throw 'AOT register views must alias the live context' }
    if (-not $unit.Contains('const float product = fs * ft; if (product != product && fs == fs && ft == ft) ctx_fpr[0] = std::bit_cast<float>(0x7FC00000u); else ctx_fpr[0] = product;') -or $unit.Contains('std::isinf')) { throw 'Unexpected MUL.S lowering' }
    # C.EQ.S tests NaN operands by self-comparison instead of an out-of-line classification call.
    U32 0x100 0x46020832
    $generated = Generate 'c-eq-s'
    $unit = Get-Content -LiteralPath (Join-Path $generated 'generated_unit_0000.cpp') -Raw
    if (-not $unit.Contains('ctx.set_fpu_condition((!(ctx_fpr[1] != ctx_fpr[1] || ctx_fpr[2] != ctx_fpr[2]) && ctx_fpr[1] == ctx_fpr[2]));') -or $unit.Contains('std::isnan')) { throw 'Unexpected C.EQ.S lowering' }
    foreach ($opcode in @(0x08000000,0x0C000000)) {
        U32 0x100 ($opcode -bor ((0x0880C000 -shr 2) -band 0x03FFFFFF))
        $generated = Generate "unprepared-$opcode"
        $unit = Get-Content -LiteralPath (Join-Path $generated 'generated_unit_0000.cpp') -Raw
        if (-not $unit.Contains('ctx.pc = 0x0880C000u') -or $unit.Contains('&recomp_unit_0002')) { throw 'Unprepared target must use exact native lookup with its real PC' }
    }
    foreach ($item in @(@(0xBE5B0000L,'cache_operation(27u, ctx_gpr[18]'),@(0xF8000002L,'rt.memory().copy_in(vfpu_address, vfpu_bytes)'))) {
        U32 0x100 $item[0]
        $generated = Generate "cache-$($item[0])"
        $unit = Get-Content -LiteralPath (Join-Path $generated 'generated_unit_0000.cpp') -Raw
        if (-not $unit.Contains($item[1])) { throw 'Cache/writeback instruction lost its explicit runtime contract' }
        if ($item[0] -eq 0xF8000002L -and ($unit.Contains('Cached VFPU writeback') -or
                -not $unit.Contains('Invalid VFPU quad store range/alignment'))) {
            throw 'Streaming quad stores must accept cached aliases and still validate alignment and range'
        }
    }
    foreach ($item in @(@(0xFFFF0000L,'ctx.eat_vfpu_prefixes(); // vnop'),@(0xFFFF0320L,'memory_barrier(); // vflush/vsync retain'),@(0xFFFF040DL,'memory_barrier(); // vflush/vsync retain'))) {
        U32 0x100 $item[0]
        $generated = Generate "vfpu-sync-$($item[0])"
        $unit = Get-Content -LiteralPath (Join-Path $generated 'generated_unit_0000.cpp') -Raw
        if (-not $unit.Contains($item[1])) { throw 'VFPU synchronization lost its memory/prefix contract' }
    }
    U32 0x100 0x2108FFF0
    $generated = Generate 'signed-immediate'
    $unit = Get-Content -LiteralPath (Join-Path $generated 'generated_unit_0000.cpp') -Raw
    if (-not $unit.Contains('execute_signed_add_immediate(8u, 8u, -16)') -or -not $unit.Contains('rt.arithmetic_overflow(0x08804000u, 0x2108FFF0u)')) { throw 'ADDI lost its signed immediate or overflow boundary' }
    U32 0x100 0xD03C8080L
    $generated = Generate 'vfpu-integer-pack'
    $unit = Get-Content -LiteralPath (Join-Path $generated 'generated_unit_0000.cpp') -Raw
    if (-not $unit.Contains('ctx.execute_vfpu_vi2x(0u, 0u, 4u, 0u)')) { throw 'VFPU integer packing lost its generic lowering' }
    foreach ($item in @(@(0xD04A0020L,'ctx.execute_vfpu_vsgn(32u, 0u, 1u)'),@(0xD04A8182L,'ctx.execute_vfpu_vsgn(2u, 1u, 4u)'))) {
        U32 0x100 $item[0]
        $generated = Generate "vsgn-$($item[0])"
        $unit = Get-Content -LiteralPath (Join-Path $generated 'generated_unit_0000.cpp') -Raw
        if (-not $unit.Contains($item[1])) { throw 'VSGN register or vector length mismatch' }
    }
    # BNE delay-slot LUI and the taken ADDIU form a callback pointer.
    # Neither the fallthrough nor the branch itself jumps to the callback.
    U32 0x63C 0x60
    U32 0x100 0x14800007;U32 0x104 0x3C050880
    U32 0x124 0x03E00008;U32 0x140 0x03E00008
    foreach ($low in @(0x24A54040,0x24C54040)) {
        U32 0x120 $low
        $generated = Generate "taken-pointer-$low"
        $unit = Get-Content -LiteralPath (Join-Path $generated 'generated_unit_0000.cpp') -Raw
        if ($unit.Contains('L_08804040:') -ne ($low -eq 0x24A54040)) {
            throw 'Taken target must use the matching delay-slot register for a callback address'
        }
    }
    # Taken successor sets another argument, then finishes the pointer in JAL's delay slot.
    U32 0x124 (0x0C000000 -bor (0x08804200 -shr 2))
    U32 0x128 0x24A54040;U32 0x12C 0x03E00008;U32 0x130 0
    foreach ($move in @(0x00003025,0x00002825)) {
        U32 0x120 $move
        $generated = Generate "taken-call-$move"
        $unit = Get-Content -LiteralPath (Join-Path $generated 'generated_unit_0000.cpp') -Raw
        if ($unit.Contains('L_08804040:') -ne ($move -eq 0x00003025)) {
            throw 'Track a taken delay-slot pointer up to the call unless its register is overwritten'
        }
    }
    # A model with 64 MiB of RAM also runs modules above the first 32 MiB.
    for ($at=0;$at -lt $bytes.Length;$at+=4) {
        $value = [BitConverter]::ToUInt32($bytes,$at)
        if ($value -ge 0x08804000 -and $value -lt 0x08810000) { U32 $at ($value+0x02800000) }
    }
    $generated = Generate 'high-memory' '0x0B004000'
    $unit = Get-Content -LiteralPath (Join-Path $generated 'generated_unit_0000.cpp') -Raw
    if (-not $unit.Contains('L_0B004000:')) { throw 'Missing code above the first 32 MiB' }
    Write-Output 'Imports, VFPU transfers/packing, native targets, cache and signed immediate instruction contracts passed.'
} finally {
    $resolved = [IO.Path]::GetFullPath($root)
    if (-not $resolved.StartsWith([IO.Path]::GetFullPath([IO.Path]::GetTempPath()),[StringComparison]::OrdinalIgnoreCase) -or [IO.Path]::GetFileName($resolved) -notlike 'psp-native-import-test-*') { throw 'Unsafe fixture cleanup path' }
    Remove-Item -LiteralPath $resolved -Recurse -Force
}
