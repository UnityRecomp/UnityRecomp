@echo off
rem Windows build of Tencent MMKV with its JNI bridge (patches\mmkv-*-windows-jni.patch applied):
rem   build-mmkv.cmd MMKV_CHECKOUT JDK_DIRECTORY OUT_DIRECTORY   -> OUT_DIRECTORY\mmkv.dll
rem Called by tools\native_deps.py (dur.bat deps GAME).
setlocal
call "%~dp0..\vsenv.cmd" || exit /b 1
set "MMKV_ROOT=%~f1"
set "MMKV_JDK=%~f2"
set "MMKV_OUT=%~f3"
if not exist "%MMKV_ROOT%\Core\core.vcxproj" (echo Usage: build-mmkv.cmd MMKV_CHECKOUT JDK_DIRECTORY OUT_DIRECTORY & exit /b 1)
if not exist "%MMKV_JDK%\include\jni.h" (echo JDK without include\jni.h: "%MMKV_JDK%" & exit /b 1)
if not exist "%MMKV_OUT%\core" mkdir "%MMKV_OUT%\core"
cd /d "%MMKV_OUT%" || exit /b 1
"%VSINSTALLDIR%MSBuild\Current\Bin\MSBuild.exe" "%MMKV_ROOT%\Core\core.vcxproj" /m:6 /nologo /v:minimal /p:Configuration=Release /p:Platform=x64 "/p:OutDir=%MMKV_OUT%\core\\" "/p:IntDir=%MMKV_OUT%\obj\\" || exit /b 1
cl /nologo /LD /EHsc /MT /std:c++20 /O2 /DUNICODE /D_UNICODE /DNDEBUG /I"%MMKV_ROOT%\Core" /I"%MMKV_JDK%\include" /I"%MMKV_JDK%\include\win32" "%MMKV_ROOT%\Android\MMKV\mmkv\src\main\cpp\native-bridge.cpp" "%MMKV_OUT%\core\mmkv.lib" /Fo"%MMKV_OUT%\obj\\" /Fe:"%MMKV_OUT%\mmkv.dll" /link /IMPLIB:"%MMKV_OUT%\mmkv-jni-import.lib"
