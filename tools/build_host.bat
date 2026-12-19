@echo off
rem Builds a target of the host SDK (tools\cfg_host.bat first): tools\build_host.bat rexglue
call "%~dp0pc_env.bat" || exit /b 1
cmake --build "%~dp0..\out\host" --target %1 -j %JOBS%
