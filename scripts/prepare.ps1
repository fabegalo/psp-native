param(
    [Parameter(Mandatory=$true)][string]$Module,
    [string]$LoadBase = '0x08804000',
    [string]$Resume,
    [ValidateSet('diagnostic','release')][string]$Optimization='release',
    [string]$CMake
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path $PSScriptRoot -Parent
$source = (Resolve-Path -LiteralPath $Module).Path
if ((Get-Item -LiteralPath $source).Length -gt 64MB) { throw 'Expected one ELF/PRX module, at most 64 MiB; extract it from its container first' }
if (-not $CMake) {
    $command = Get-Command cmake -ErrorAction SilentlyContinue
    if ($command) { $CMake = $command.Source }
    else {
        $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
        $installation = & $vswhere -latest -products '*' -property installationPath
        $CMake = Join-Path $installation 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
    }
}
function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE) { throw "Command failed ($LASTEXITCODE): $Program" }
}
$base = [Convert]::ToUInt32(($LoadBase -replace '^0x',''),16)
if (($base -band 3) -ne 0 -or $base -lt 0x08800000 -or $base -ge 0x0A000000) { throw 'Invalid user-module load base' }
$loadAddress = '0x{0:X8}' -f $base
$tools = Join-Path $root 'build\external\psprecomp\Release'
$build = Join-Path $root 'build'
Invoke-Checked $CMake @('-S',$root,'-B',$build,'-G','Visual Studio 17 2022','-A','x64','-DPSP_NATIVE_AOT_DIR=','-DPSP_NATIVE_REUSE_PREPARED_LIBRARY=OFF',"-DPSP_NATIVE_AOT_OPTIMIZATION=$Optimization")
Invoke-Checked $CMake @('--build',$build,'--config','Release','--target','psp_analyze','psp_recomp','--parallel','3')
foreach ($tool in @('psp_analyze.exe','psp_recomp.exe')) {
    if (-not (Test-Path -LiteralPath (Join-Path $tools $tool))) { throw 'Build the project in Release first' }
}
$sourceHash = (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash.ToLowerInvariant()
$workRoot = Join-Path $root '.local\prepared'
New-Item -ItemType Directory -Force -Path $workRoot | Out-Null
# A fresh transaction never replaces a valid output or interprets content-supplied build files.
$work = if ($Resume) { [IO.Path]::GetFullPath($Resume) } else { Join-Path $workRoot ([guid]::NewGuid().ToString('N')) }
$allowed = [IO.Path]::GetFullPath($workRoot) + [IO.Path]::DirectorySeparatorChar
if (-not $work.StartsWith($allowed,[StringComparison]::OrdinalIgnoreCase)) { throw 'Resume must be inside this repository preparation cache' }
if (Test-Path -LiteralPath (Join-Path $work 'receipt.json')) { throw 'Completed preparation preserved; use a new transaction' }
New-Item -ItemType Directory -Force -Path $work | Out-Null
if (-not (Test-Path -LiteralPath (Join-Path $work 'module.elf'))) { Copy-Item -LiteralPath $source -Destination (Join-Path $work 'module.elf') }
if ((Get-FileHash -LiteralPath (Join-Path $work 'module.elf')).Hash.ToLowerInvariant() -ne $sourceHash) { throw 'Module changed during preparation' }
$inputs = @('CMakeLists.txt','deps.lock.json','scripts\prepare.ps1') | ForEach-Object {
    [pscustomobject]@{path=$_;sha256=(Get-FileHash -LiteralPath (Join-Path $root $_)).Hash.ToLowerInvariant()}
}
$toolHashes = @('psp_analyze.exe','psp_recomp.exe') | ForEach-Object {
    [pscustomobject]@{path=$_;sha256=(Get-FileHash -LiteralPath (Join-Path $tools $_)).Hash.ToLowerInvariant()}
}
Invoke-Checked (Join-Path $tools 'psp_analyze.exe') @((Join-Path $work 'module.elf'),(Join-Path $work 'analysis.json'),$loadAddress)
# MSVC skips /O2 for functions as large as 16 KiB units (C4883); 4 KiB units stay optimized.
Invoke-Checked (Join-Path $tools 'psp_recomp.exe') @((Join-Path $work 'module.elf'),'--auto',(Join-Path $work 'generated'),$loadAddress,'0x1000')
Invoke-Checked $CMake @('-S',$root,'-B',$build,'-G','Visual Studio 17 2022','-A','x64',"-DPSP_NATIVE_AOT_DIR=$(Join-Path $work 'generated')")
Invoke-Checked $CMake @('--build',$build,'--config','Release','--target','psp_prepared_module','--parallel','3')
Copy-Item -LiteralPath (Join-Path $build 'Release\psp_prepared_module.lib') -Destination (Join-Path $work 'module.lib')
foreach ($inputFile in $inputs) {
    if ((Get-FileHash -LiteralPath (Join-Path $root $inputFile.path)).Hash.ToLowerInvariant() -ne $inputFile.sha256) { throw 'Integration inputs changed while preparing; no receipt published' }
}
$outputs = Get-ChildItem -LiteralPath (Join-Path $work 'generated') -File | Sort-Object Name | ForEach-Object {
    [pscustomobject]@{path=$_.Name;sha256=(Get-FileHash -LiteralPath $_.FullName).Hash.ToLowerInvariant()}
}
$lock = Get-Content -LiteralPath (Join-Path $root 'deps.lock.json') -Raw | ConvertFrom-Json
$receipt = [ordered]@{
    schema_version=1;stage='compiled_module';runnable=$false
    source_module_sha256=$sourceHash;load_base=$loadAddress
    recompiler_revision=$lock.dependencies[0].revision;host='windows-x64'
    configuration='Release';integration_inputs=@($inputs);tools=@($toolHashes);generated_outputs=@($outputs)
    aot_optimization=$Optimization
    compiler_cache_sha256=(Get-FileHash -LiteralPath (Join-Path $build 'CMakeCache.txt')).Hash.ToLowerInvariant()
    artifact_sha256=(Get-FileHash -LiteralPath (Join-Path $work 'module.lib')).Hash.ToLowerInvariant()
    remaining='Native runtime integration continues; original-software video/audio/input, gameplay, firmware/XMB and timing are not qualified'
}
$receipt | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $work 'receipt.json') -Encoding utf8
Write-Output "Compiled offline module: $work"
Write-Output 'This is an offline AOT library; build psp-session for bounded native bring-up. It is not gameplay evidence.'
