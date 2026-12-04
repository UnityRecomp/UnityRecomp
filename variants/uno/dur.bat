@echo off
rem UnityRecomp pipeline: dur.bat all GAME   (see tools\dur.py)
setlocal
set "ROOT=%~dp0"
if exist "%ROOT%.venv\Scripts\python.exe" set "PATH=%ROOT%.venv\Scripts;%PATH%"
call "%ROOT%tools\vsenv.cmd" || exit /b 1
python -I "%ROOT%tools\dur.py" %*
