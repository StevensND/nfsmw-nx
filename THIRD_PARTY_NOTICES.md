# Third-party notices

NFSMW-NX (Need for Speed: Most Wanted for the Nintendo Switch) is built on the work of other projects: since 2026-12-01
it is rebased on renut_nx_ultimate_base, with NFSMW-NX's own layer and renderer grafted onto it. Their licenses apply to
their code and to the parts of this repository derived from them. The ultimate base's own code is copyright (c) 2026
ChanseyIsTheBest; code written for NFSMW-NX is copyright (c) 2026 StevensND. Each part is under the license of the folder
it is in (see below).

## Projects this port is derived from

| Project | Used for | License |
|---|---|---|
| [renut_nx_ultimate_base](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base) by ChanseyIsTheBest | The tree this port is rebased on (at its port 553): the SDK, the tools, the base renderer, the build, the docs; the ports whose fixes it carries are credited in [its docs/ultimate-fixes.md](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base/blob/main/docs/ultimate-fixes.md), a row each | GPL-3.0; the SDK parts BSD-3-Clause |
| [renut-nx](https://github.com/ChanseyIsTheBest/renut-nx) (banjo-nx: Banjo-Kazooie: Nuts & Bolts) by ChanseyIsTheBest | The tree this port started from: the SDK fork, the app, the tools, the renderer's adaptation, plume's deko3d back end, the shader passes | GPL-3.0 |
| [sa2-nx](https://github.com/ChanseyIsTheBest/sa2-nx), [futari-nx](https://github.com/ChanseyIsTheBest/futari-nx), Peggle 2's and Sonic & All-Stars Racing Transformed's ports by ChanseyIsTheBest | CPU rounds, built-in settings, release shader files, fixes | GPL-3.0 |
| [masseffect-nx](https://github.com/nebadasSwifty/masseffect-nx) by NebadasSwifty | The structure of `app/`, `app/src/me` | GPL-3.0 |
| [nfsmw-nx](https://github.com/StevensND/nfsmw-nx) by StevensND | The Horizon (Switch) layer of the SDK, the profiling and PGO method, scripts and the toolchain file | GPL-3.0; the SDK parts BSD-3-Clause |
| NFSMW-Renut by [StevensND](https://github.com/StevensND) | Its hand-off of 2026-12-13, written for this base: the shared fourth core, Status Monitor's thread, the learned chunks, changed constants in every delta, the interval memo, the notes on XDK 2.0.2135 (ports 758-762) | GPL-3.0 |
| [NFSMW Recompiled](https://github.com/madelrandel-blip/NFSMW-Recompiled) by madelrandel-blip | The recompilation project the ports above started from | GPL-3.0 |
| [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) by Tom Clay, with portions from [Xenia](https://xenia.jp) (Ben Vanik and the Xenia contributors) | `sdk/` | BSD-3-Clause (`sdk/LICENSE`) |
| [XenosRecomp](https://github.com/hedge-dev/XenosRecomp) by hedge-dev and contributors, with the changes of the ports above and this one | `shaders/`, `app/thirdparty/reblue-XenosRecomp` | MIT |
| [culdcept-nx](https://github.com/ChanseyIsTheBest/culdcept-nx) and [culdcept-nx-installer](https://github.com/ChanseyIsTheBest/culdcept-nx-installer) by ChanseyIsTheBest | The audio and movie re-encodes' method: NAME.xmo (`sdk/include/rex/filesystem/xmo.h`, `sdk/src/filesystem/xmo.cpp`), the XMA emulation's Opus frames (`sdk/src/audio/xma_context.cpp` DecodeXmoFrame, `sdk/src/audio/xmo_opus.*`), `tools/switch/nxvideo` (base port 259) | GPL-3.0 |
| rr6-nx and rr6-nx-installer (Ridge Racer 6's Switch port), sasrt-nx (Sonic & All-Stars Racing Transformed's) | The LZ4 / ZXC block files (`sdk/src/filesystem/lz4_blocks.cpp`), the H.265 movies' container and reader (`sdk/include/rex/filesystem/sfd_hevc.h`, `sdk/src/filesystem/sfd_hevc.cpp`), NAME.opcm (`sdk/include/rex/filesystem/opus_pcm.h`, `sdk/src/filesystem/opus_pcm.cpp`), sasrt-nx's NAME.xmop (in `xmo.*`), the lookup of re-encoded files (`sdk/src/filesystem/devices/host_path_*`) (base port 259) | GPL-3.0 |
| Ridge Racer 6 Recomp by Sirhalo23 | XMASetLoopData's loop data read as the caller passes it, the loop fields written one atomic word at a time (its `src/xma_loop_fix.cpp`, through rr6-nx: `rex::audio::SetContextLoopFields` in `sdk/include/rex/audio/xma/context.h`, base port 463) | BSD-3-Clause (`docs/licenses/RidgeRacer6-Recompilation-BSD-3-Clause.txt`) |
| [blacklight_reswitch](https://github.com/lemasterxar5/blacklight_reswitch) by lemasterxar5, after [celosia-nx](https://github.com/lemasterxar5/colosia-nx); lsfg-deko3d by PalindromicBreadLoaf (its runtime subset, from NaGaa95's Cemu-nx 1.3.3) | LSFG frame generation (pgr4-nx, 2026-12-11): `app/thirdparty/lsfg-deko3d`, `app/src/renut_engine/gpu/backend/lsfg_present.cpp` and its present-path hooks. The shaders are Lossless Scaling's (Lossless.dll, THS): not in this repository and never distributed; each player prepares the cache from their own copy | GPL-3.0-or-later (lsfg-deko3d), GPL-3.0 |
| [edge_of_time_nx](https://github.com/boraeskicioglu/edge_of_time_nx) by boraeskicioglu (Spider-Man: Edge of Time's Switch port) | Four fixes written anew after its patches: deko3d's vertex buffer bind, the XMA context's word updates (after its `xma_fields.h`, BSD-3-Clause), the images of the renderer's own passes in the barrier tracking, emptied slots (ports 774-777) | GPL-3.0-or-later |
| [N_PLUS-NX](https://github.com/JediSolar1/N_PLUS-NX) by JediSolar1 | The hook signature table of XDK 2.0.6274 (`tools/xdk_2.0.6274_renut_sigs.json`) with its notes (docs/xdk-notes.md), and a tool fix (ports 747 and 748) | GPL-3.0 |
| [Project G.E.C.K.](https://github.com/robzilla10001/Project_G.E.C.K.) by robzilla10001 | Fixes to this base's own files, from its overlay (ports 739, 740, 743, 747 and 748); early depth for listed shaders and the drawn multisampled resolve with its two shaders (ports 751 and 752); one idea written anew (port 746). Used with its author's permission | Its own files AGPL-3.0, used here by permission; the rest GPL-3.0 and, in the SDK, BSD-3-Clause |
| [blacklight_reswitch](https://github.com/lemasterxar5/blacklight_reswitch) by lemasterxar5 | Its hand-written natives in `natives/blacklight`. `natives/` also lists the natives of [F3NX](https://github.com/YottaImoto/F3NX) by YottaImoto and [nier-nx](https://github.com/LoLrD/nier-nx) by LoLrD, whose code is this base's own (port 754) | GPL-3.0 |
| [SpeedBreaker](https://github.com/SpeedBreakerProject/speedbreaker) (Need for Speed: Most Wanted's recompilation for the PC) | Which of the front end's backgrounds stop short of the screen's edges, their measures and what becomes of each (`app/src/nfsmw_motor/bordes_menu.h`, after its `runtime/gpu/edge_bars.h`) | GPL-3.0-or-later |

Ports 471-477 (2026-12-01) are this repository's own code after ideas from these ports (GPL-3.0; no code taken): VasilkovND's ds2-nx, ramonDias07's Budokai3-nx, VibePorter's Dunwall, malinkin-s's naruto-rise-of-a-ninja-nx, ipungsx's condemnedCOx360-Port-Switch and Thorhax's usf4-nx; [ultimate-fixes.md](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base/blob/main/docs/ultimate-fixes.md) credits each.

Ports 481-483 (2026-12-02) take their changes from BanhMi93P's sleeping-dogs-nx v1.0.4 / v1.0.5 (GPL-3.0), as earlier rows did from its v1.0.3 (ports 399-402, 414, 417-419); [ultimate-fixes.md](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base/blob/main/docs/ultimate-fixes.md) credits each.

Ports 484-504 (2026-12-02) take their changes from pgr3-nx (Project Gotham Racing 3's Switch port, GPL-3.0), 489's title playlist player from hexic2-nx (Hexic 2's); [ultimate-fixes.md](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base/blob/main/docs/ultimate-fixes.md) credits each.

Ports 505-508 (2026-12-02) take their changes from BanhMi93P's dmc_devil-nx v1.0.1 (GPL-3.0; 507 is Gears-NX's, through it), as ports 338-357 did from its v1.0.0; [ultimate-fixes.md](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base/blob/main/docs/ultimate-fixes.md) credits each.

Ports 509-510 (2026-12-02) take their changes from ssasr-nx (Sonic & SEGA All-Stars Racing's Switch port, GPL-3.0), and the installer's matching commit from ssasr-nx-installer; [ultimate-fixes.md](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base/blob/main/docs/ultimate-fixes.md) credits each.

The Horizon (Switch) layer added to `sdk/` is under the SDK's BSD-3-Clause license, and the changes in `shaders/` and
`app/thirdparty/reblue-XenosRecomp` under XenosRecomp's MIT license, so they can be reused by other ports. The rest of
this repository (`app/`, `tools/`, `docs/`) is GPL-3.0 (`LICENSE`).

## The deko3d renderer (app/src/renut_engine, app/thirdparty)

- **reNut** (github.com/masterspike52/reNut, by reNut and masterspike52): the Direct3D-level renderer in
  `app/src/renut_engine/gpu`, through banjo-nx's adaptation. reNut has no licence file; its author permits these
  ports to reuse it.
- **plume** (`app/thirdparty/plume`): MIT; its deko3d back end (`plume_deko3d*`) is banjo-nx's, under the same licence.
- **uam** (`app/thirdparty/uam`): zlib (uam), MIT (the Mesa files it imports), MPL-2.0 (SwitchWakerHD's patches).
- **reblue-XenosRecomp** (`app/thirdparty/reblue-XenosRecomp`): MIT, with its own third-party folder (zstd, xxHash,
  smol-v, DXC) under their licences.
- **Dear ImGui** (`app/thirdparty/imgui`, the PC build's overlay): MIT.
- **The game menu's fonts** (Dear ImGui's `misc/fonts`, embedded in the build by `app/CMakeLists.txt`): ProggyTiny by
  Tristan Grimmer (free, its licence: MIT-style); Roboto by Christian Robertson (Apache License 2.0); Karla by Jonathan
  Pinhorn (SIL Open Font License 1.1); Cousine by Steve Matteson (SIL Open Font License 1.1, as the font file's own
  name table and Dear ImGui's docs/FONTS.md say). The default ("System") is the console's own shared font, read at run
  time, not shipped.
- **deko3d** (devkitPro): zlib, linked from devkitPro's portlibs.
- **MAKO Scaler** (github.com/eugeniosegala/MAKO, Copyright (C) 2025-2026 Eugenio Segala and contributors):
  GPL-3.0-or-later. Its spatial reconstruction shader (`engine/mako-render/src/shaders/spatial_scaling.comp`) as
  `app/src/renut_engine/gpu/shaders/host/ui_upscale_mako_ps.hlsl` (banjo_renut_upscale_filter 6), the same arithmetic
  as a pixel pass.

## NFSMW-NX's own part of the renderer (app/src/nfsmw, app/src/nfsmw_motor, app/nfsmw_render)

- The Direct3D layer for the game's 2005 XDK and its changes over the base's renderer: GPL-3.0.
- **SPIRV-Cross** (`app/nfsmw_render/thirdparty/SPIRV-Cross`): Apache-2.0.
- **SMAA** (`app/thirdparty/smaa`) by Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro and Diego
  Gutierrez: MIT (`LICENSE.txt`).

## Libraries

Libraries used by the SDK, the NRO and the code generator, in `sdk/thirdparty`, each with its own license file:

| Library | License |
|---|---|
| [FFmpeg](https://ffmpeg.org) (libavcodec, libavutil: the XMA, WMA and WMV decoders) | LGPL-2.1-or-later |
| [libmspack](https://www.cabextract.org.uk/libmspack/) by Stuart Caie (LZX decompression) | LGPL-2.1 |
| [glslang](https://github.com/KhronosGroup/glslang) | BSD-3-Clause and others |
| [SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools) | Apache-2.0 |
| [SPIRV-Headers](https://github.com/KhronosGroup/SPIRV-Headers), [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | MIT, Apache-2.0 |
| [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator) | MIT |
| [fmt](https://github.com/fmtlib/fmt), [spdlog](https://github.com/gabime/spdlog) | MIT |
| [xxHash](https://github.com/Cyan4973/xxHash) | BSD-2-Clause |
| [SIMDe](https://github.com/simd-everywhere/simde) | MIT |
| [toml++](https://github.com/marzer/tomlplusplus) | MIT |
| [o1heap](https://github.com/pavel-kirienko/o1heap) | MIT |
| [utfcpp](https://github.com/nemtrif/utfcpp) | BSL-1.0 |
| [CLI11](https://github.com/CLIUtils/CLI11) | BSD-3-Clause |
| [libnx](https://github.com/switchbrew/libnx) and the devkitA64 runtime (newlib, libstdc++) | ISC; newlib and GCC runtime licenses |
| AES-128 by LuoPeng (`sdk/thirdparty/aes_128`) | MIT |
| zlib and Zstandard, from devkitPro's Switch portlibs | zlib License; BSD-3-Clause |
| [LZ4](https://github.com/lz4/lz4) 1.10.0 by Yann Collet (`sdk/thirdparty/lz4/lz4.c`, stored here: the decoder of the game files packed as LZ4 blocks) | BSD-2-Clause |
| [ZXC](https://github.com/hellobertrand/zxc) 0.15.0 by Bertrand Lebonnois (`sdk/thirdparty/zxc`, stored here: the decoder of the game files packed as ZXC blocks), with [rapidhash](https://github.com/Nicoshev/rapidhash) by Nicolas De Carli | BSD-3-Clause; MIT |
| [libopus](https://opus-codec.org) 1.3 (devkitPro's `switch-libopus`, linked into the Switch build: the decoder of the sounds an installer re-encodes to Opus; a PC build loads the system's at run time) | BSD-3-Clause |
| [FFmpeg](https://ffmpeg.org) 7.1 as devkitPro's `switch-ffmpeg` builds it, with averne's nvtegra backend (`tools/switch/nxvideo`, built as the static library `renut_nxvideo` whose only global symbols are `nxv_*`, in the NRO only of a port whose movie player calls it: the H.265 movies' decoder on the Switch's NVDEC, and its software decoder) | GPL (built with `--enable-gpl`); LGPL-2.1-or-later sources |

Only for builds on a computer or for the tests, never in the Switch NRO: SDL3 (zlib), the Vulkan loader (Apache-2.0),
Catch2 (BSL-1.0).

### FFmpeg and libmspack (LGPL)

Everything needed to rebuild and relink the NRO with a modified version of either library is in this repository and in
[docs/building.md](docs/building.md).

## The installer page

The installer page is its own repository, [nfsmw-nx-installer](https://github.com/StevensND/nfsmw-nx-installer).
Its WebAssembly shader translator is built from `app/thirdparty/reblue-XenosRecomp` and `tools/renut_hlsl_frontend.cpp` of
this repository (with [Emscripten](https://emscripten.org): MIT and the University of Illinois/NCSA license); its other
components are listed in its `NOTICES.md`.

## Trademarks

Need for Speed and Need for Speed: Most Wanted are trademarks of Electronic Arts Inc.; the icon
of the released NRO is the game's artwork, © Electronic Arts, and is not in this repository. Nintendo Switch is a trademark of
Nintendo. Xbox 360 is a trademark of Microsoft. This project is not affiliated with or endorsed by any of them.
