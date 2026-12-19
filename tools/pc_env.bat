@echo off
rem Sets up the Windows host toolchain for building ReXGlue projects (nfsmw-nx's PC, 2026-12-01; the base's file named
rem the paths of the machine it was written on):
rem   - MSVC headers/libs + Windows SDK (VS 2022 Community, vcvars64)
rem   - CMake (C:\Program Files\CMake) and Ninja (WinGet's), never the MSYS2 cmake: it mangles Windows paths
rem   - LLVM clang (C:\Program Files\LLVM) driving the MSVC ABI (-target x86_64-pc-windows-msvc), linked with lld-link
rem   - Python 3.15 (the base's tools need 3.12 or later; the py launcher's own install, not on PATH by default)
rem Usage: call tools\pc_env.bat, then run cmake with %REX_CMAKE_COMPILERS%. JOBS defaults to 6 (a build that took
rem every core froze this PC before).
set "VSROOT=C:\Program Files\Microsoft Visual Studio\2022\Community"
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "PYDIR=%LOCALAPPDATA%\Programs\Python\Python315"
set "NINJADIR=%LOCALAPPDATA%\Microsoft\WinGet\Packages\Ninja-build.Ninja_Microsoft.Winget.Source_8wekyb3d8bbwe"
set "PATH=C:\Program Files\CMake\bin;%NINJADIR%;%PYDIR%;%PATH%"
set "LLVM_BIN=C:/Program Files/LLVM/bin"
if "%JOBS%"=="" set "JOBS=6"
set REX_CMAKE_COMPILERS="-DCMAKE_C_COMPILER=%LLVM_BIN%/clang.exe" "-DCMAKE_CXX_COMPILER=%LLVM_BIN%/clang++.exe" -DCMAKE_C_COMPILER_TARGET=x86_64-pc-windows-msvc -DCMAKE_CXX_COMPILER_TARGET=x86_64-pc-windows-msvc -DCMAKE_LINKER_TYPE=LLD "-DCMAKE_RC_COMPILER=%LLVM_BIN%/llvm-rc.exe" "-DCMAKE_AR=%LLVM_BIN%/llvm-ar.exe" "-DCMAKE_C_FLAGS=-march=x86-64-v2" "-DCMAKE_CXX_FLAGS=-march=x86-64-v2" "-DPYTHON_EXECUTABLE=%PYDIR%/python.exe" "-DPython3_EXECUTABLE=%PYDIR%/python.exe"
rem The code generator writes the loaded game image here (tools\post_codegen.py: ro_constants.py and the entry modes
rem of flush_mode_flow.py read it). Game data: never committed or distributed.
set "REXGLUE_DUMP_IMAGE=%~dp0..\out\renut_image.bin"
