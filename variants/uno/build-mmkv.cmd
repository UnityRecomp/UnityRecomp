@echo off
setlocal
call "%~dp0tools\vsenv.cmd" || exit /b 1
set "MMKV_ROOT=%~dp0ext\mmkv-upstream"
set "MMKV_OUT=%~dp0build\mmkv-win64\"
if not exist "%MMKV_OUT%Release" mkdir "%MMKV_OUT%Release"
set "MMKV_JDK=%~1"
if not exist "%MMKV_JDK%\include\jni.h" (echo Usage: build-mmkv.cmd JDK_DIRECTORY & exit /b 1)
cd /d "%MMKV_OUT%"
"%VSROOT%\MSBuild\Current\Bin\MSBuild.exe" "%MMKV_ROOT%\Core\core.vcxproj" /m:6 /nologo /v:minimal /p:Configuration=Release /p:Platform=x64 "/p:OutDir=%MMKV_OUT%Release\\" "/p:IntDir=%MMKV_OUT%obj\\" || exit /b 1
cl /nologo /LD /EHsc /MT /std:c++20 /O2 /DUNICODE /D_UNICODE /DNDEBUG /I"%MMKV_ROOT%\Core" /I"%MMKV_JDK%\include" /I"%MMKV_JDK%\include\win32" "%MMKV_ROOT%\Android\MMKV\mmkv\src\main\cpp\native-bridge.cpp" "%MMKV_OUT%Release\mmkv.lib" /Fe:"%MMKV_OUT%Release\mmkv.dll" /link /IMPLIB:"%MMKV_OUT%Release\mmkv-jni-import.lib"
