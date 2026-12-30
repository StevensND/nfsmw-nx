# banjo-nx (2026-10-16): Renut's Direct3D-level renderer (github.com/masterspike52/reNut, imported into
# src/renut_engine/gpu by tools/renut_gpu_import.py) as a second renderer, chosen at boot with banjo_renderer = "renut"
# (src/renut_engine/gpu/banjo_renut_select.h). Its gpu.cmake is used as Renut ships it, with its dependencies where it
# looks for them: thirdparty/plume (plume at Renut's version), thirdparty/reblue-XenosRecomp (its translator, DXC, zstd,
# smol-v, xxHash), thirdparty/imgui, cmake/collect_captured_shaders.cmake.
#
# An OBJECT library, not a static one: its hooks replace the generated code's weak sub_X definitions, and a static
# archive's members are only pulled in for undefined symbols, so the hooks would silently not be linked.

# The shader containers its shader cache is built from: Renut's own dump of default.xex and the bundles
# (tools/dump_shaders.py of a Renut checkout; banjo-nx's harvest has wrapped containers Renut's XenosRecomp does not
# take). A normal variable, so it shadows gpu.cmake's cache entry.
set(RENUT_SHADER_DUMP_DIR "${CMAKE_SOURCE_DIR}/../out/renut_shader_dump")
# The Switch release build reads no dump (BANJO_RENUT_RELEASE_SHADERS), but gpu.cmake wants the folder.
if(REXGLUE_PLATFORM_SWITCH OR CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
    file(MAKE_DIRECTORY "${RENUT_SHADER_DUMP_DIR}")
endif()
set(RENUT_ASSETS_DIR "${CMAKE_SOURCE_DIR}/assets" CACHE PATH "Game assets (default.xex and Bundle/)")

# Renut's XenosRecomp is built as an ExternalProject (gpu.cmake): it gets this build's whole host toolchain, not only
# the compiler paths (tools/renut_gpu_import.py adds the variable to gpu.cmake). On the PC, clang for the MSVC ABI.
set(BANJO_RENUT_XENOS_RECOMP_ARGS "")
foreach(_banjo_var CMAKE_C_COMPILER_TARGET CMAKE_CXX_COMPILER_TARGET CMAKE_LINKER_TYPE CMAKE_C_FLAGS CMAKE_CXX_FLAGS
                   CMAKE_AR CMAKE_RC_COMPILER CMAKE_MT)
    if(DEFINED ${_banjo_var} AND NOT "${${_banjo_var}}" STREQUAL "")
        list(APPEND BANJO_RENUT_XENOS_RECOMP_ARGS "-D${_banjo_var}=${${_banjo_var}}")
    endif()
endforeach()

# nfsmw-nx (2026-12-02): Need for Speed: Most Wanted's shaders pass COLOR2-COLOR5 (28 of its 152 shaders did not
# compile without them). XenosRecomp adds them last to every shader's interpolators, and the host geometry shaders
# (shaders/host/*_gs.hlsl, compiled with RENUT_HOST_SHADER_DEFINES in gpu.cmake) pass them on.
list(APPEND BANJO_RENUT_XENOS_RECOMP_ARGS "-DXENOS_RECOMP_COLOR2_5=ON")
# nfsmw-nx (2026-12-09): the grass's LOD as the 360's (Deko3D-NFSMW's build 282: nfsmw_quad_lod.h).
list(APPEND BANJO_RENUT_XENOS_RECOMP_ARGS "-DXENOS_RECOMP_QUAD_LOD=ON")
# nfsmw-nx (2026-12-02): the 285's Xenos products (xenos_product.h): the 360 gives 0 for 0 times Inf or NaN; the cheap
# form (the 283's guarded every product: GPU 36 -> 52 ms on the console).
list(APPEND BANJO_RENUT_XENOS_RECOMP_ARGS "-DXENOS_RECOMP_XMUL=ON")
set(RENUT_HOST_SHADER_DEFINES -DRENUT_INTERPOLATOR_COLOR2_5)

# Renut's SDK exports o1heap as rex::o1heap; banjo-nx's SDK fork names it o1heap.
if(TARGET o1heap AND NOT TARGET rex::o1heap)
    add_library(rex::o1heap ALIAS o1heap)
endif()

# The Switch build is a cross build on a Windows host: Renut's XenosRecomp (a host tool) cannot be built with the
# console's compiler. Its shader cache comes from a PC build of the same tree (tools/renut_switch_shader_cache.py
# writes a copy without the DXIL arrays, which only Windows reads).
if(REXGLUE_PLATFORM_SWITCH)
    # plume's Switch backend (UnleashedRecomp-NX's patches, thirdparty/plume). nfsmw-nx (2026-12-01): no Vulkan driver
    # in the Switch build (Mesa's NVK taken out): deko3d only.
    set(PLUME_PLATFORM_SWITCH ON CACHE BOOL "" FORCE)
    set(PLUME_SWITCH_DEVKITPRO "${DEVKITPRO}" CACHE PATH "" FORCE)
    # banjo-nx (2026-10-17): plume's deko3d back end (renut_gpu_backend = "deko3d", docs/deko3d-renderer.md) and the
    # uam it compiles shader variants with on the console.
    set(PLUME_SWITCH_UAM_DIR "${CMAKE_SOURCE_DIR}/thirdparty/uam" CACHE PATH "" FORCE)
    set(PLUME_DEKO3D ON CACHE BOOL "deko3d back end (Switch)" FORCE)
    # The host shaders' deko3d blobs (gpu.cmake renut_host_shader) need the PC tools tools/deko3d_build_tools.sh builds.
    set(BANJO_DEKO3D_HOST_SHADERS ON)
    # Port 956 (hydro-thunder-nx 92606f50): the PC tools carry .exe only on a Windows host (a Linux host builds them without).
    if(CMAKE_HOST_WIN32)
        set(_banjo_host_exe ".exe")
    else()
        set(_banjo_host_exe "")
    endif()
    set(BANJO_DEKO3D_SPIRV_CROSS "${CMAKE_SOURCE_DIR}/../out/deko3d_tools/spirv-cross-build/spirv-cross${_banjo_host_exe}" CACHE FILEPATH
        "SPIRV-Cross for the deko3d host shaders (tools/deko3d_build_tools.sh)")
    set(BANJO_DEKO3D_UAM "${CMAKE_SOURCE_DIR}/../out/deko3d_tools/uam-build/uam${_banjo_host_exe}" CACHE FILEPATH
        "uam (thirdparty/uam built for the PC) for the deko3d host shaders (tools/deko3d_build_tools.sh)")
    foreach(_banjo_tool BANJO_DEKO3D_SPIRV_CROSS BANJO_DEKO3D_UAM)
        if(NOT EXISTS "${${_banjo_tool}}")
            message(FATAL_ERROR "No ${${_banjo_tool}}: run tools/deko3d_build_tools.sh first")
        endif()
    endforeach()
    # katamari-nx (2026-11-02, futari-nx's design): the release build (tools/renut_release_shaders.py,
    # app/out/renut_switch_release): no translated game shader in the NRO and the shader table without SPIR-V; the game's
    # shaders come from deko3d_glsl.bin beside the NRO, which the web installer makes from the player's files. OFF (the
    # everyday build): every translated shader built in (app/out/renut_switch).
    option(BANJO_RENUT_RELEASE_SHADERS "Switch: no translated game shader in the NRO (deko3d_glsl.bin beside it)" OFF)
    if(BANJO_RENUT_RELEASE_SHADERS)
        set(_banjo_renut_shaders "${CMAKE_SOURCE_DIR}/out/renut_switch_release")
    else()
        set(_banjo_renut_shaders "${CMAKE_SOURCE_DIR}/out/renut_switch")
    endif()
    # The game shaders' GLSL for deko3d (tools/deko3d_shader_package.py), embedded next to the SPIR-V cache.
    set(BANJO_DEKO3D_GLSL_CPP "${_banjo_renut_shaders}/deko3d_glsl_switch.cpp" CACHE FILEPATH
        "The deko3d GLSL package's source (tools/deko3d_shader_package.py)" FORCE)
    set(BANJO_RENUT_SHADER_CACHE_CPP "${_banjo_renut_shaders}/shader_cache_switch.cpp" CACHE FILEPATH
        "Renut's shader cache for the Switch build (from a PC build: tools/renut_switch_shader_cache.py)" FORCE)
    function(banjo_renut_shader_cache_override TARGET)
        if(NOT EXISTS "${BANJO_RENUT_SHADER_CACHE_CPP}")
            message(FATAL_ERROR "No ${BANJO_RENUT_SHADER_CACHE_CPP}: build the PC tree first, then run "
                                "tools/renut_switch_shader_cache.py (Renut's XenosRecomp runs on the host)")
        endif()
        target_sources(${TARGET} PRIVATE "${BANJO_RENUT_SHADER_CACHE_CPP}")
        # Port 981: its .incbin names the SPIR-V blob relative to app/ (tools/renut_switch_shader_cache.py).
        # Port 989 (smwos-nx's finding): -fno-lto, here and below: with LTO the asm is assembled at the link, where a
        # source's -Wa,-I is gone ("file not found: out/renut_switch/..."). Data only: nothing to optimise in them.
        set_source_files_properties("${BANJO_RENUT_SHADER_CACHE_CPP}" PROPERTIES SKIP_PRECOMPILE_HEADERS ON
                                    COMPILE_OPTIONS "-Wa,-I${CMAKE_SOURCE_DIR};-fno-lto")
    endfunction()
endif()

include("${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/gpu.cmake")

add_library(banjo_renut_gpu OBJECT
    "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/banjo_renut_select.cpp"
    "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/banjo_renut_tuning.cpp"
    "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/ultimate.cpp"  # renut-ultimate: the ported fixes' switches
    "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/sasrt_gpu_round.cpp"  # sasrt-nx's GPU rounds (2026-11-08, night)
    "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/ssasr_host50.cpp"  # ssasr-nx (2026-11-26, batch 4): the game thread's host code
    "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/banjo_renut_checks.cpp"
    "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/banjo_renut_record.cpp"
    # banjo-nx (2026-10-19, latency batch 3): the display's refresh for the frame limiter (it reads the presents' fences)
    "${CMAKE_SOURCE_DIR}/src/renut_engine/display_sync.cpp"
    "${CMAKE_SOURCE_DIR}/src/renut_engine/perf/frame_stats.cpp")
target_include_directories(banjo_renut_gpu PRIVATE
    "${CMAKE_SOURCE_DIR}"
    "${CMAKE_SOURCE_DIR}/src"
    "${REXGLUE_ENTRYPOINT_INCLUDE_DIR}"
    # banjo_renut_tuning.cpp: the Switch thread helpers (threading_switch.h, through src/me/me_platform_compat.h).
    "${REXSDK_DIR}/src/core")
target_link_libraries(banjo_renut_gpu PRIVATE rex::runtime)
if(REXGLUE_PLATFORM_SWITCH)
    # banjo-nx (2026-10-17): the deko3d back end's glue and the game shaders' GLSL package (docs/deko3d-renderer.md).
    target_sources(banjo_renut_gpu PRIVATE "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/banjo_renut_deko3d.cpp")
    if(EXISTS "${BANJO_DEKO3D_GLSL_CPP}")
        target_sources(banjo_renut_gpu PRIVATE "${BANJO_DEKO3D_GLSL_CPP}")
        # Port 981: its .incbin names deko3d_glsl.bin relative to app/ (tools/deko3d_shader_package.py).
        set_source_files_properties("${BANJO_DEKO3D_GLSL_CPP}" PROPERTIES SKIP_PRECOMPILE_HEADERS ON
                                    COMPILE_OPTIONS "-Wa,-I${CMAKE_SOURCE_DIR};-fno-lto")
    elseif(BANJO_RENUT_RELEASE_SHADERS)
        message(STATUS "banjo: no GLSL package in the NRO (BANJO_RENUT_RELEASE_SHADERS): deko3d_glsl.bin beside it")
    else()
        message(WARNING "No ${BANJO_DEKO3D_GLSL_CPP}: renut_gpu_backend = deko3d will have no game shaders "
                        "(tools/deko3d_shader_package.py)")
    endif()
endif()
if(COMMAND rexglue_apply_target_settings)
    rexglue_apply_target_settings(banjo_renut_gpu)
endif()
renut_gpu_setup(banjo_renut_gpu)
# banjo-nx (2026-10-23, render-thread round): the draw path's function-local statics (cvars read once: about 15 a draw,
# StoreCards / PhysicalOf at every page check) without the thread-safe guard, whose fast path is a load-acquire (LDARB)
# that holds back every later load on the A57. Sound here: these files run on the render thread; the one other caller
# (the content verifier thread's hashes) reaches only statics that every thread initialises to the same pointer.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set_property(SOURCE
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/render/draw.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/guest/command_buffers.cpp"
        # banjo-nx (2026-11-20, sasrt-nx's render-thread round 2 #10): the switches' accessors the draw path calls
        # (ultimate.cpp: 51 statics, each a key's value; banjo_renut_tuning.cpp: the same, its A/B list under
        # std::call_once; render_thread.cpp: one constant-initialised atomic).
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/ultimate.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/banjo_renut_tuning.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/backend/render_thread.cpp"
        TARGET_DIRECTORY banjo_renut_gpu APPEND PROPERTY COMPILE_OPTIONS "-fno-threadsafe-statics")
# renut-ultimate: ssasr-nx's batch 4 #18 as an option, OFF: it checked its own copies of these files, and the base's
# have function-local statics from other ports since. A port that checks its statics turns it on.
option(SSASR_NO_THREADSAFE_STATICS_MORE "Ten more of the game thread's renderer files without thread-safe statics" OFF)
if(SSASR_NO_THREADSAFE_STATICS_MORE)
    # Port 411 (itc-nx d1948526): set_property, as the block above: set_source_files_properties takes no APPEND PROPERTY
    # form, so turning the option on failed at configure.
    set_property(SOURCE
        # ssasr-nx (2026-11-26, batch 4 #18): the game thread's per-draw
        # files too (the delta chain, the setters and their hooks, the callbacks, the stack headers, the gamma note):
        # their function-local statics are a key's value (the same whichever thread sets it), a log count, or
        # constant-initialised (std::array, std::vector, std::once_flag); none has a constructor that could run twice.
        # (hooks/resource.cpp stays out: its Edram static has one.)
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/backend/queued.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/backend/present.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/d3d/d3d_native_state.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/d3d/hooks/state.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/d3d/hooks/shader.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/d3d/hooks/draw.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/d3d/hooks/device.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/guest/callbacks.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/render/surfaces.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/ssasr_host50.cpp"
        TARGET_DIRECTORY banjo_renut_gpu APPEND PROPERTY COMPILE_OPTIONS "-fno-threadsafe-statics")
endif()
endif()
# banjo-nx (2026-10-28): BANJO_SWITCH_RENDERER_LINES also gives Renut's hot render-thread files line tables (-g1), so a
# console profile's samples name source lines (rt_breakdown.py). night_gpu4's ELF had none for them (every sample ":?").
# Debug info only: the generated code is the same.
if(REXGLUE_PLATFORM_SWITCH AND BANJO_SWITCH_RENDERER_LINES)
    set_property(SOURCE
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/render/draw.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/render/textures.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/render/surfaces.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/guest/command_buffers.cpp"
        TARGET_DIRECTORY banjo_renut_gpu APPEND PROPERTY COMPILE_OPTIONS "-g1")
endif()
# banjo-nx (2026-10-20): a Switch build without the Vulkan driver always boots Renut on deko3d, the one renderer that
# does not need it (banjo_renut_select.cpp, backend.cpp ResolveBackend). nfsmw-nx: every Switch build is one.
if(REXGLUE_PLATFORM_SWITCH)
    target_compile_definitions(banjo_renut_gpu PRIVATE BANJO_SWITCH_NO_VULKAN=1)
endif()
target_link_libraries(renut PRIVATE banjo_renut_gpu)
target_compile_definitions(renut PRIVATE BANJO_RENUT_RENDERER=1)
# katamari-nx (2026-10-30): Renut's hooks at Beautiful Katamari's functions (tools/renut_hook_remap_katamari.py,
# docs/katamari-notes.md) are registered in this build; OFF compiles them unregistered (banjo_renut_select.h).
# nfsmw-nx (2026-12-01): OFF. d3d/hooks/*.cpp still carry Katamari's addresses, which are other functions in Need for
# Speed: Most Wanted; NFSMW's own D3D layer (its 26 hooks at XDK 2.0.2135's functions) is grafted in their place
# (docs/ultimate-rebase-plan.md, 4.1).
# Port 746: a diagnostic build whose keys renut_hooks_off / renut_hooks_only switch single hooks off.
option(RENUT_HOOK_BISECT "Renut's hooks can be switched off one by one by key (a porting diagnostic)" OFF)
if(RENUT_HOOK_BISECT)
    target_compile_definitions(banjo_renut_gpu PRIVATE RENUT_HOOK_BISECT)
    target_compile_definitions(renut PRIVATE RENUT_HOOK_BISECT)
endif()
# Port 745: the draws in a submit run (6 or 14; renut_engine/gpu/backend/render_thread.cpp).
set(RENUT_SUBMIT_RUN_DRAWS 6 CACHE STRING "Staged draws in one submit run: 6 or 14")
set_property(CACHE RENUT_SUBMIT_RUN_DRAWS PROPERTY STRINGS 6 14)
if(NOT RENUT_SUBMIT_RUN_DRAWS STREQUAL "6")
    target_compile_definitions(banjo_renut_gpu PRIVATE RENUT_SUBMIT_RUN_DRAWS=${RENUT_SUBMIT_RUN_DRAWS})
endif()
option(KATAMARI_RENUT_HOOKS "Register Renut's hooks at Beautiful Katamari's functions" OFF)
if(KATAMARI_RENUT_HOOKS)
    target_compile_definitions(banjo_renut_gpu PRIVATE KATAMARI_RENUT_HOOKS=1)
    target_compile_definitions(renut PRIVATE KATAMARI_RENUT_HOOKS=1)
endif()
