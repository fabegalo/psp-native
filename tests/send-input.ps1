$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
$file=Join-Path $root ('.local/automation/publisher-test-'+[guid]::NewGuid().ToString('N')+'.input')
$publish=Join-Path $root 'scripts/send-input.ps1'
try {
    & $publish -File $file -Sequence 1 -Buttons 16384 -AnalogX 255 -DurationMs 700
    $expected="1 16384 255 128 700`n"
    if([IO.File]::ReadAllText($file) -cne $expected){throw 'Command output mismatch'}
    foreach($invalid in @(@{Buttons=4;DurationMs=700},@{Buttons=8;DurationMs=0},@{Buttons=0;DurationMs=10001})){
        $rejected=$false
        try{& $publish -File $file -Sequence 2 @invalid}catch{$rejected=$true}
        if(!$rejected -or [IO.File]::ReadAllText($file) -cne $expected){throw 'Invalid command changed input'}
    }
    $rejected=$false
    try{& $publish -File (Join-Path $root 'README.md') -Sequence 2 -Buttons 8}catch{$rejected=$true}
    if(!$rejected){throw 'Command escaped private directory'}
    & $publish -File $file -Sequence 2 -Buttons 0 -DurationMs 0
    if([IO.File]::ReadAllText($file) -cne "2 0 128 128 0`n"){throw 'Neutral replacement failed'}
    # Transient sharing violations (the session's reader) and access denials (scanner handles) delay, not fail, publication.
    Add-Type -TypeDefinition 'public static class Transient{public static void Close(System.IDisposable item,int ms){System.Threading.Tasks.Task.Delay(ms).ContinueWith(_=>item.Dispose());}public static void Writable(string path,int ms){System.Threading.Tasks.Task.Delay(ms).ContinueWith(_=>System.IO.File.SetAttributes(path,System.IO.FileAttributes.Normal));}}'
    $reader=[IO.File]::Open($file,'Open','Read','ReadWrite');[Transient]::Close($reader,500)
    & $publish -File $file -Sequence 3 -Buttons 8 -DurationMs 700
    if([IO.File]::ReadAllText($file) -cne "3 8 128 128 700`n"){throw 'Replacement behind an open reader failed'}
    [IO.File]::SetAttributes($file,'ReadOnly');[Transient]::Writable($file,500)
    & $publish -File $file -Sequence 4 -Buttons 8 -DurationMs 700
    if([IO.File]::ReadAllText($file) -cne "4 8 128 128 700`n"){throw 'Replacement after a transient access denial failed'}
    'Input publisher validation and replacement passed'
} finally {
    if(Test-Path -LiteralPath $file){[IO.File]::SetAttributes($file,'Normal');Remove-Item -LiteralPath $file}
}
