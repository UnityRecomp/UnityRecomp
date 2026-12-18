@echo off
rem Windows build of Tencent xLua with LuaJIT 2.1.0-beta3 (GC64):
rem   build-xlua.cmd XLUA_CHECKOUT OUT_DIRECTORY   -> OUT_DIRECTORY\Release\xlua.dll
rem Called by tools\native_deps.py (dur.bat deps GAME).
setlocal
call "%~dp0..\vsenv.cmd" || exit /b 1
set "XLUA_SRC=%~f1\build"
set "XLUA_OUT=%~f2"
if not exist "%XLUA_SRC%\luajit-2.1.0b3\src\lua.h" (echo Usage: build-xlua.cmd XLUA_CHECKOUT OUT_DIRECTORY & exit /b 1)
cd /d "%XLUA_SRC%\luajit-2.1.0b3\src" || exit /b 1
call msvcbuild_mt.bat gc64 static || exit /b 1
cmake.exe -S "%XLUA_SRC%" -B "%XLUA_OUT%" -G "Visual Studio 17 2022" -A x64 -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DUSING_LUAJIT=ON -DGC64=ON || exit /b 1
cmake.exe --build "%XLUA_OUT%" --config Release
