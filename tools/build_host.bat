@echo off
rem Builds a target of the host SDK, configured first when it is not (cfg_host.bat): tools\build_host.bat [target]
rem (rexglue, the code generator, when none is named: it ends up in sdk\out\win-amd64\rexglue.exe, where tools\codegen.ps1
rem and the PC build look for it). Port 1158 (kanelynch-nx, spongebob-nx, Enslaved-NX, 2026-12-26): this repository's own
rem sdk\ and out\host; these two files named banjo-nx's folders on one PC. RENUT_HOST_BUILD: another build folder.
setlocal
call "%~dp0pc_env.bat" || exit /b 1
if "%RENUT_HOST_BUILD%"=="" set "RENUT_HOST_BUILD=%~dp0..\out\host"
if "%JOBS%"=="" set "JOBS=14"
set "TARGET=%~1"
if "%TARGET%"=="" set "TARGET=rexglue"
if not exist "%RENUT_HOST_BUILD%\CMakeCache.txt" call "%~dp0cfg_host.bat" || exit /b 1
cmake --build "%RENUT_HOST_BUILD%" --target %TARGET% -j %JOBS%
