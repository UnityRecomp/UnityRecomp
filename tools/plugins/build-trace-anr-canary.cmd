@echo off
rem Windows counterpart of libtrace-anr-canary.so (recomp\android_libs\trace_anr_canary.cpp):
rem   build-trace-anr-canary.cmd JDK_DIRECTORY OUT_DIRECTORY   -> OUT_DIRECTORY\trace-anr-canary.dll
rem Called by tools\native_deps.py (dur.bat deps GAME).
setlocal
call "%~dp0..\vsenv.cmd" || exit /b 1
set "LIBS_JDK=%~f1"
set "LIBS_OUT=%~f2"
if not exist "%LIBS_JDK%\include\jni.h" (echo Usage: build-trace-anr-canary.cmd JDK_DIRECTORY OUT_DIRECTORY & exit /b 1)
if not exist "%LIBS_OUT%\obj" mkdir "%LIBS_OUT%\obj"
cl /nologo /LD /EHsc /MT /std:c++20 /O2 /W4 /DUNICODE /D_UNICODE /DNDEBUG /I"%LIBS_JDK%\include" /I"%LIBS_JDK%\include\win32" "%~dp0..\..\recomp\android_libs\trace_anr_canary.cpp" /Fo"%LIBS_OUT%\obj\\" /Fe:"%LIBS_OUT%\trace-anr-canary.dll" /link user32.lib
