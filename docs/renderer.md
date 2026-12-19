# The renderer

Version 2.0.0 draws with **deko3d**, the Switch's native graphics API, instead of Vulkan on a Mesa driver inside the
NRO (version 1.0.0, described in [1.0/native-renderer.md](1.0/native-renderer.md)).

## Where it works

Version 1.0.0 let the game write its list of GPU commands (the [PM4 ring](glossary.md#pm4-ring)) and translated that
list. The new renderer works one level higher: it takes the place of the **Direct3D functions inside the game's
executable** (set a texture, set a constant, draw). The game's copy of Direct3D no longer builds the command list, and
the renderer receives each draw with its state already in order.

It comes from [renut_nx_ultimate_base](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base) by ChanseyIsTheBest,
which adapts [reNut](https://github.com/masterspike52/reNut)'s renderer and
[plume](https://github.com/renderbag/plume) to the Switch:

| Folder | What it has |
|---|---|
| `app/src/renut_engine/gpu/d3d` | The Direct3D functions: what the game calls |
| `app/src/renut_engine/gpu/render` | Draws, textures, render targets and copies |
| `app/src/renut_engine/gpu/backend` | The queue between the game's thread and the render thread |
| `app/thirdparty/plume` | The layer over deko3d (`plume_deko3d*`) |
| `app/thirdparty/uam` | The shader compiler that runs on the console |
| `app/src/nfsmw_motor` | What Need for Speed: Most Wanted needs on top of it |

That engine was written for games made with the 2008 Xbox 360 SDK. This game uses the 2005 one, with other structures:
`app/src/renut_engine/gpu/d3d/d3d_nfsmw.h` describes them, and `app/src/nfsmw_motor` has the functions that work in
another way in it (render targets read back, the exposure read on the CPU, occlusion queries for the sun's flare,
drawing in tiles).

## Shaders

The installer page translates the player's shaders from Xbox 360 microcode to GLSL: XenosRecomp to HLSL, DXC to SPIR-V,
SPIRV-Cross to GLSL, and the passes in `tools/deko3d_*.py`. The console compiles that GLSL with uam the first time each
shader is used and keeps the result on the SD card, so the first races can stutter and the next ones do not.

## Resolution and antialiasing

The game always renders at its own 1280x720, as on the Xbox 360. Docked, the renderer draws the scene at 1.5 times that
size (1920x1080). SMAA, FXAA or MSAA can be chosen for each mode in the menu (L + R + Right).
