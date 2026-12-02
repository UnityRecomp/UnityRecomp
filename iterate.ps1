# Development loop for a game: regenerates the runtime bindings, rebuilds
# GameAssembly.dll (cached objects), copies it into run\GAME, runs the
# official Unity player for a few seconds and prints the logs.
#   powershell -File iterate.ps1 -Game AmongUs [-Seconds 30] [-NoBuild]
param(
    [string]$Game = "AmongUs",
    [int]$Seconds = 30,
    [switch]$NoBuild,
    [string]$PlayerArgs = "-screen-fullscreen 0 -screen-width 1280 -screen-height 720"
)
$ErrorActionPreference = "Continue"
$root = $PSScriptRoot
$cfg = Get-Content "$root\jogos\$Game\pipeline.json" -Raw | ConvertFrom-Json
$unity = Get-Content "$root\jogos\$Game\unity.txt"
$L = "$root\unity\$unity\editor_data\il2cpp"
$build = "$root\build\$Game"
$run = "$root\run\$Game"

# Ends this copy's game processes only (another project may run a game with
# the same name) and waits until they are really gone.
function Stop-OwnGame {
    for ($i = 0; $i -lt 5; $i++) {
        $own = @(Get-Process $Game, UnityCrashHandler64 -ErrorAction SilentlyContinue |
            Where-Object { $_.Path -and $_.Path.StartsWith($run, [StringComparison]::OrdinalIgnoreCase) })
        if ($own.Count -eq 0) { return }
        foreach ($x in $own) {
            try { Stop-Process -Id $x.Id -Force -ErrorAction Stop } catch {}
            try { $x.WaitForExit(5000) | Out-Null } catch {}
        }
    }
    Write-Warning "processos desta cópia ainda vivos em $run"
}

Stop-OwnGame
if (-not $NoBuild) {
    if (Test-Path "$root\jogos\$Game\manual_names.json") {
        python -I "$root\tools\merge_names.py" "$root\jogos\$Game\manual_names.json" "$root\jogos\$Game\runtime_names.json"
    }
    # bindings + build through the pipeline (flags follow the game's Unity version)
    cmd /c "$root\dur.bat glue $Game 2>&1" | Select-String "compiles|did not|Error" | Select-Object -Last 2
    cmd /c "$root\dur.bat build $Game 2>&1" | Select-Object -Last 2
    Stop-OwnGame
    Copy-Item -Force "$build\GameAssembly.dll", "$build\GameAssembly.pdb" $run -ErrorAction Stop
    if ((Get-Item "$run\GameAssembly.dll").LastWriteTime -ne (Get-Item "$build\GameAssembly.dll").LastWriteTime) { throw "GameAssembly.dll was not updated in $run" }
}

$log = "$run\player.log"
Remove-Item $log, "$run\unityrecomp_recomp.log" -ErrorAction SilentlyContinue
$p = Start-Process -FilePath "$run\$Game.exe" -ArgumentList "-logFile `"$log`" $PlayerArgs" -WorkingDirectory $run -PassThru
$deadline = (Get-Date).AddSeconds($Seconds)
while (-not $p.HasExited -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 500 }
if (-not $p.HasExited) {
    "alive after $Seconds s"
    & powershell -ExecutionPolicy Bypass -File "$root\tools\capture.ps1" -ProcessId $p.Id -Out "$run\shot.png" 2>&1 | Select-Object -Last 1
    Stop-Process -Id $p.Id -Force
    $p.WaitForExit(10000) | Out-Null
    Stop-OwnGame
} else { "exited: " + $p.ExitCode }
"---- unityrecomp_recomp.log"
Get-Content "$run\unityrecomp_recomp.log" -ErrorAction SilentlyContinue | Where-Object { $_ -notmatch "^PLT imports bound" } | Select-Object -Last 25
"---- unityrecomp_stderr.log"
Get-Content "$run\unityrecomp_stderr.log" -ErrorAction SilentlyContinue | Select-Object -Last 15
"---- player.log"
Get-Content $log -ErrorAction SilentlyContinue | Where-Object { $_ -notmatch 'SymType|^\s*$|^\(Filename|Unable to find method|GL_[A-Z]' } | Select-Object -Last 30
