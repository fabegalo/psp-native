param([Parameter(Mandatory=$true)][string]$Executable)
$ErrorActionPreference = 'Stop'
$previous = $env:PSP_NATIVE_GE_READS
try {
    $env:PSP_NATIVE_GE_READS = 'checked'
    $checked = & $Executable
    if ($LASTEXITCODE) { throw 'Checked GE execution failed' }
    $env:PSP_NATIVE_GE_READS = 'direct'
    $direct = & $Executable
    if ($LASTEXITCODE) { throw 'Direct GE execution failed' }
    $expected = @($checked | Where-Object { $_ -like 'GE image sequence digest=*' })
    $actual = @($direct | Where-Object { $_ -like 'GE image sequence digest=*' })
    if ($expected.Count -ne 1 -or $actual.Count -ne 1 -or $expected[0] -ne $actual[0]) {
        throw "RAM/VRAM sequence or GE counters differ: $expected / $actual"
    }
    Write-Output $actual[0]
} finally {
    $env:PSP_NATIVE_GE_READS = $previous
}
