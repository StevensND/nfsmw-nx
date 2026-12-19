# Tools

The scripts that build the port. [docs/building.md](../docs/building.md) says when to run each of the main ones; every
script also explains itself in its first lines. Most come from
[renut_nx_ultimate_base](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base).

## Main steps

| File | What it does |
|---|---|
| `fetch_thirdparty.py` | Fetches the SDK's third-party sources. The repository only keeps the files this port changed or added. |
| `extract_iso.py` | Extracts an Xbox 360 ISO into a folder and prints the [XEX](../docs/glossary.md#xex) information. |
| `build_host.bat` | Builds the code generator (`rexglue`) for the PC. |
| `codegen.ps1` | Runs the code generator on `app/renut_manifest.toml`: the game's code as C++ in `app/generated`. |
| `post_codegen.py` | Goes over the generated code with the port's optimisation steps. Run it after every `codegen.ps1`. |
| `switch_check.py` | Checks the jump tables of the generated code against the executable. |
| `nfsmw_shader_containers.py`, `switch_shaders.ps1`, `renut_release_shaders.py` | The game's shaders: take them out of their containers, translate them, and write the release build's files. |
| `deko3d_build_tools.sh` | Builds uam and SPIRV-Cross for the PC, for the step above. |
| `pgo_merge.py` | Turns the profile recorded on the console into the files GCC reads ([PGO](../docs/glossary.md#pgo)). |

`post_codegen.py` runs most of the other Python files of this folder (`leaf_locals.py`, `store_cards.py`,
`ro_constants.py`...), each one a step. The ones named `deko3d_*.py` are passes over the shaders.

## Folders

| Folder | What it has |
|---|---|
| `switch/` | The CMake toolchain for devkitA64 and [libnx](../docs/glossary.md#libnx), and `pin_plan.py`, which gives the busiest functions a fixed place. |
| `editions/` | Support for the other editions ([docs/editions.md](../docs/editions.md)). |
| `french-dub/` | Makes the PAL (English) edition French (text, movies, in-game speech) from the player's own original Xbox French disc ([french-dub/README.md](french-dub/README.md)). |
