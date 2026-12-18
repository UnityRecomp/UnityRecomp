@echo off
rem Puts the MSVC x64 toolchain, the CMake/Ninja bundled with VS Build Tools,
rem Python and Git on PATH for the calling script. Nothing is installed here.
if defined UNITYRECOMP_VSENV_DONE exit /b 0
set "VSROOT="
rem pushd first: "%ProgramFiles(x86)%" contains parentheses, which end a
rem for /f command block early if they appear inside it.
pushd "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer" 2>nul || (
  echo [vsenv] ERROR: Visual Studio Installer not found.
  exit /b 1
)
for /f "usebackq delims=" %%i in (`.\vswhere.exe -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
popd
if not defined VSROOT (
  echo [vsenv] ERROR: Visual Studio 2022 / Build Tools with the C++ x64 tools not found.
  exit /b 1
)
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul || (echo [vsenv] ERROR: vcvars64 failed & exit /b 1)
set "PATH=%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%"
if exist "%LOCALAPPDATA%\Programs\Python\Python312\python.exe" set "PATH=%LOCALAPPDATA%\Programs\Python\Python312;%LOCALAPPDATA%\Programs\Python\Python312\Scripts;%PATH%"
if exist "%ProgramFiles%\Git\cmd\git.exe" set "PATH=%ProgramFiles%\Git\cmd;%PATH%"
rem vcvars64 points VCPKG_ROOT at the copy bundled with Visual Studio, which
rem only works in manifest mode and has no SDL2/zlib installed. The project's
rem own vcpkg (setup.bat) wins: ANDROIDRECOMP_VCPKG if given, else %USERPROFILE%\vcpkg.
if not defined ANDROIDRECOMP_VCPKG set "ANDROIDRECOMP_VCPKG=%USERPROFILE%\vcpkg"
if exist "%ANDROIDRECOMP_VCPKG%\vcpkg.exe" set "VCPKG_ROOT=%ANDROIDRECOMP_VCPKG%"
if defined UNITYRECOMP_MSYS2_BIN set "PATH=%UNITYRECOMP_MSYS2_BIN%;%PATH%"
rem setup.bat's environment (requirements.txt) wins over a Python of the system
if exist "%~dp0..\.venv\Scripts\python.exe" set "PATH=%~dp0..\.venv\Scripts;%PATH%"
set "UNITYRECOMP_VSENV_DONE=1"
exit /b 0
