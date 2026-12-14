$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path $PSScriptRoot -Parent
$lock = Get-Content -LiteralPath (Join-Path $root 'deps.lock.json') -Raw | ConvertFrom-Json
$dependency = $lock.dependencies[0]
$sdk = Join-Path $root 'external\psprecomp'
function Source-Hash([string]$Path) {
    $text = [IO.File]::ReadAllText($Path).Replace("`r`n","`n")
    $hasher = [Security.Cryptography.SHA256]::Create()
    try { ([BitConverter]::ToString($hasher.ComputeHash([Text.Encoding]::UTF8.GetBytes($text)))).Replace('-','').ToLowerInvariant() }
    finally { $hasher.Dispose() }
}
if (-not (Test-Path -LiteralPath $sdk)) {
    & git clone --filter=blob:none --no-checkout $dependency.url $sdk
    if ($LASTEXITCODE) { throw 'Dependency clone failed' }
    & git -C $sdk sparse-checkout init --cone
    if ($LASTEXITCODE) { throw 'Sparse checkout initialization failed' }
    & git -C $sdk sparse-checkout set include src tools configs tests docs
    if ($LASTEXITCODE) { throw 'Sparse checkout configuration failed' }
    & git -C $sdk checkout --detach $dependency.revision
    if ($LASTEXITCODE) { throw 'Locked revision checkout failed' }
}
$revision = & git -C $sdk rev-parse HEAD
if ($LASTEXITCODE -or $revision -ne $dependency.revision) { throw 'Incorrect PSPRecomp revision; existing checkout was preserved' }
$current = @{}
foreach ($property in $dependency.source_sha256.PSObject.Properties) {
    $current[$property.Name] = Source-Hash (Join-Path $sdk $property.Name)
}
# Recognize a checkout at an earlier complete patch boundary. An early patch's
# after-hash may already have been superseded by another patch on that file.
$expected = $current.Clone()
foreach ($property in $dependency.source_sha256.PSObject.Properties) { $expected[$property.Name] = $property.Value }
$prefix = $dependency.patches.Count
while ($prefix -gt 0 -and ($expected.Keys | Where-Object { $expected[$_] -ne $current[$_] })) {
    --$prefix
    foreach ($file in $dependency.patches[$prefix].files) { $expected[$file.path] = $file.before_sha256 }
}
foreach ($patch in $dependency.patches) {
    $patchPath = Join-Path $root $patch.path
    if ((Get-FileHash -LiteralPath $patchPath).Hash.ToLowerInvariant() -ne $patch.sha256) { throw 'Unverified SDK patch' }
    if ($prefix -gt 0) { --$prefix; continue }
    $applied = $true
    foreach ($file in $patch.files) {
        $digest = Source-Hash (Join-Path $sdk $file.path)
        if ($digest -ne $file.after_sha256) {
            if ($digest -ne $file.before_sha256) { throw "Unexpected source before patch: $($file.path)" }
            $applied = $false
        }
    }
    if (-not $applied) {
        & git -C $sdk apply --check -- $patchPath
        if ($LASTEXITCODE) { throw 'SDK patch does not apply cleanly' }
        & git -C $sdk apply -- $patchPath
        if ($LASTEXITCODE) { throw 'SDK patch application failed' }
    }
}
foreach ($property in $dependency.source_sha256.PSObject.Properties) {
    $actual = Source-Hash (Join-Path $sdk $property.Name)
    if ($actual -ne $property.Value) { throw "Unverified dependency source: $($property.Name)" }
}
foreach ($name in @('games','homebrew','firmware')) {
    New-Item -ItemType Directory -Force -Path (Join-Path $root "content\$name") | Out-Null
}
foreach ($vendored in $lock.dependencies) {
    if ($vendored.PSObject.Properties.Name -notcontains 'source_root') { continue }
    foreach ($property in $vendored.source_sha256.PSObject.Properties) {
        if ((Source-Hash (Join-Path (Join-Path $root $vendored.source_root) $property.Name)) -ne $property.Value) { throw "Unverified vendored source: $($property.Name)" }
    }
}
Write-Output "Verified PSPRecomp $revision; no title profile selected."
