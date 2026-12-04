@echo off
rem Builds GameAssembly.dll for a game: build.bat GAME [extra args for build_gameassembly.py]
rem   GAME is a folder in jogos\ with game_config.cpp and unity.txt (Unity version).
setlocal
set "ROOT=%~dp0"
if exist "%ROOT%.venv\Scripts\python.exe" set "PATH=%ROOT%.venv\Scripts;%PATH%"
call "%ROOT%tools\vsenv.cmd" || exit /b 1
set "GAME=%~1"
if "%GAME%"=="" (echo usage: build.bat GAME & exit /b 1)
set /p UNITYVER=<"%ROOT%jogos\%GAME%\unity.txt"
shift
rem every remaining argument (more than nine are passed through)
set "ARGS="
:collect
if "%~1"=="" goto run
set ARGS=%ARGS% %1
shift
goto collect
:run
python -I "%ROOT%tools\build_gameassembly.py" --unity-il2cpp "%ROOT%unity\%UNITYVER%\editor_data\il2cpp" --game-config "%ROOT%jogos\%GAME%\game_config.cpp" --out "%ROOT%build\%GAME%" %ARGS%
