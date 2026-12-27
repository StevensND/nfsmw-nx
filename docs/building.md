# Building the port yourself

Players do not need this page: the [installer page](https://stevensnd.github.io/nfsmw-nx-installer/) makes the package
from their own copy of the game, with the released NRO. This page is for building the NRO (the Switch program) from
the source code in this repository. If a word is new to you, it is in the [glossary](glossary.md).

Version 1.0.0 was built in another way (one NRO per edition, the Vulkan renderer and its own driver). Its documents are
in [1.0/](1.0/), and its sources under the tag `v1.0.0`.

## What you need

- Windows 10/11 (64-bit), LLVM clang and the Visual Studio Build Tools, for the programs that run on the PC
  (`tools/pc_env.bat` has their paths).
- [devkitPro](https://devkitpro.org/wiki/Getting_Started) with devkitA64, libnx and deko3d. Set `DEVKITPRO` if it is not
  in `C:/devkitPro`.
- CMake 3.25 or newer, Ninja, Git, and Python 3.10 or newer with `numpy`, `xxhash` and `Pillow`.
- Your own copy of the game. The code is translated from the **PAL Spanish** edition, and the other editions' own
  functions are taken from their executables ([editions.md](editions.md)). Nothing from the game is in this repository,
  and nothing made from it may be added to it.
- About 16 GB of RAM: the last step ([LTO](glossary.md#lto)) is heavy.

## 1. The missing libraries

```sh
python tools/fetch_thirdparty.py
```

`sdk/thirdparty` only has the files this port changed or added. This gets the rest from the ReXGlue SDK release the port
is based on, and never overwrites a file that is already there.

## 2. The game

Extract the disc with `tools/extract_iso.py` and make `app/assets` the folder that holds `default.xex`. Git ignores it.

`app/trasplantes.toml` also needs `app/assets/trasplantes.bin`, the code that only the other editions have. Make it with
`tools/editions/trasplantes_todos.py` ([editions.md](editions.md)). For a build that only runs the western PAL
editions, take the `trasplantes.toml` line out of `app/renut_manifest.toml`.

## 3. Translate the game's code

```bat
tools\build_host.bat
powershell -ExecutionPolicy Bypass -File tools\codegen.ps1
python tools\post_codegen.py
```

The first line builds the code generator (`rexglue`), the second one translates `default.xex` to C++ in `app/generated`,
and the third one goes over that code with the port's optimisation passes. Always run the last two together and in this
order. `tools/switch_check.py` checks the translated jump tables; `app/overrides.toml` has the ones it found wrong.

## 4. The shaders

The game's [shaders](glossary.md#shader) are Xbox 360 microcode inside the disc files. The released NRO has none of
them: it reads `deko3d_glsl.bin`, which the installer page makes in the browser from the player's disc. To make it
yourself:

```bat
bash tools/deko3d_build_tools.sh
tools\build_glslang.bat
python tools\nfsmw_shader_containers.py <folder with the containers> out\renut_shader_dump
tools\build_pc.bat
powershell -ExecutionPolicy Bypass -File tools\switch_shaders.ps1
python tools\renut_release_shaders.py
```

XenosRecomp's own libraries are not stored here, and the NRO needs the first of them too: clone
[dxc-bin](https://github.com/renderbag/dxc-bin) into `app/thirdparty/reblue-XenosRecomp/thirdparty/dxc-bin` (and smol-v,
zstd, xxHash and fmt next to it, where a file is missing).

`shaders/nfsmw_buscar_contenedores.cpp` takes the containers out of the disc files. The PC build runs XenosRecomp over
them, `switch_shaders.ps1` turns the result into the GLSL the console compiles, and `renut_release_shaders.py` writes
the release build's files in `app/out/renut_switch_release`: the table the NRO is built with and
`sd/deko3d_glsl.bin`, to put next to the NRO.

## 5. The NRO

```sh
cmake -S app -B app/out/switch -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=$PWD/tools/switch/cmake/switch-devkitA64.cmake \
  -DREXSDK_DIR=$PWD/sdk -DNFSMW_MOTOR_BASE=ON \
  -DBANJO_SWITCH_LTO=ON -DBANJO_SWITCH_LTO_JOBS=2 -DBANJO_PGO=use -DBANJO_PGO_DIR_IN_PLACE=$PWD/pgo \
  -DBANJO_RENUT_RELEASE_SHADERS=ON
cmake --build app/out/switch -j 4
```

The result is `app/out/switch/renut.nro`. Copy it to the SD card as `nfsmw-nx.nro`, with `app/nfsmw.toml` as
`nfsmw.toml`:

```
sdmc:/switch/nfsmw-nx/
    nfsmw-nx.nro
    nfsmw.toml
    deko3d_glsl.bin
    game_root/          the files of the disc
```

Leave `-DBANJO_PGO=use` out to build without a profile: the NRO works the same, but slower.

### On Linux and WSL

The same steps, with these commands instead of the `.bat` and `.ps1` ones. It was done on Ubuntu 24.04 in WSL 2 with
clang-20 and devkitPro in `/opt/devkitpro` (`export DEVKITPRO=/opt/devkitpro`).

```sh
# 3. the code generator, and the game's code
cmake -S sdk -B out/host -G Ninja -DCMAKE_BUILD_TYPE=Release -DREXGLUE_ENABLE_TRACY=OFF \
  -DCMAKE_C_COMPILER=clang-20 -DCMAKE_CXX_COMPILER=clang++-20 \
  -DCMAKE_C_FLAGS=-march=x86-64-v3 -DCMAKE_CXX_FLAGS=-march=x86-64-v3
cmake --build out/host --target rexglue
export REXGLUE_DUMP_IMAGE=$PWD/out/renut_image.bin
(cd app && ../sdk/out/linux-amd64/rexglue codegen --ignore-stamp renut_manifest.toml)
python3 tools/post_codegen.py
# 4. the tools for the port's own shaders
CC=clang-20 CXX=clang++-20 bash tools/deko3d_build_tools.sh
```

For step 5, add `-DBANJO_GLSLANG_VALIDATOR=/usr/bin/glslangValidator` (package `glslang-tools`) and
`-DPYTHON_EXECUTABLE=/usr/bin/python3`.

Two shortcuts, for a build of your own when you do not have everything:

- **Not every edition's executable**: `tools/editions/trasplantes_parcial.py` makes `app/assets/trasplantes.bin` with
  the ones you have (always PAL Spanish, and for example `usa`). Do not use that NRO with the discs of the others.
- **No shader containers**: `tools/renut_empty_shader_table.py` in place of `switch_shaders.ps1` and
  `renut_release_shaders.py`. The NRO then takes the whole shader table from the installer page's `deko3d_glsl.bin`.

### The profile

[PGO](glossary.md#pgo) uses a record of which code runs most. `pgo/` has the one of the released NRO, recorded on the
console in an 8-lap race. GCC finds a function in the profile by its name and, for the ones private to a file, also by
the **path** of that file; and only if its code has not changed. So a build from another folder, or with the game's code
generated again in another way, loses part of it. To record your own:

1. Configure another folder with `-DBANJO_PGO=generate` and build it.
2. Play. The NRO writes `pgo/banjo_pgo_<N>.stream` next to itself every two minutes, at HOME and on exit.
3. `python tools/pgo_merge.py <folder with the streams> <empty folder>`
4. Build with `-DBANJO_PGO=use` and `-DBANJO_PGO_DIR_IN_PLACE=<that folder>`.

### Pinned code

The released NRO is linked twice. After the first link, `tools/switch/pin_plan.py` reads the ELF and writes in
`tools/switch/renut_switch.ld` where each of the busiest functions goes, so that they do not compete for the same lines
of the instruction cache; the second link uses it. The plan only fits the build it was made from: if the link stops with
"cannot move location counter backwards", copy libnx's `switch.ld` over it and make the plan again.
