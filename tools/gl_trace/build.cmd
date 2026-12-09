@echo off
rem builds build\tools\gl_trace\opengl32.dll (diagnostic proxy, see gl_trace.cpp)
call "%~dp0..\vsenv.cmd" >nul || exit /b 1
set "OUT=%~dp0..\..\build\tools\gl_trace"
if not exist "%OUT%" mkdir "%OUT%"
cd /d "%OUT%" || exit /b 1
cl /nologo /O2 /EHsc /LD "%~dp0gl_trace.cpp" /Feopengl32.dll || exit /b 1
