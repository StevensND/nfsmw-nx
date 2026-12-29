@echo off
rem Configures the host SDK build (the code generator and the PC libraries) of this repository's sdk\ in out\host, or in
rem RENUT_HOST_BUILD (port 1158, 2026-12-26: tools\build_host.bat).
setlocal
call "%~dp0pc_env.bat" || exit /b 1
if "%RENUT_HOST_BUILD%"=="" set "RENUT_HOST_BUILD=%~dp0..\out\host"
cmake -S "%~dp0..\sdk" -B "%RENUT_HOST_BUILD%" -G Ninja -DCMAKE_BUILD_TYPE=Release %REX_CMAKE_COMPILERS% -DREXGLUE_ENABLE_TRACY=OFF
