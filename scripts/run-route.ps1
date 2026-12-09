param(
    [Parameter(Mandatory=$true)][string]$Route,
    [Parameter(Mandatory=$true)][string]$Module,
    [Parameter(Mandatory=$true)][string]$Iso,
    [Parameter(Mandatory=$true)][string]$Log,
    [string]$Executable=(Join-Path (Split-Path $PSScriptRoot -Parent) 'build/Release/psp-session.exe'),
    [ValidateRange(1,3600)][int]$Seconds=1800
)
# Drives timed PSP controller commands from log markers. Route lines:
#   wait <regex> [timeout_ms] | sleep <ms> | press <buttons> <x> <y> <ms> | end
#   until <regex> <period_ms> <buttons> <x> <y> <ms> [<buttons> <x> <y> <ms>...]  (presses cycle until the marker)
# "$Log.load" records host CPU outside the session every 5 s; benchmarks need a quiet machine.
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
$automation=Join-Path $root '.local/automation'
$commandFile=Join-Path $automation ("route-{0:yyyyMMdd-HHmmss}.input" -f (Get-Date))
$env:PSP_NATIVE_INPUT_FILE=$commandFile
$env:PSP_NATIVE_SESSION_SECONDS=$Seconds
$process=Start-Process -FilePath $Executable -ArgumentList "`"$Module`"","`"$Iso`"" -RedirectStandardOutput $Log -RedirectStandardError "$Log.err" -PassThru -NoNewWindow
$position=0L;$sequence=0;$pending=[Collections.Generic.List[string]]::new()
Add-Type -Namespace Native -Name Cpu -MemberDefinition '[DllImport("kernel32.dll")] public static extern bool GetSystemTimes(out long idle,out long kernel,out long user);'
$loadAt=[DateTime]::UtcNow;$loadBase=$null
function Write-Load {
    $now=[DateTime]::UtcNow;if($now -lt $script:loadAt){return};$script:loadAt=$now.AddSeconds(5)
    $idle=0L;$kernel=0L;$user=0L;[void][Native.Cpu]::GetSystemTimes([ref]$idle,[ref]$kernel,[ref]$user)
    $sample=@{at=$now;busy=($kernel+$user-$idle)/1e7;session=$process.TotalProcessorTime.TotalSeconds}
    if($script:loadBase){
        $seconds=($now-$script:loadBase.at).TotalSeconds;$session=($sample.session-$script:loadBase.session)/$seconds
        # t is seconds since the session process started, comparable with the log's Perf t.
        Add-Content -LiteralPath "$Log.load" ([string]::Format([Globalization.CultureInfo]::InvariantCulture,"{0:HH:mm:ss} t={1:F1} session_cores={2:F2} external_cores={3:F2}",
            (Get-Date),($now-$process.StartTime.ToUniversalTime()).TotalSeconds,$session,(($sample.busy-$script:loadBase.busy)/$seconds-$session)))
    }
    $script:loadBase=$sample
}
function Read-Lines {
    $stream=[IO.File]::Open($Log,'Open','Read','ReadWrite')
    try{$stream.Position=$script:position;$reader=[IO.StreamReader]::new($stream);$text=$reader.ReadToEnd();$script:position=$stream.Position}finally{$stream.Dispose()}
    foreach($line in ($text -split "`n")){if($line){$script:pending.Add($line.TrimEnd("`r"))}}
}
# Markers consume lines through the match; -Keep (acceptance) removes only its own line so markers stay visible.
function Wait-Line([string]$pattern,[int]$timeoutMs=0,[switch]$Keep) {
    $deadline=if($timeoutMs){[DateTime]::UtcNow.AddMilliseconds($timeoutMs)}else{[DateTime]::MaxValue}
    while([DateTime]::UtcNow -lt $deadline){
        for($i=0;$i -lt $pending.Count;++$i){
            if($pending[$i] -match $pattern){if($Keep){$pending.RemoveAt($i)}else{$pending.RemoveRange(0,$i+1)};return $true}
        }
        if(!$Keep){$pending.Clear()}
        if($process.HasExited){throw "Session exited before '$pattern'"}
        Start-Sleep -Milliseconds 100;Read-Lines;Write-Load
    }
    return $false
}
function Send-Press([string[]]$fields) {
    $script:sequence++
    & (Join-Path $PSScriptRoot 'send-input.ps1') -File $commandFile -Sequence $sequence -Buttons $fields[0] -AnalogX $fields[1] -AnalogY $fields[2] -DurationMs $fields[3] | Out-Null
    if(!(Wait-Line "Host automation accepted: id=$sequence " 30000 -Keep)){throw "Command $sequence was not accepted"}
}
try {
    :route foreach($step in Get-Content -LiteralPath $Route){
        $fields=($step -replace '#.*$','').Trim() -split '\s+'
        if(!$fields[0]){continue}
        Write-Output ("{0:HH:mm:ss} {1}" -f (Get-Date),$step.Trim())
        switch($fields[0]){
            'wait'{if(!(Wait-Line $fields[1] ([int]$fields[2]))){throw "Timed out waiting for '$($fields[1])'"}}
            'sleep'{$until=[DateTime]::UtcNow.AddMilliseconds([int]$fields[1]);while([DateTime]::UtcNow -lt $until){Start-Sleep -Milliseconds 100;Write-Load}}
            'press'{Send-Press $fields[1..4]}
            'until'{
                $presses=($fields.Count-3)/4;if($presses -lt 1 -or ($fields.Count-3)%4){throw "until needs four-field presses: $step"}
                $next=0;do{Send-Press $fields[(3+4*$next)..(6+4*$next)];$next=($next+1)%$presses}until(Wait-Line $fields[1] ([int]$fields[2]))
            }
            'end'{break route}
            default{throw "Unknown route step: $step"}
        }
    }
} finally {
    if(!$process.HasExited){Stop-Process -Id $process.Id}
    Remove-Item -LiteralPath $commandFile -ErrorAction SilentlyContinue
}
