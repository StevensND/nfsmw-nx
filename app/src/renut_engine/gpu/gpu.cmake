# reNut native renderer: plume (D3D12 + Vulkan), host shaders, and the Xenos
# shader cache produced by XenosRecomp (RENUT_RECOMP only).
#
# Included from the top-level CMakeLists.txt after the renut target exists:
#   include(src/renut_engine/gpu/gpu.cmake)
#   renut_gpu_setup(renut)

include(ExternalProject)

set(RENUT_GPU_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(RENUT_XENOS_RECOMP_DIR "${CMAKE_SOURCE_DIR}/thirdparty/reblue-XenosRecomp")
set(RENUT_SHADER_COMMON_DIR "${RENUT_XENOS_RECOMP_DIR}/XenosRecomp")
set(RENUT_GPU_GEN_DIR "${CMAKE_BINARY_DIR}/renut_gpu")

set(RENUT_SHADER_DUMP_DIR "${CMAKE_SOURCE_DIR}/shaders" CACHE PATH
    "Directory of dumped Xenos shader containers (tools/dump_shaders.py output)")
set(RENUT_ASSETS_DIR "${CMAKE_SOURCE_DIR}/assets" CACHE PATH
    "Game assets the shaders are dumped from (default.xex and Bundle/)")
# banjo-nx: one docstring argument. With two, set() is not a cache entry but a list
# ("<dir>;CACHE;PATH;..."), and the captures were never globbed or collected.
set(RENUT_SHADER_CAPTURE_DIR "${CMAKE_BINARY_DIR}/shader_capture" CACHE PATH
    "Where reNut, run from the build directory, captures shaders its cache lacks (renut_shader_capture_dir); the build adds them to RENUT_SHADER_DUMP_DIR")

# tools/dump_shaders.py, which runs when there are no dumped shaders yet
# (renut_xenos_shader_cache), needs Python 3 with the xxhash module.
if(NOT EXISTS "${RENUT_SHADER_DUMP_DIR}")
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import xxhash"
                    RESULT_VARIABLE renut_xxhash_missing OUTPUT_QUIET ERROR_QUIET)
    if(renut_xxhash_missing)
        message(FATAL_ERROR "tools/dump_shaders.py needs the Python xxhash module: "
                            "${Python3_EXECUTABLE} -m pip install xxhash")
    endif()
endif()

# plume is read-only and vendored; build it as-is.
if(NOT TARGET plume)
    add_subdirectory("${CMAKE_SOURCE_DIR}/thirdparty/plume" "${CMAKE_BINARY_DIR}/plume")
endif()

# The shader cache is zstd-compressed and its SPIR-V is smol-v encoded. Only the
# decoders are needed, built from the copies vendored with XenosRecomp.
enable_language(C)
set(RENUT_ZSTD_LIB_DIR "${RENUT_XENOS_RECOMP_DIR}/thirdparty/zstd/lib")
file(GLOB renut_zstd_sources
    "${RENUT_ZSTD_LIB_DIR}/common/*.c"
    "${RENUT_ZSTD_LIB_DIR}/compress/*.c"   # S4ep2-XBLA-nx: the frame captures compress their files (s4ep2_frame_capture)
    "${RENUT_ZSTD_LIB_DIR}/decompress/*.c")
add_library(renut_zstd STATIC ${renut_zstd_sources})
target_include_directories(renut_zstd PUBLIC "${RENUT_ZSTD_LIB_DIR}")
target_compile_definitions(renut_zstd PRIVATE ZSTD_DISABLE_ASM)
# Port 1495 (host code round, 2026-12-27): the only compression is the captures' at level 1 (draw.cpp, WriterMain), which is
# ZSTD_fast at every size (zstd's clevels.h); the other strategies are left out (zstd's own switches; 215 KB). A higher level
# still makes a valid frame, with ZSTD_fast. Decompression is not touched.
target_compile_definitions(renut_zstd PRIVATE
    ZSTD_EXCLUDE_DFAST_BLOCK_COMPRESSOR ZSTD_EXCLUDE_GREEDY_BLOCK_COMPRESSOR ZSTD_EXCLUDE_LAZY_BLOCK_COMPRESSOR
    ZSTD_EXCLUDE_LAZY2_BLOCK_COMPRESSOR ZSTD_EXCLUDE_BTLAZY2_BLOCK_COMPRESSOR ZSTD_EXCLUDE_BTOPT_BLOCK_COMPRESSOR
    ZSTD_EXCLUDE_BTULTRA_BLOCK_COMPRESSOR
    RENUT_ZSTD_ONE_SHOT=1)  # port 1923: nor dictionaries, sources in pieces, long distances (zstd_compress_internal.h)
set_target_properties(renut_zstd PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Shader containers are keyed by XXH3_64, hashed with the same xxHash
# XenosRecomp uses.
set(RENUT_XXHASH_DIR "${RENUT_XENOS_RECOMP_DIR}/thirdparty/xxHash")
add_library(renut_xxhash STATIC "${RENUT_XXHASH_DIR}/xxhash.c")
target_include_directories(renut_xxhash PUBLIC "${RENUT_XXHASH_DIR}")
set_target_properties(renut_xxhash PROPERTIES POSITION_INDEPENDENT_CODE ON)

set(RENUT_SMOLV_DIR "${RENUT_XENOS_RECOMP_DIR}/thirdparty/smol-v/source")
add_library(renut_smolv STATIC "${RENUT_SMOLV_DIR}/smolv.cpp")
target_include_directories(renut_smolv PUBLIC "${RENUT_SMOLV_DIR}")
set_target_properties(renut_smolv PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ---------------------------------------------------------------------------
# DXC: the copy vendored with XenosRecomp covers Windows and Linux.
# ---------------------------------------------------------------------------
set(RENUT_DXC_BIN_DIR "${RENUT_XENOS_RECOMP_DIR}/thirdparty/dxc-bin/bin/x64")
if(CMAKE_HOST_WIN32)
    set(RENUT_DXC "${RENUT_DXC_BIN_DIR}/dxc.exe")
else()
    # The Linux binary finds libdxcompiler next to it.
    set(RENUT_DXC env "LD_LIBRARY_PATH=${RENUT_XENOS_RECOMP_DIR}/thirdparty/dxc-bin/lib/x64" "${RENUT_DXC_BIN_DIR}/dxc-linux")
endif()

# renut_host_shader(<target> <stem> <profile>) compiles gpu/shaders/host/<stem>.hlsl
# to SPIR-V (always) and DXIL (Windows), as headers exposing
# g_<stem>_spirv / g_<stem>_dxil.
function(renut_host_shader TARGET STEM PROFILE)
    set(src "${RENUT_GPU_DIR}/shaders/host/${STEM}.hlsl")
    file(GLOB host_includes "${RENUT_GPU_DIR}/shaders/host/*.hlsli")
    # ilomilo-nx (2026-11-25): further arguments name the .hlsl files the shader includes (its variants).
    foreach(included IN LISTS ARGN)
        list(APPEND host_includes "${RENUT_GPU_DIR}/shaders/host/${included}")
    endforeach()

    set(formats spirv)
    if(WIN32)
        list(APPEND formats dxil)
    endif()

    foreach(fmt IN LISTS formats)
        set(format_args "")
        if(fmt STREQUAL "spirv")
            # Same cbuffer layout as D3D, and D3D clip space in vertex shaders.
            set(format_args -spirv -fvk-use-dx-layout)
            if(PROFILE MATCHES "^vs")
                list(APPEND format_args -fvk-invert-y)
            endif()
        endif()
        set(out "${RENUT_GPU_GEN_DIR}/host_shaders/${STEM}.${fmt}.h")
        add_custom_command(
            OUTPUT "${out}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${RENUT_GPU_GEN_DIR}/host_shaders"
            COMMAND ${RENUT_DXC} -T ${PROFILE} -E main -HV 2021 -all-resources-bound
                    -Wno-ignored-attributes ${format_args} ${RENUT_HOST_SHADER_DEFINES}
                    -Fh "${out}" -Vn g_${STEM}_${fmt} "${src}"
            DEPENDS "${src}" ${host_includes}
            COMMENT "Compiling host shader ${STEM}.hlsl (${PROFILE}, ${fmt})"
            VERBATIM)
        target_sources(${TARGET} PRIVATE "${out}")
    endforeach()

    # banjo-nx (2026-10-17): the deko3d back end's blob (tools/deko3d_host_shader.py: DXC, SPIRV-Cross, uam), for Switch
    # builds with plume's deko3d back end (docs/deko3d-renderer.md).
    if(BANJO_DEKO3D_HOST_SHADERS)
        set(out "${RENUT_GPU_GEN_DIR}/host_shaders/${STEM}.deko3d.h")
        set(tool "${CMAKE_SOURCE_DIR}/../tools/deko3d_host_shader.py")
        # pgr4-nx (2026-12-11): shaders/host/<stem>.deko3d.glsl, when there is one, is the deko3d form (hand-written for
        # uam: bound textures, dk_h2op's packed halves) in place of the HLSL's chain.
        set(glsl_args "")
        set(glsl_src "${RENUT_GPU_DIR}/shaders/host/${STEM}.deko3d.glsl")
        if(EXISTS "${glsl_src}")
            set(glsl_args --glsl "${glsl_src}")
        else()
            set(glsl_src "")
        endif()
        # pgr4-nx (2026-12-11): the push's textures as bound ones (render/bound_textures.h; tools/deko3d_host_shader.py
        # bind_push_textures): their draws bind them.
        if(STEM IN_LIST RENUT_DEKO3D_BOUND_HOST_SHADERS)
            list(APPEND glsl_args --bound)
        endif()
        add_custom_command(
            OUTPUT "${out}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${RENUT_GPU_GEN_DIR}/host_shaders"
            COMMAND "${PYTHON_EXECUTABLE}" "${tool}" --dxc ${RENUT_DXC} --spirv-cross "${BANJO_DEKO3D_SPIRV_CROSS}"
                    --uam "${BANJO_DEKO3D_UAM}" --profile ${PROFILE} --stem ${STEM} --src "${src}" --out "${out}"
                    ${glsl_args}
            DEPENDS "${src}" ${host_includes} "${tool}" "${CMAKE_SOURCE_DIR}/../tools/deko3d_glsl.py" ${glsl_src}
                    "${CMAKE_SOURCE_DIR}/../tools/pack_bytes.py" "${RENUT_GPU_DIR}/shaders/host/host_shader_dictionary.h"  # port 1920
            COMMENT "Compiling host shader ${STEM}.hlsl (${PROFILE}, deko3d)"
            VERBATIM)
        target_sources(${TARGET} PRIVATE "${out}")
    endif()
endfunction()

# Port 1340 (FSR 3.1, 2026-12-27): renut_deko3d_host_shader(<target> <stem> <profile>) compiles
# gpu/shaders/host/<stem>.deko3d.glsl, a pass only the deko3d back end has; nothing in other builds.
function(renut_deko3d_host_shader TARGET STEM PROFILE)
    if(BANJO_DEKO3D_HOST_SHADERS)
        set(src "${RENUT_GPU_DIR}/shaders/host/${STEM}.deko3d.glsl")
        set(out "${RENUT_GPU_GEN_DIR}/host_shaders/${STEM}.deko3d.h")
        set(tool "${CMAKE_SOURCE_DIR}/../tools/deko3d_host_shader.py")
        file(GLOB includes "${RENUT_GPU_DIR}/shaders/host/*.glsli")
        add_custom_command(
            OUTPUT "${out}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${RENUT_GPU_GEN_DIR}/host_shaders"
            COMMAND "${PYTHON_EXECUTABLE}" "${tool}" --dxc ${RENUT_DXC} --spirv-cross "${BANJO_DEKO3D_SPIRV_CROSS}"
                    --uam "${BANJO_DEKO3D_UAM}" --profile ${PROFILE} --stem ${STEM} --src "${src}" --out "${out}"
                    --glsl "${src}"
            DEPENDS "${src}" ${includes} "${tool}" "${CMAKE_SOURCE_DIR}/../tools/deko3d_glsl.py"
                    "${CMAKE_SOURCE_DIR}/../tools/pack_bytes.py" "${RENUT_GPU_DIR}/shaders/host/host_shader_dictionary.h"  # port 1920
            COMMENT "Compiling host shader ${STEM}.deko3d.glsl (${PROFILE}, deko3d)"
            VERBATIM)
        target_sources(${TARGET} PRIVATE "${out}")
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Xenos shader cache, in three steps:
#  1. tools/dump_shaders.py dumps every shader container from the game's
#     default.xex and bundles (RENUT_ASSETS_DIR) into RENUT_SHADER_DUMP_DIR,
#     only when that directory does not exist. An existing one is used as it
#     is, containers added by hand included; delete it to dump again.
#  2. The shaders reNut captured at runtime (RENUT_SHADER_CAPTURE_DIR: the ones
#     its cache lacked, which the game compiles itself and no dump has) are
#     copied into the dump directory, those it does not have yet. Then
#     XenosRecomp, built standalone with RENUT_RECOMP, recompiles every .bin
#     there into shader_cache.cpp (DXIL and SPIR-V, zstd-compressed).
#  3. shader_cache.cpp is compiled into the executable.
# ---------------------------------------------------------------------------
function(renut_xenos_shader_cache TARGET)
    if(COMMAND banjo_renut_shader_cache_override)
        banjo_renut_shader_cache_override(${TARGET})
        return()
    endif()
    set(recomp_prefix "${CMAKE_BINARY_DIR}/xenos_recomp")
    set(recomp_exe "${recomp_prefix}/build/XenosRecomp/XenosRecomp${CMAKE_EXECUTABLE_SUFFIX}")
    set(recomp_dxil ON)
    if(NOT WIN32)
        set(recomp_dxil OFF)
    endif()

    ExternalProject_Add(renut_xenos_recomp
        SOURCE_DIR "${RENUT_XENOS_RECOMP_DIR}"
        BINARY_DIR "${recomp_prefix}/build"
        PREFIX "${recomp_prefix}"
        CMAKE_ARGS
            -DCMAKE_BUILD_TYPE=Release
            -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
            -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
            -DXENOS_RECOMP_RENUT=ON
            -DXENOS_RECOMP_DXIL=${recomp_dxil}
            ${BANJO_RENUT_XENOS_RECOMP_ARGS}
        BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --target XenosRecomp --config Release
        INSTALL_COMMAND ""
        BUILD_BYPRODUCTS "${recomp_exe}"
        # Rebuild whenever its sources change (a no-op otherwise): the cache
        # layout comes from it.
        BUILD_ALWAYS ON
        USES_TERMINAL_BUILD ON)

    # 1. Dump, only when the dump directory does not exist yet (a fresh
    # checkout): the dump reads gigabytes of bundles, and an existing
    # directory is used as it is. Delete it to dump again.
    set(dump_outputs "")
    if(NOT EXISTS "${RENUT_SHADER_DUMP_DIR}")
        if(NOT EXISTS "${RENUT_ASSETS_DIR}/default.xex")
            message(FATAL_ERROR "No ${RENUT_ASSETS_DIR}/default.xex to dump shaders from: set "
                                "RENUT_ASSETS_DIR to the game's assets directory")
        endif()
        set(dump_outputs "${RENUT_SHADER_DUMP_DIR}/manifest.csv")
        add_custom_command(
            OUTPUT ${dump_outputs}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/dump_shaders.py"
                    --allow-problems --assets "${RENUT_ASSETS_DIR}" --out "${RENUT_SHADER_DUMP_DIR}"
            COMMENT "Dumping Xenos shaders from ${RENUT_ASSETS_DIR} to ${RENUT_SHADER_DUMP_DIR}"
            USES_TERMINAL VERBATIM)
    endif()

    # 2. Add the captures, then recompile; after the dump when there is one.
    # The globs pick up the containers already there and new captures (a
    # capture the dump directory already has changes nothing).
    set(cache_cpp "${RENUT_GPU_GEN_DIR}/shader_cache.cpp")
    file(GLOB shader_inputs CONFIGURE_DEPENDS "${RENUT_SHADER_DUMP_DIR}/*.bin")
    file(GLOB captured_inputs CONFIGURE_DEPENDS "${RENUT_SHADER_CAPTURE_DIR}/*.bin")
    # banjo-nx (banjo_gpu_early_alpha, package 27): tools/renut_early_alpha.py between two runs of the translator: the
    # first dumps the pixel shaders' HLSL (BANJO_HLSL_DUMP_ONLY), the pass gives the alpha-tested ones their early alpha
    # copy (self-checked against the original), the second compiles them (BANJO_HLSL_OVERRIDE). The dumps are game
    # data (build tree only). OFF: one run, as before.
    option(BANJO_RENUT_EARLY_ALPHA "Early alpha copies in Renut's pixel shaders (tools/renut_early_alpha.py)" ON)
    set(early_alpha_dir "${RENUT_GPU_GEN_DIR}/early_alpha_hlsl")
    if(BANJO_RENUT_EARLY_ALPHA)
        set(early_alpha_commands
            COMMAND ${CMAKE_COMMAND} -E rm -rf "${early_alpha_dir}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${early_alpha_dir}"
            COMMAND ${CMAKE_COMMAND} -E env BANJO_HLSL_DUMP_ONLY=1 "${recomp_exe}" "${RENUT_SHADER_DUMP_DIR}"
                    "${RENUT_GPU_GEN_DIR}/early_alpha_pass1.cpp" "${RENUT_SHADER_COMMON_DIR}/shader_common.h"
                    "${early_alpha_dir}"
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/../tools/renut_early_alpha.py" "${early_alpha_dir}")
        set(early_alpha_env ${CMAKE_COMMAND} -E env "BANJO_HLSL_OVERRIDE=${early_alpha_dir}")
        set(early_alpha_depends "${CMAKE_SOURCE_DIR}/../tools/renut_early_alpha.py"
                                "${CMAKE_SOURCE_DIR}/../tools/early_alpha.py")
    else()
        set(early_alpha_commands)
        set(early_alpha_env)
        set(early_alpha_depends)
    endif()
    add_custom_command(
        OUTPUT "${cache_cpp}"
        COMMAND "${CMAKE_COMMAND}" "-DCAPTURE_DIR=${RENUT_SHADER_CAPTURE_DIR}"
                "-DDUMP_DIR=${RENUT_SHADER_DUMP_DIR}"
                -P "${CMAKE_SOURCE_DIR}/cmake/collect_captured_shaders.cmake"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${RENUT_GPU_GEN_DIR}"
        ${early_alpha_commands}
        COMMAND ${early_alpha_env} "${recomp_exe}" "${RENUT_SHADER_DUMP_DIR}" "${cache_cpp}"
                "${RENUT_SHADER_COMMON_DIR}/shader_common.h"
        # ssasr-nx (2026-11-25): the translator's executable, not its ExternalProject target. The target is BUILD_ALWAYS,
        # so its stamp was new at every build and every PC build translated every shader again (Katamari's 195 in
        # seconds; this game's 6,745 in 15 minutes). The ordering stays (add_dependencies below); a changed translator
        # still relinks recomp_exe (BUILD_BYPRODUCTS), which reruns this.
        DEPENDS "${recomp_exe}" "${RENUT_SHADER_COMMON_DIR}/shader_common.h"
                "${CMAKE_SOURCE_DIR}/cmake/collect_captured_shaders.cmake"
                ${dump_outputs} ${shader_inputs} ${captured_inputs} ${early_alpha_depends}
        COMMENT "Recompiling Xenos shaders (RENUT_RECOMP) from ${RENUT_SHADER_DUMP_DIR}"
        USES_TERMINAL VERBATIM)

    # 3. Compile into the executable.
    add_custom_target(renut_shader_cache_gen DEPENDS "${cache_cpp}")
    add_dependencies(renut_shader_cache_gen renut_xenos_recomp)  # ssasr-nx: the translator is built first
    add_dependencies(${TARGET} renut_shader_cache_gen)
    target_sources(${TARGET} PRIVATE "${cache_cpp}")
    # The generated file is large and only holds byte arrays.
    set_source_files_properties("${cache_cpp}" PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
endfunction()

# ---------------------------------------------------------------------------
function(renut_gpu_setup TARGET)
    target_sources(${TARGET} PRIVATE
        # The host device, the frame and the render thread.
        ${RENUT_GPU_DIR}/../packed_bytes.cpp  # port 1920
        ${RENUT_GPU_DIR}/backend/backend.cpp
        ${RENUT_GPU_DIR}/backend/cold_start.cpp  # port 1562
        ${RENUT_GPU_DIR}/backend/stage_ahead.cpp  # port 1564
        ${RENUT_GPU_DIR}/backend/stage_round.cpp  # port 1660
        ${RENUT_GPU_DIR}/backend/gpu_profile.cpp
        ${RENUT_GPU_DIR}/backend/memory_report.cpp
        ${RENUT_GPU_DIR}/backend/native_window.cpp
        ${RENUT_GPU_DIR}/backend/present.cpp
        ${RENUT_GPU_DIR}/backend/queued.cpp
        ${RENUT_GPU_DIR}/backend/render_thread.cpp
        ${RENUT_GPU_DIR}/backend/video.cpp
        # The shader and declaration records and their host side (its hooks are Katamari's; NFSMW's layer registers
        # the game's shaders through it: RegisterGuestShaderContainer).
        ${RENUT_GPU_DIR}/d3d/hooks/shader.cpp
        # Guest-side records, command buffers and callbacks.
        ${RENUT_GPU_DIR}/guest/callbacks.cpp
        ${RENUT_GPU_DIR}/guest/command_buffers.cpp
        ${RENUT_GPU_DIR}/guest/guest_records.cpp
        ${RENUT_GPU_DIR}/guest/vblank.cpp
        ${RENUT_GPU_DIR}/guest/widescreen.cpp
        # reNut's overlay and the SDK's menus.
        ${RENUT_GPU_DIR}/overlay/app_integration.cpp
        ${RENUT_GPU_DIR}/overlay/overlay_drawer.cpp
        ${RENUT_GPU_DIR}/overlay/overlay_ui.cpp
        # Draws, targets, textures, shaders and formats.
        ${RENUT_GPU_DIR}/render/draw.cpp
        ${RENUT_GPU_DIR}/render/fetch_filters.cpp  # renut-ultimate (2026-11-16, port 145): tw2de_nx's
        ${RENUT_GPU_DIR}/render/format.cpp
        ${RENUT_GPU_DIR}/render/gpu_untile.cpp  # port 1187 (mf2_nx): renut_gpu_untile
        ${RENUT_GPU_DIR}/render/cpu_spike.cpp  # port 1190 (mf2_nx): renut_diag_cpu_spike_ms
        ${RENUT_GPU_DIR}/render/graphics_options.cpp
        ${RENUT_GPU_DIR}/render/pipeline.cpp
        ${RENUT_GPU_DIR}/render/shader_library.cpp
        ${RENUT_GPU_DIR}/render/smaa.cpp  # banjo-nx (2026-10-21)
        ${RENUT_GPU_DIR}/render/ui_scale.cpp  # banjo-nx (2026-10-21, internal resolution)
        # Ports 1340-1343 (mf2_nx / tw2de_nx, FSR 3.1; 2026-12-27)
        ${RENUT_GPU_DIR}/render/fsr3.cpp
        ${RENUT_GPU_DIR}/render/fsr3_objects.cpp
        ${RENUT_GPU_DIR}/render/fsr3_original.cpp
        ${RENUT_GPU_DIR}/render/fsr3_record.cpp
        ${RENUT_GPU_DIR}/render/fsr3_scene.cpp
        ${RENUT_GPU_DIR}/render/taa.cpp
        ${RENUT_GPU_DIR}/render/cmaa2.cpp
        ${RENUT_GPU_DIR}/render/fxaa.cpp  # pgr4-nx (2026-12-11, FXAA: renut_aa_handheld / _docked)
        ${RENUT_GPU_DIR}/render/half_layers.cpp  # port 1767 (svr2007-nx): renut_half_size_layers
        ${RENUT_GPU_DIR}/render/blend_probe.cpp  # port 1543: renut_diag_blend_exact
        ${RENUT_GPU_DIR}/render/surfaces.cpp
        ${RENUT_GPU_DIR}/render/texture_layout.cpp
        ${RENUT_GPU_DIR}/render/textures.cpp
        ${RENUT_GPU_DIR}/render/frame_objects.cpp  # port 1563
        ${RENUT_GPU_DIR}/render/upload_ring.cpp
        ${RENUT_GPU_DIR}/render/vertex_format.cpp)

    # nfsmw-nx (2026-12-09, docs/motor-base-plan.md): the guest D3D runtime, native, and its hooks (Katamari's XDK
    # 2.0.5632), and N&B's photo capture. NFSMW_MOTOR_BASE leaves them out: NFSMW's own D3D runs, and its layer
    # (src/nfsmw_motor) feeds the queue.
    if(NOT NFSMW_MOTOR_BASE)
        target_sources(${TARGET} PRIVATE
            ${RENUT_GPU_DIR}/d3d/d3d_native_state.cpp
            ${RENUT_GPU_DIR}/d3d/hooks/device.cpp
            ${RENUT_GPU_DIR}/d3d/hooks/draw.cpp
            ${RENUT_GPU_DIR}/d3d/hooks/resource.cpp
            ${RENUT_GPU_DIR}/d3d/hooks/state.cpp
            ${RENUT_GPU_DIR}/guest/photo_capture.cpp)
    endif()

    renut_host_shader(${TARGET} overlay_vs vs_6_0)
    renut_host_shader(${TARGET} overlay_ps ps_6_0)
    renut_host_shader(${TARGET} present_vs vs_6_0)
    renut_host_shader(${TARGET} present_ps ps_6_0)
    renut_host_shader(${TARGET} present_lut_ps ps_6_0)  # vivapinata-nx (2026-11-12, vivapinata_present_lut)
    renut_host_shader(${TARGET} depth_resolve_ps ps_6_0)
    renut_host_shader(${TARGET} depth_resolve_ms_ps ps_6_0)
    renut_host_shader(${TARGET} depth_resolve_float_ps ps_6_0)  # sasrt-nx (2026-11-08, sasrt_gpu_depth_resolve_float_ps)
    renut_host_shader(${TARGET} depth_resolve_ms_float_ps ps_6_0)  # port 1290 (renut_depth_resolve_ms_float_ps)
    renut_host_shader(${TARGET} texture_mip_ps ps_6_0)
    renut_host_shader(${TARGET} resolve_copy_ps ps_6_0)  # banjo-nx (2026-10-18)
    renut_host_shader(${TARGET} stencil_from_colour_ps ps_6_0)  # port 550 (fnxf_xiii-2): renut_edram_stencil
    renut_host_shader(${TARGET} resolve_ms2_ps ps_6_0)  # port 752 (Project G.E.C.K.): renut_ms_resolve_draw
    renut_host_shader(${TARGET} resolve_ms4_ps ps_6_0)
    renut_host_shader(${TARGET} resolve_ms8_ps ps_6_0)  # port 1974 (8x MSAA)
    renut_host_shader(${TARGET} resolve_ms8_linear_ps ps_6_0)  # port 1982 (renut_ms8_resolve_filtered)
    renut_host_shader(${TARGET} view_fp10_encode_ps ps_6_0)  # halo3-nx (2026-11-03)
    renut_host_shader(${TARGET} view_fp10_encode_1x_ps ps_6_0)  # asura-nx (asura_renut_view_sync_32bpp)
    renut_host_shader(${TARGET} view_fp10_decode_ps ps_6_0)  # asura-nx: 32bpp <-> 7e3 / 8888 <-> 2101010 EDRAM views
    renut_host_shader(${TARGET} view_fp10_decode_m0_ps ps_6_0)  # asura-nx
    renut_host_shader(${TARGET} s4ep2_view_bits_ps ps_6_0)  # S4ep2-XBLA-nx: 32_FLOAT views (s4ep2_view_sync_32float)
    # blur-nx (2026-11-10/11, port 76; its keys 216 and 220): a multisampled view resolved from the 1x target of its
    # sample grid; one EDRAM view written into another (edram_inherit.hlsli, four sample forms).
    renut_host_shader(${TARGET} sample_grid_resolve_ps ps_6_0)
    renut_host_shader(${TARGET} edram_inherit_ps ps_6_0)
    renut_host_shader(${TARGET} edram_inherit_src_ms_ps ps_6_0)
    renut_host_shader(${TARGET} edram_inherit_dst_ms_ps ps_6_0)
    renut_host_shader(${TARGET} edram_inherit_ms_ms_ps ps_6_0)
    renut_host_shader(${TARGET} resolve_clamp_ps ps_6_0)  # sasrt-nx (2026-10-20): 16-bit fixed-point resolves
    renut_host_shader(${TARGET} resolve_clamp_scaled_ps ps_6_0)  # asura-nx (asura_renut_fixed16_bias)
    renut_host_shader(${TARGET} s4ep2_resolve_7e3_ps ps_6_0)  # S4ep2-XBLA-nx (s4ep2_resolve_clamp_7e3)
    renut_host_shader(${TARGET} depth_restore_ps ps_6_0)  # sasrt-nx (2026-10-20): the EDRAM depth restore
    renut_host_shader(${TARGET} restore_select_vs vs_6_0)  # port 1263 (MPayne3-nx): renut_restore_stencil_adaptive
    renut_host_shader(${TARGET} restore_stencil_cs cs_6_0)  # port 1263
    renut_host_shader(${TARGET} blend_probe_ps ps_6_0)  # port 1543: renut_diag_blend_exact
    renut_host_shader(${TARGET} unseen_range_ps ps_6_0)  # port 1538: renut_unseen_passes
    renut_host_shader(${TARGET} unseen_tiles_vs vs_6_0)
    renut_host_shader(${TARGET} lsfg_light_ps ps_6_0)  # port 1210 (fh1-nx): the generated frame of LSFG's light form
    # pgr4-nx (2026-12-11, SMAA cheaper at the same quality): on the deko3d back end these read the push's textures as
    # BOUND ones (render/bound_textures.h: every draw of them binds the push's slots, render/smaa.cpp's Draw and
    # render/fxaa.cpp): uam's short texture forms, 15-18 % fewer instructions, the same samples.
    set(RENUT_DEKO3D_BOUND_HOST_SHADERS smaa_edge_ps smaa_edge_quad_ps smaa_edge_quad_rows_ps smaa_weights_ps smaa_weights_high_ps smaa_blend_ps
        fxaa_ps fxaa_inplace_ps fxaa_upscale_ps smaa_upscale_ps fxaa_mark_ps)
    # banjo-nx (2026-10-21, banjo_renut_smaa): SMAA 1x (render/smaa.cpp; app/thirdparty/smaa, MIT).
    renut_host_shader(${TARGET} smaa_vs vs_6_0)
    renut_host_shader(${TARGET} smaa_edge_ps ps_6_0)
    renut_host_shader(${TARGET} smaa_weights_ps ps_6_0)
    renut_host_shader(${TARGET} smaa_weights_high_ps ps_6_0)
    renut_host_shader(${TARGET} smaa_blend_ps ps_6_0)
    renut_host_shader(${TARGET} smaa_edge_ref_ps ps_6_0)
    renut_host_shader(${TARGET} smaa_edge_quad_ps ps_6_0)  # sasrt-nx (2026-12-03, sasrt_gpu_smaa_quad_edges)
    renut_host_shader(${TARGET} smaa_edge_quad_rows_ps ps_6_0)  # pgr3-nx (2026-12-15, pgr3_gpu_smaa_quad_rows)
    renut_host_shader(${TARGET} smaa_edge_quad_verify_ps ps_6_0)  # sasrt-nx (2026-12-03, its diagnostic)
    # banjo-nx (2026-10-21, internal resolution): the 3D image scaled to the display's resolution (render/ui_scale.cpp).
    renut_host_shader(${TARGET} ui_upscale_ps ps_6_0)
    renut_host_shader(${TARGET} ui_upscale_bicubic_ps ps_6_0)
    # the user (2026-12-18): MAKO Scaler (banjo_renut_upscale_filter 6; github.com/eugeniosegala/MAKO, GPL-3.0-or-later)
    renut_host_shader(${TARGET} ui_upscale_mako_ps ps_6_0)
    # (the user, 2026-12-18: its fast form, renut_mako_fast; on deko3d shaders/host/ui_upscale_mako_fast_ps.deko3d.glsl)
    renut_host_shader(${TARGET} ui_upscale_mako_fast_ps ps_6_0)
    # (its FP16 sum, renut_mako_fp16: on deko3d shaders/host/ui_upscale_mako_fp16_ps.deko3d.glsl, uam patch 19's TEXS.F16)
    renut_host_shader(${TARGET} ui_upscale_mako_fp16_ps ps_6_0 ui_upscale_mako_fast_ps.hlsl)
    renut_host_shader(${TARGET} fxaa_upscale_ps ps_6_0)  # pgr4-nx (2026-12-11, renut_fxaa_fused)
    renut_host_shader(${TARGET} smaa_upscale_ps ps_6_0)  # pgr4-nx (2026-12-11, renut_smaa_fused)
    # pgr4-nx (2026-12-11): FXAA (render/fxaa.cpp; fxaa.hlsli, two forms) and FSR 1's two passes (render/ui_scale.cpp,
    # banjo_renut_upscale_filter 2; shaders/host/ffx: AMD's FidelityFX headers, MIT).
    renut_host_shader(${TARGET} fxaa_ps ps_6_0)
    renut_host_shader(${TARGET} fxaa_inplace_ps ps_6_0)
    renut_host_shader(${TARGET} fsr_easu_ps ps_6_0 ffx/ffx_a.h ffx/ffx_fsr1.h)
    renut_host_shader(${TARGET} fsr_rcas_ps ps_6_0 ffx/ffx_a.h ffx/ffx_fsr1.h)
    renut_host_shader(${TARGET} fsr_flat_ps ps_6_0)  # pgr4-nx (2026-12-11, renut_fsr_masked)
    renut_host_shader(${TARGET} fxaa_mark_ps ps_6_0)  # pgr4-nx (2026-12-11, renut_fxaa_copy 4)
    # Port 1341 (FSR 3.1, our form of its passes; banjo_renut_upscale_filter 7) and port 1340 (the original passes, the reference)
    foreach(stem fsr3_prepare_ps fsr3_change_ps fsr3_mip_ps fsr3_change2_ps fsr3_state_ps fsr3_instability_ps fsr3_accumulate_ps fsr3_sharpen_ps fsr3_motion_ps
            fsr3_object_ps fsr3_object1_ps
            fsr3_sharpen_half_ps fsr3_prepare_tone_ps fsr3_change_half_ps fsr3_state_half_ps)  # (the last four: ports 1989-1991)
        renut_deko3d_host_shader(${TARGET} ${stem} ps_6_0)
    endforeach()
    renut_deko3d_host_shader(${TARGET} fsr3_moved_cs cs_6_0)
    foreach(stem cmaa2_edges_cs cmaa2_shapes_cs cmaa2_zs_cs  # port 2065
                 cmaa2_colours_cs  # port 2067
                 cmaa2_edges_shared_cs)  # port 2068
        renut_deko3d_host_shader(${TARGET} ${stem} cs_6_0)
    endforeach()
    # Port 1866 (TAA; renut_aa_handheld / _docked)
    foreach(stem taa_resolve_ps taa_resolve_own_ps taa_resolve_rev_ps taa_resolve_rev_own_ps taa_part_ps taa_part_rev_ps taa_over_ps taa_over_rev_ps taa_copy_ps taa_over_copy_ps taa_tiles_ps
            taa_marks_ps taa_marks_rev_ps taa_marks_part_ps taa_marks_part_rev_ps taa_marks_over_ps taa_marks_over_rev_ps taa_marks_check_ps)
        renut_deko3d_host_shader(${TARGET} ${stem} ps_6_0)
    endforeach()
    renut_deko3d_host_shader(${TARGET} taa_resolve_vs vs_6_0)
    renut_deko3d_host_shader(${TARGET} taa_copy_vs vs_6_0)
    renut_deko3d_host_shader(${TARGET} taa_tiles_vs vs_6_0)  # port 1971
    # Port 2060 (CMAA2; renut_aa_handheld / _docked)
    foreach(stem cmaa2_edges_ps cmaa2_edges_no_blue_ps cmaa2_shapes_ps cmaa2_simple_ps cmaa2_corner_ps cmaa2_ready_ps cmaa2_line_ps cmaa2_apply_ps)
        renut_deko3d_host_shader(${TARGET} ${stem} ps_6_0)
    endforeach()
    foreach(stem cmaa2_whole_vs cmaa2_blocks_vs cmaa2_corner_vs cmaa2_ready_vs cmaa2_lines_vs)
        renut_deko3d_host_shader(${TARGET} ${stem} vs_6_0)
    endforeach()
    foreach(pass clear clear_buffer prepare_inputs shading_change_pyramid shading_change prepare_reactivity luma_instability
                 accumulate_sharp accumulate_li_bil_sharp rcas_adapt)
        renut_deko3d_host_shader(${TARGET} fsr3_original_${pass}_cs cs_6_0)
    endforeach()
    renut_host_shader(${TARGET} ui_depth_upscale_ps ps_6_0)
    # Port 576: the geometry shaders read renut_interpolators.h (RENUT_INTERPOLATOR_TANGENT1), as XenosRecomp does.
    renut_host_shader(${TARGET} rectangle_list_gs gs_6_0 ../../../../../thirdparty/reblue-XenosRecomp/XenosRecomp/renut_interpolators.h)
    renut_host_shader(${TARGET} point_sprite_gs gs_6_0 ../../../../../thirdparty/reblue-XenosRecomp/XenosRecomp/renut_interpolators.h)
    # ilomilo-nx (2026-11-25, ilomilo_renut_gs_no_clip): the two without the clip distance.
    renut_host_shader(${TARGET} rectangle_list_noclip_gs gs_6_0 rectangle_list_gs.hlsl ../../../../../thirdparty/reblue-XenosRecomp/XenosRecomp/renut_interpolators.h)
    renut_host_shader(${TARGET} point_sprite_noclip_gs gs_6_0 point_sprite_gs.hlsl ../../../../../thirdparty/reblue-XenosRecomp/XenosRecomp/renut_interpolators.h)
    # Port 1148 (gracemeria-nx, renut_point_lean_gs): the point sprites with the fog and the point coordinate alone.
    renut_host_shader(${TARGET} point_sprite_lean_gs gs_6_0 point_sprite_gs.hlsl ../../../../../thirdparty/reblue-XenosRecomp/XenosRecomp/renut_interpolators.h)
    renut_host_shader(${TARGET} point_sprite_lean_noclip_gs gs_6_0 point_sprite_gs.hlsl ../../../../../thirdparty/reblue-XenosRecomp/XenosRecomp/renut_interpolators.h)
    renut_host_shader(${TARGET} stream_convert_cs cs_6_0)
    renut_host_shader(${TARGET} fetch_copy_cs cs_6_0)  # sasrt-nx (2026-11-08, sasrt_gpu_fetch_copy_compute)
    renut_host_shader(${TARGET} texel_readback_cs cs_6_0)  # sasrt-nx (2026-11-08, sasrt_gpu_texel_readback_compute)
    renut_host_shader(${TARGET} guest_untile_cs cs_6_0 guest_untile_math.hlsli)  # port 1187 (mf2_nx): renut_gpu_untile
    renut_host_shader(${TARGET} rcp_table_cs cs_6_0)  # ssasr-nx (2026-12-01): the GPU's reciprocals (pass rcptab)
    renut_host_shader(${TARGET} rcp_mantissa_cs cs_6_0)  # ssasr-nx (2026-12-01): its reciprocal model (preshader)
    renut_host_shader(${TARGET} present_lut_cs cs_6_0)  # ssasr-nx (2026-12-01): the scan-out by the compute engine
    renut_host_shader(${TARGET} target_readback_cs cs_6_0)
    if(NFSMW_MOTOR_BASE)  # nfsmw-nx (2026-12-09): the occluded-object test's depth reduction (nfsmw_tapados)
        renut_host_shader(${TARGET} depth_reduce_cs cs_6_0)
    endif()

    renut_xenos_shader_cache(${TARGET})

    target_include_directories(${TARGET} PRIVATE
        "${CMAKE_SOURCE_DIR}/src"
        "${RENUT_GPU_DIR}/shaders"
        "${RENUT_GPU_GEN_DIR}"
        "${RENUT_SHADER_COMMON_DIR}")
    # Ahead of the SDK's include directory, which ships a different xxhash.h.
    target_include_directories(${TARGET} BEFORE PRIVATE "${RENUT_XXHASH_DIR}")

    # reNut's overlay (overlay/overlay_ui.cpp) has a Dear ImGui of its own, the same
    # 1.92.5 the SDK exports from rexruntime. ImGui keeps one current context
    # per copy, and the SDK switches its copy's from any thread (the input
    # system asks ImGuiDrawer::GetIO() on the game thread whenever the game
    # polls input), which pulled the overlay's context away mid-frame. Compiled
    # into the executable, these definitions take precedence over rexruntime's
    # imports; the headers go ahead of the SDK's identical ones.
    set(RENUT_IMGUI_DIR "${CMAKE_SOURCE_DIR}/thirdparty/imgui")
    set(renut_imgui_sources
        "${RENUT_IMGUI_DIR}/imgui.cpp"
        "${RENUT_IMGUI_DIR}/imgui_draw.cpp"
        "${RENUT_IMGUI_DIR}/imgui_tables.cpp"
        "${RENUT_IMGUI_DIR}/imgui_widgets.cpp")
    # banjo-nx: not on the Switch, where everything links statically: a second copy there is a second definition of
    # every ImGui symbol. The console uses the SDK's copy, and Renut's overlay is not started there (app_integration).
    if(NOT REXGLUE_PLATFORM_SWITCH)
        target_sources(${TARGET} PRIVATE ${renut_imgui_sources})
        set_source_files_properties(${renut_imgui_sources} PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    endif()
    target_include_directories(${TARGET} BEFORE PRIVATE "${RENUT_IMGUI_DIR}")
    target_compile_definitions(${TARGET} PRIVATE RENUT_RECOMP)
    target_link_libraries(${TARGET} PRIVATE plume renut_zstd renut_smolv renut_xxhash rex::o1heap)

    if(WIN32)
        target_link_libraries(${TARGET} PRIVATE d3d12 dxgi)
    elseif(NOT APPLE AND NOT REXGLUE_PLATFORM_SWITCH)
        # plume's Linux Vulkan surface is Xlib; volk loads libvulkan itself.
        find_package(X11 REQUIRED)
        target_link_libraries(${TARGET} PRIVATE X11::X11)
    endif()
endfunction()
