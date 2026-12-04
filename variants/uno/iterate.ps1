# Development loop for a game: regenerates the runtime bindings, rebuilds
# GameAssembly.dll (cached objects), copies it into run\GAME, runs the
# official Unity player for a few seconds and prints the logs.
#   powershell -File iterate.ps1 -Game AmongUs [-Seconds 30] [-NoBuild]
param(
    [string]$Game = "AmongUs",
    [int]$Seconds = 30,
    [switch]$NoBuild,
    [string]$PlayerArgs = "-screen-fullscreen 0 -screen-width 1280 -screen-height 720",
    [string]$RunDirectory,
    [int[]]$CaptureSeconds,
    [switch]$KeepOpen,
    [switch]$QuietLogs
)
$ErrorActionPreference = "Continue"
$root = $PSScriptRoot
$cfg = Get-Content "$root\jogos\$Game\pipeline.json" -Raw | ConvertFrom-Json
$unity = Get-Content "$root\jogos\$Game\unity.txt"
$L = "$root\unity\$unity\editor_data\il2cpp"
$build = "$root\build\$Game"
$run = if ($RunDirectory) { (Resolve-Path -LiteralPath $RunDirectory -ErrorAction Stop).Path } else { "$root\run\$Game" }

if (-not $NoBuild) {
    if (Test-Path "$root\jogos\$Game\manual_names.json") {
        python -I "$root\tools\merge_names.py" "$root\jogos\$Game\manual_names.json" "$root\jogos\$Game\runtime_names.json"
    }
    # bindings + build through the pipeline (flags follow the game's Unity version)
    cmd /c "$root\dur.bat glue $Game 2>&1" | Select-String "compiles|did not|Error" | Select-Object -Last 2
    cmd /c "$root\dur.bat build $Game 2>&1" | Select-Object -Last 2
    Get-Process $Game -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq "$run\$Game.exe" } | Stop-Process -Force
    Start-Sleep -Milliseconds 500
    Copy-Item -Force "$build\GameAssembly.dll", "$build\GameAssembly.pdb" $run -ErrorAction Stop
    if ((Get-Item "$run\GameAssembly.dll").LastWriteTime -ne (Get-Item "$build\GameAssembly.dll").LastWriteTime) { throw "GameAssembly.dll was not updated in $run" }
}

$attempt = Join-Path $run ("logs\" + (Get-Date -Format 'yyyyMMdd_HHmmss_fff'))
New-Item -ItemType Directory -Path $attempt -ErrorAction Stop | Out-Null
$log = Join-Path $attempt 'Player.log'
$startedAt = Get-Date
$p = Start-Process -FilePath "$run\$Game.exe" -ArgumentList "-logFile `"$log`" $PlayerArgs" -WorkingDirectory $run -PassThru -RedirectStandardOutput "$attempt\stdout.log" -RedirectStandardError "$attempt\stderr.log"
$null = $p.Handle
$p.Id | Set-Content "$attempt\pid.txt"
$attempt
$deadline = (Get-Date).AddSeconds($Seconds)
$nextCapture = (Get-Date).AddSeconds(1)
$checkpoints = @($CaptureSeconds | Where-Object { $_ -gt 0 -and $_ -lt $Seconds } | Sort-Object -Unique)
$checkpointIndex = 0
while (-not $p.HasExited -and (Get-Date) -lt $deadline) {
    if ($checkpointIndex -lt $checkpoints.Count -and (Get-Date) -ge $startedAt.AddSeconds($checkpoints[$checkpointIndex])) {
        $secondsElapsed = $checkpoints[$checkpointIndex++]
        & "$root\tools\capture.ps1" -ProcessId $p.Id -Out "$attempt\shot-${secondsElapsed}s.png"
    } elseif (!$CaptureSeconds -and (Get-Date) -ge $nextCapture) {
        $shot = "$attempt\shot-$($nextCapture.ToString('HHmmss_fff')).png"
        & powershell -NoProfile -ExecutionPolicy Bypass -File "$root\tools\capture.ps1" -ProcessId $p.Id -Out $shot
        $nextCapture = (Get-Date).AddSeconds($(if (Test-Path -LiteralPath $shot) { 20 } else { 0.4 }))
    }
    Start-Sleep -Milliseconds 500
}
if (-not $p.HasExited) {
    "alive after $Seconds s"
    & "$root\tools\capture.ps1" -ProcessId $p.Id -Out "$attempt\shot-${Seconds}s.png"
    if (!$KeepOpen) {
        [void]$p.CloseMainWindow()
        if (!$p.WaitForExit(5000)) { Stop-Process -Id $p.Id -Force }
    }
} else { "exited: " + $p.ExitCode }
foreach ($nativeLog in 'unityrecomp.log', 'unityrecomp_stderr.log') {
    $nativePath = Join-Path $run $nativeLog
    if ((Test-Path -LiteralPath $nativePath) -and (Get-Item -LiteralPath $nativePath).LastWriteTime -ge $startedAt) {
        Copy-Item -LiteralPath $nativePath -Destination $attempt
    }
}
if ($p.HasExited) { $p.ExitCode | Set-Content "$attempt\exit-code.txt" }
if ($QuietLogs) { return }
"---- unityrecomp.log"
Get-Content "$run\unityrecomp.log" -ErrorAction SilentlyContinue | Where-Object { $_ -notmatch "^PLT imports bound" } | Select-Object -Last 25
"---- unityrecomp_stderr.log"
Get-Content "$run\unityrecomp_stderr.log" -ErrorAction SilentlyContinue | Select-Object -Last 15
"---- player.log"
Get-Content $log -ErrorAction SilentlyContinue | Where-Object { $_ -notmatch 'SymType|^\s*$|^\(Filename|Unable to find method|GL_[A-Z]' } | Select-Object -Last 30
