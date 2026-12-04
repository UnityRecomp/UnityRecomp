@echo off
call "%~dp0tools\vsenv.cmd" || exit /b 1
set "XLUA_SRC=%~dp0ext\xlua-upstream\build"
pushd "%XLUA_SRC%\luajit-2.1.0b3\src"
call msvcbuild_mt.bat gc64 static
if errorlevel 1 exit /b 1
popd
cmake.exe -S "%XLUA_SRC%" -B "%~dp0build\xlua-win64" -G "Visual Studio 17 2022" -A x64 -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DUSING_LUAJIT=ON -DGC64=ON || exit /b 1
cmake.exe --build "%~dp0build\xlua-win64" --config Release
