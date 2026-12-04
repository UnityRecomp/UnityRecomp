param([string]$Destination = (Join-Path ([Environment]::GetFolderPath('DesktopDirectory')) 'TempleRun-PC'))

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$source = Join-Path $root 'run/TempleRun'
$build = Join-Path $root 'build/TempleRun'
if (Test-Path -LiteralPath $Destination) { throw "Destination already exists: $Destination" }
$Destination = [IO.Path]::GetFullPath($Destination)
$staging = "$Destination.prepare-$(Get-Date -Format yyyyMMdd_HHmmss)"
New-Item -ItemType Directory -Path $staging | Out-Null

robocopy $source $staging /E /XJ /R:1 /W:1 /NFL /NDL /NJH /NP /XD test_runs userdata /XF '*.bak*' '*.pausado' 'test_*.png' 'shot.png' 'Player.log' 'unityrecomp.log' 'unityrecomp_stderr.log'
if ($LASTEXITCODE -ge 8) { throw "Robocopy failed: $LASTEXITCODE" }
Copy-Item -LiteralPath "$build/GameAssembly.dll","$build/TempleRun-PC.exe" -Destination $staging -Force
Copy-Item -LiteralPath "$root/../../profiles/temple-run/PCSettings.json" -Destination $staging
New-Item -ItemType Directory -Path "$staging/logs","$staging/userdata/game" -Force | Out-Null

$appPath = Join-Path $staging 'java/app.json'
$app = Get-Content -LiteralPath $appPath -Raw -Encoding UTF8 | ConvertFrom-Json
Copy-Item -LiteralPath $app.apk -Destination "$staging/java/app.apk"
$app.apk = 'java/app.apk'
[IO.File]::WriteAllText($appPath, ($app | ConvertTo-Json -Depth 20), [Text.UTF8Encoding]::new($false))

$env:DUR_TEMPLE_PC_PACKAGE = $staging
Push-Location $root
try {
    @'
from pathlib import Path
import os
import sys
sys.path.insert(0, str(Path('tools').resolve()))
from java_runtime import build_host_jar, ensure_jdk
java = Path(os.environ['DUR_TEMPLE_PC_PACKAGE']) / 'java'
build_host_jar(ensure_jdk(), str(next((java / 'android').glob('android-all*.jar'))), str(java / 'unityrecomp-android-host.jar'))
'@ | python -I -
    if ($LASTEXITCODE -ne 0) { throw "Java host build failed: $LASTEXITCODE" }
}
finally { Pop-Location }

Move-Item -LiteralPath $staging -Destination $Destination
Write-Output $Destination
