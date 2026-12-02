@echo off
rem Builds GameAssembly.dll for a game: build.bat GAME [extra args for build_gameassembly.py]
rem   GAME is a folder in jogos\ with game_config.cpp and unity.txt (Unity version).
setlocal
set "ROOT=%~dp0"
call "%ROOT%tools\vsenv.cmd" || exit /b 1
set "GAME=%~1"
if "%GAME%"=="" (echo usage: build.bat GAME & exit /b 1)
set /p UNITYVER=<"%ROOT%jogos\%GAME%\unity.txt"
shift
python -I "%ROOT%tools\build_gameassembly.py" --unity-il2cpp "%ROOT%unity\%UNITYVER%\editor_data\il2cpp" --game-config "%ROOT%jogos\%GAME%\game_config.cpp" --out "%ROOT%build\%GAME%" %1 %2 %3 %4 %5 %6 %7 %8 %9
