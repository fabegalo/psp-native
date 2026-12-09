param(
    [Parameter(Mandatory=$true)][string]$File,
    [Parameter(Mandatory=$true)][UInt64]$Sequence,
    [Parameter(Mandatory=$true)][UInt32]$Buttons,
    [byte]$AnalogX=128,
    [byte]$AnalogY=128,
    [ValidateRange(0,10000)][int]$DurationMs=700
)
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
$directory=[IO.Path]::GetFullPath((Join-Path $root '.local/automation'))
$target=[IO.Path]::GetFullPath($File)
if (!$target.StartsWith($directory+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)) {
    throw 'Input commands must stay inside this repository .local/automation directory'
}
if (!$Sequence -or ($Buttons -band 0xFFFF0C06) -or (!$DurationMs -and ($Buttons -or $AnalogX -ne 128 -or $AnalogY -ne 128))) {
    throw 'Invalid sequence, PSP buttons or neutral-release command'
}
$parent=Split-Path $target -Parent
New-Item -ItemType Directory -Force -Path $parent | Out-Null
$temporary=Join-Path $parent ([guid]::NewGuid().ToString('N')+'.tmp')
try {
    [IO.File]::WriteAllText($temporary,"$Sequence $Buttons $AnalogX $AnalogY $DurationMs`n",[Text.UTF8Encoding]::new($false))
    for($attempt=0;;++$attempt){
        try{[IO.File]::Move($temporary,$target,$true);break}
        # The session's reader or a scanner can briefly hold either file (sharing violation or access denied).
        catch [IO.IOException],[UnauthorizedAccessException]{if($attempt -ge 49){throw};Start-Sleep -Milliseconds 20}
    }
    Write-Output "Submitted PSP input $Sequence; wait for the native acceptance log before sending the next command"
} finally {
    if(Test-Path -LiteralPath $temporary){Remove-Item -LiteralPath $temporary}
}
