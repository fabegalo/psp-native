# Runs Microsoft's own Build Tools 2022 installer after the launcher or the user asked for it. The installer shows
# its license, asks for administrator permission and downloads the components; nothing is accepted here.
param([Parameter(Mandatory)][string]$Folder, [switch]$DownloadOnly)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$env:PSModulePath = Join-Path $PSHOME 'Modules'  # not those of a parent PowerShell 7
$installer = Join-Path $Folder 'vs_buildtools.exe'
& "$env:SystemRoot\System32\curl.exe" --fail --silent --show-error --location --retry 3 --output $installer 'https://aka.ms/vs/17/release/vs_buildtools.exe'
if ($LASTEXITCODE -ne 0) { throw 'The Microsoft installer could not be downloaded.' }
$signature = Get-AuthenticodeSignature -LiteralPath $installer
if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch '(^|,\s*)O=Microsoft Corporation(,|$)') {
    throw 'The downloaded installer has no valid Microsoft signature. It was not run.'
}
Write-Output "Verified the Microsoft signature of vs_buildtools.exe"
if ($DownloadOnly) { exit 0 }
$components = @('--add', 'Microsoft.VisualStudio.Workload.VCTools', '--includeRecommended')
if ([Runtime.InteropServices.RuntimeInformation]::OSArchitecture -eq 'Arm64') { $components += @('--add', 'Microsoft.VisualStudio.Component.VC.Tools.ARM64') }
$process = Start-Process -FilePath $installer -ArgumentList (@('--wait') + $components) -PassThru -Wait
if ($process.ExitCode -notin @(0, 3010)) { throw "The Microsoft installer ended with code $($process.ExitCode)." }
