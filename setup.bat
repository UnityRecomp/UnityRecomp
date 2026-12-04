@echo off
setlocal
set "UNITYRECOMP_ROOT=%~dp0"
set "UNITYRECOMP_TARGET=%UNITYRECOMP_ROOT%"
if /i "%~1"=="uno" set "UNITYRECOMP_TARGET=%UNITYRECOMP_ROOT%variants\uno\"
if not "%~1"=="" if /i not "%~1"=="uno" (
  echo Usage: setup.bat [uno]
  exit /b 1
)

set "UNITYRECOMP_PYTHON=%UNITYRECOMP_TARGET%.venv\Scripts\python.exe"
if not exist "%UNITYRECOMP_PYTHON%" (
  python -m venv "%UNITYRECOMP_TARGET%.venv" || exit /b 1
)
"%UNITYRECOMP_PYTHON%" -m pip install -r "%UNITYRECOMP_ROOT%requirements.txt" || exit /b 1
"%UNITYRECOMP_PYTHON%" -I "%UNITYRECOMP_TARGET%tools\jdk.py" --ensure || exit /b 1

set "UNITYRECOMP_DOWNLOADS=%UNITYRECOMP_TARGET%downloads"
if not exist "%UNITYRECOMP_DOWNLOADS%" mkdir "%UNITYRECOMP_DOWNLOADS%" || exit /b 1
set "MAVEN_CENTRAL=https://repo.maven.apache.org/maven2"
for %%A in (resources utils pluginapi) do (
  call :download "%MAVEN_CENTRAL%/org/robolectric/%%A/4.18.1/%%A-4.18.1.jar" "%%A-4.18.1.jar" || exit /b 1
)
call :download "%MAVEN_CENTRAL%/com/google/guava/guava/33.7.2-jre/guava-33.7.2-jre.jar" "guava-33.7.2-jre.jar" || exit /b 1
call :download "%MAVEN_CENTRAL%/org/ow2/asm/asm/9.11.1/asm-9.11.1.jar" "asm-9.11.1.jar" || exit /b 1
echo Python, JDK and Java support dependencies are ready. See docs\SETUP.md for the native toolchain and Unity.
exit /b 0

:download
set "UNITYRECOMP_DOWNLOAD_URL=%~1"
set "UNITYRECOMP_DOWNLOAD_FILE=%UNITYRECOMP_DOWNLOADS%\%~2"
if exist "%UNITYRECOMP_DOWNLOAD_FILE%" exit /b 0
echo Downloading %~2
powershell.exe -NoProfile -Command "$ErrorActionPreference = 'Stop'; $destination = $env:UNITYRECOMP_DOWNLOAD_FILE; $partial = $destination + '.part'; Invoke-WebRequest -UseBasicParsing -Uri $env:UNITYRECOMP_DOWNLOAD_URL -OutFile $partial; Move-Item -LiteralPath $partial -Destination $destination -Force"
exit /b %errorlevel%
