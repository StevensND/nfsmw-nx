@echo off
rem Configures the host build of this tree's SDK (the code generator, sdk\out\win-amd64\rexglue.exe) in out\host.
call "%~dp0pc_env.bat" || exit /b 1
cmake -S "%~dp0..\sdk" -B "%~dp0..\out\host" -G Ninja -DCMAKE_BUILD_TYPE=Release %REX_CMAKE_COMPILERS% -DREXGLUE_ENABLE_TRACY=OFF
