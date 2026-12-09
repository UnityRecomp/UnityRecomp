param(
    [string]$Destination = (Join-Path ([Environment]::GetFolderPath('DesktopDirectory')) 'TempleRun-PC'),
    [string]$PortableHostJar = (Join-Path ([Environment]::GetFolderPath('DesktopDirectory')) 'Recomps/TempleRun-PC/java/unityrecomp-android-host.jar')
)

function Assert-JavaRuntime([string]$Folder) {
    $cfgPath = Join-Path $Folder 'unityrecomp_java.cfg'
    if (!(Test-Path -LiteralPath $cfgPath -PathType Leaf)) {
        throw "Required Android JNI configuration is missing: $cfgPath"
    }

    $settings = @{}
    foreach ($line in Get-Content -LiteralPath $cfgPath -Encoding UTF8) {
        if ($line -cmatch '^(jvm|classpath|properties)=(.*)$') {
            $settings[$Matches[1]] = $Matches[2]
        }
    }

    $folderPrefix = [IO.Path]::GetFullPath($Folder).TrimEnd('\', '/') + '\'
    foreach ($key in 'jvm', 'classpath', 'properties') {
        if ([string]::IsNullOrWhiteSpace($settings[$key])) {
            throw "Missing $key in $cfgPath"
        }
        foreach ($entry in ($settings[$key] -split ';')) {
            if ([IO.Path]::IsPathRooted($entry)) {
                throw "The $key entry must be relative to the package: $entry"
            }
            $path = [IO.Path]::GetFullPath((Join-Path $Folder $entry))
            if (!$path.StartsWith($folderPrefix, [StringComparison]::OrdinalIgnoreCase) -or
                !(Test-Path -LiteralPath $path -PathType Leaf)) {
                throw "Invalid or missing $key dependency: $path"
            }
        }
    }
}

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$source = Join-Path $root 'run/TempleRun'
$build = Join-Path $root 'build/TempleRun'
if (Test-Path -LiteralPath $Destination) { throw "Destination already exists: $Destination" }
Assert-JavaRuntime $source
$Destination = [IO.Path]::GetFullPath($Destination)
$staging = "$Destination.prepare-$(Get-Date -Format yyyyMMdd_HHmmss)"
New-Item -ItemType Directory -Path $staging | Out-Null

robocopy $source $staging /E /XJ /R:1 /W:1 /NFL /NDL /NJH /NP /XD test_runs /XF '*.bak*' '*.pausado' 'test_*.png' 'shot.png' 'Player.log' 'unityrecomp_recomp.log' 'unityrecomp_stderr.log'
if ($LASTEXITCODE -ge 8) { throw "Robocopy failed: $LASTEXITCODE" }
Copy-Item -LiteralPath "$build/GameAssembly.dll","$build/GameAssembly.pdb","$build/TempleRun-PC.exe" -Destination $staging -Force
Copy-Item -LiteralPath "$root/jogos/TempleRun/PCSettings.json" -Destination $staging
New-Item -ItemType Directory -Path "$staging/logs","$staging/userdata/game" -Force | Out-Null

$legacy = Join-Path (Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) '../LocalLow') 'Imangi Studios/TempleRun'
if (Test-Path -LiteralPath $legacy) {
    robocopy $legacy "$staging/userdata/game" /E /XJ /R:1 /W:1 /NFL /NDL /NJH /NP
    if ($LASTEXITCODE -ge 8) { throw "Save copy failed: $LASTEXITCODE" }
}

$appPath = Join-Path $staging 'java/app.json'
$app = Get-Content -LiteralPath $appPath -Raw -Encoding UTF8 | ConvertFrom-Json
Copy-Item -LiteralPath $app.apk -Destination "$staging/java/app.apk"
$app.apk = 'java/app.apk'
[IO.File]::WriteAllText($appPath, ($app | ConvertTo-Json -Depth 20), [Text.UTF8Encoding]::new($false))

if (Test-Path -LiteralPath $PortableHostJar -PathType Leaf) {
    Copy-Item -LiteralPath $PortableHostJar -Destination "$staging/java/unityrecomp-android-host.jar" -Force
}
else {
    $previousPackage = $env:DUR_TEMPLE_PC_PACKAGE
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
host = java / 'unityrecomp-android-host.jar'
host.unlink(missing_ok=True)
build_host_jar(ensure_jdk(), str(next((java / 'android').glob('android-all*.jar'))), str(host))
'@ | python -I -
        if ($LASTEXITCODE -ne 0) { throw "Java host build failed: $LASTEXITCODE" }
    }
    finally {
        Pop-Location
        $env:DUR_TEMPLE_PC_PACKAGE = $previousPackage
    }
}

Assert-JavaRuntime $staging
Move-Item -LiteralPath $staging -Destination $Destination
Write-Output $Destination
