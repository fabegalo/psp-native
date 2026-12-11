param([Parameter(Mandatory=$true)][string]$Source)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path $PSScriptRoot -Parent
$path = (Resolve-Path -LiteralPath $Source).Path
$inspector = Join-Path $root 'build\Release\psp-content.exe'
if (-not (Test-Path -LiteralPath $inspector)) { throw 'Build psp-native in Release first' }
if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw 'Import expects one ISO, PBP, ELF or PRX file' }
# Hold the source read-only across hashing, inspection and module extraction.
$stream = [IO.File]::Open($path,[IO.FileMode]::Open,[IO.FileAccess]::Read,[IO.FileShare]::Read)
$sha = [Security.Cryptography.SHA256]::Create()
try {
    $hash = ([BitConverter]::ToString($sha.ComputeHash($stream))).Replace('-','').ToLowerInvariant()
    $inventory = & $inspector inspect $path | ConvertFrom-Json
    if ($LASTEXITCODE) { throw 'Content inspection failed' }
    $elf = @($inventory.entries | Where-Object { $_.format -eq 'elf' })
    $entry = $null
    foreach ($candidate in @('PSP_GAME/SYSDIR/EBOOT.BIN','PSP_GAME/SYSDIR/BOOT.BIN','DATA.PSP','module')) {
        $found = @($elf | Where-Object { $_.path -eq $candidate })
        if ($found.Count) { $entry = $found[0]; break }
    }
    $module = $null
    $moduleHash = $null
    if ($null -ne $entry) {
        if ($entry.size -gt 64MB) { throw 'Executable exceeds current 64 MiB preparation limit' }
        $moduleDir = Join-Path $root ".local\catalog\$hash"
        New-Item -ItemType Directory -Force -Path $moduleDir | Out-Null
        $module = Join-Path $moduleDir 'entry.elf'
        # Re-import verifies the exact source range instead of trusting an old extraction.
        $temporary = Join-Path $moduleDir ([guid]::NewGuid().ToString('N')+'.tmp')
        & $inspector extract $path $entry.path $temporary
        if ($LASTEXITCODE) { throw 'Module extraction failed' }
        $moduleHash = (Get-FileHash -LiteralPath $temporary).Hash.ToLowerInvariant()
        if (Test-Path -LiteralPath $module) {
            if ((Get-FileHash -LiteralPath $module).Hash.ToLowerInvariant() -ne $moduleHash) {
                Remove-Item -LiteralPath $temporary
                throw 'Existing module differs; preserved it for investigation'
            }
            Remove-Item -LiteralPath $temporary
        } else { Move-Item -LiteralPath $temporary -Destination $module }
    }
    $catalog = [ordered]@{
        schema_version=1;source_path=$path;source_sha256=$hash;source_bytes=$stream.Length
        container=$inventory.container;entries=@($inventory.entries)
        module_path=$module;module_sha256=$moduleHash
        preparation_status=$(if ($module) {'elf_available'} else {'no_plain_elf_entry'})
        runnable=$false
    }
    $catalogDir = Join-Path $root '.local\catalog'
    New-Item -ItemType Directory -Force -Path $catalogDir | Out-Null
    $destination = Join-Path $catalogDir "$hash.json"
    $pending = Join-Path $catalogDir ([guid]::NewGuid().ToString('N')+'.tmp')
    $catalog | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $pending -Encoding utf8
    Move-Item -LiteralPath $pending -Destination $destination -Force
    Write-Output "Catalog: $destination"
    if ($module) { Write-Output "Offline AOT input: $module" }
    else { Write-Output 'No plain ELF entry: encrypted/compressed firmware or module preparation remains unsupported.' }
} finally { $sha.Dispose(); $stream.Dispose() }
