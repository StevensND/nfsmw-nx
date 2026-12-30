# nfsmw-nx (2026-12-02, rebase, decision B: docs/ultimate-rebase-plan.md sections 13 and 14): the Switch build with the
# 287's app (app/src/nfsmw) and its render stack (app/nfsmw_render) in place of the base's game layer and renderer.
# The base's SDK, code generation, post-codegen passes and CPU work stay. Turned on with -DNFSMW_APP_287=ON.
#
# Two parts, as app/CMakeLists.txt needs them:
#   - before add_executable: RENUT_SOURCES becomes the 287's Switch list (its app/CMakeLists.txt with
#     REXGLUE_SWITCH_DEKO3D and NFSMW_DEKO3D_D3D on) and the base's sources the generated code goes with;
#   - after it: nfsmw_287_app_setup(<target>), the 287's deko3d D3D renderer (gpu_nfsmw.cmake), its uam (the SDK
#     copy, uamlib), SPIRV-Cross and FFmpeg's WMV3 decoder.

set(NFSMW_287_APP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/nfsmw")
set(NFSMW_287_RENDER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/nfsmw_render")

set(RENUT_SOURCES
    # The 287's app: main.cpp (NfsmwApp, nfsmw_app.h), its D3D layer's hooks, audio, natives, menu and L+R shortcuts.
    src/nfsmw/main.cpp
    src/nfsmw/nfsmw_d3d_trace.cpp
    src/nfsmw/nfsmw_render_targets.cpp
    src/nfsmw/nfsmw_recortes_carrera.cpp
    src/nfsmw/nfsmw_audio_servidor.cpp
    src/nfsmw/nfsmw_hilos_switch.cpp
    src/nfsmw/nfsmw_audio_perfil_funciones.cpp
    src/nfsmw/nfsmw_audio_motor_sonda.cpp
    src/nfsmw/nfsmw_audio_motor_tiempo.cpp
    src/nfsmw/nfsmw_medida_jdlz.cpp
    src/nfsmw/nfsmw_musica_propia.cpp
    src/nfsmw/nfsmw_musica_mega.cpp  # nfsmw-nx (2026-12-17): the music streamed from a MEGA folder link
    src/nfsmw/nfsmw_musica_opus.cpp  # nfsmw-nx (2026-12-05): step 8, the music from Opus (way A)
    src/nfsmw/nfsmw_voces_opus.cpp  # nfsmw-nx (2026-12-05): step 8, the voices (MicroTalk); for now the decoder check
    src/nfsmw/nfsmw_audio_remuestreo.cpp
    src/nfsmw/nfsmw_audio_filtro.cpp
    src/nfsmw/nfsmw_arreglos_juego.cpp
    src/nfsmw/nfsmw_audio_suma.cpp
    src/nfsmw/nfsmw_audio_motor_mezcla.cpp
    src/nfsmw/nfsmw_entorno_mesa.cpp
    src/nfsmw/nfsmw_video_diag.cpp
    src/nfsmw/nfsmw_video_wmv3.cpp
    src/nfsmw/nfsmw_video_nativo.cpp
    src/nfsmw/nfsmw_video_hevc.cpp  # nfsmw-nx (2026-12-05): step 8, the H.265 movies on nxvideo (NVDEC)
    src/nfsmw/nfsmw_recorte_sombras.cpp
    src/nfsmw/nfsmw_sombras_lod.cpp
    src/nfsmw/nfsmw_nativo_sistema.cpp
    src/nfsmw/nfsmw_espera_anillo.cpp
    src/nfsmw/nfsmw_espera_fotograma.cpp
    src/nfsmw/nfsmw_nucleo3.cpp
    src/nfsmw/nfsmw_perfil_anillo.cpp
    src/nfsmw/nfsmw_d3d_registros_nativo.cpp
    src/nfsmw/nfsmw_material_nativo.cpp
    src/nfsmw/nfsmw_eview_nativo.cpp
    src/nfsmw/nfsmw_matrices_nativo.cpp
    src/nfsmw/nfsmw_escenario_nativo.cpp
    src/nfsmw/nfsmw_efecto_pasada_nativo.cpp
    src/nfsmw/nfsmw_pegamento_nativo.cpp
    src/nfsmw/nfsmw_nativo_captura.cpp
    src/nfsmw/nfsmw_nativo_shaders.cpp
    src/nfsmw/nfsmw_shader_library.cpp
    src/nfsmw/nfsmw_nativo_ganchos.cpp
    src/nfsmw/nfsmw_escenario_lod.cpp
    src/nfsmw/nfsmw_streaming_anticipacion.cpp
    src/nfsmw/nfsmw_extras.cpp  # nfsmw-nx (2026-12-13): Black Edition and the UG2 bonus, from the Swap
    src/nfsmw/nfsmw_ediciones.cpp  # nfsmw-nx (2026-12-16): one NRO for every edition (docs/nro-unico.md)
    src/nfsmw/nfsmw_dos_jugadores.cpp  # nfsmw-nx (2026-12-20): split screen, one player per controller (issue 37)
    src/nfsmw/nfsmw_prueba_entrada.cpp
    src/nfsmw/nfsmw_ajustes_graficos.cpp
    src/nfsmw/nfsmw_menu_ajustes.cpp
    src/nfsmw/nfsmw_panel_perfil.cpp
    src/nfsmw/nfsmw_copias_partidas.cpp
    src/nfsmw/nfsmw_trucos.cpp  # nfsmw-nx (2026-12-27): the cheat menu (L + R + Left)
    src/nfsmw/nfsmw_pgo.cpp
    src/nfsmw/nfsmw_dk_nucleo.cpp
    src/nfsmw/nfsmw_dk_glsl.cpp
    src/nfsmw/nfsmw_dk_cache_dksh.cpp
    src/nfsmw/nfsmw_dk_compilador.cpp
    src/nfsmw/nfsmw_dk_presentador.cpp
    src/nfsmw/nfsmw_dk_logo_inicio.cpp
    src/nfsmw/nfsmw_dk_destinos.cpp
    src/nfsmw/nfsmw_dk_dibujos.cpp
    src/nfsmw/nfsmw_dk_texturas.cpp
    src/nfsmw/nfsmw_dk_geometria.cpp
    src/nfsmw/nfsmw_dk_libc.cpp
    src/nfsmw/nfsmw_deko3d_d3d.cpp
    # What the base SDK takes from the base app's sources this build leaves out (src/me/me_native_system.cpp's).
    src/nfsmw_base_links.cpp
    # The base's sources the generated code and the SDK go with: the build stamp, the per-thread small allocator, the
    # enhancement table, the post-codegen self-checks and forms check, the microbench and the hot copies.
    src/build_stamp.cpp
    src/blur_small_alloc.cpp
    src/cpu/banjo_enhancements.cpp
    src/cpu/banjo_codegen_checks.cpp
    src/cpu/banjo_forms_selfcheck.cpp
    src/cpu/blur_microbench.cpp
    src/cpu/banjo_hot_guest.cpp
    ${BANJO_HOT_SHARD_FILES}
    # The base's PGO profile collection (BANJO_PGO=generate: pgo/banjo_pgo_<N>.stream next to the NRO; empty
    # otherwise). The 287's own (src/nfsmw/nfsmw_pgo.cpp) only builds with its NFSMW_PGO_GENERAR, never set here.
    src/banjo_pgo.cpp)

# nfsmw-nx (2026-12-09, docs/motor-base-plan.md): the same app on the BASE's renderer (banjo_renut_gpu, the target
# cmake/banjo_renut_gpu.cmake makes with BANJO_RENUT_RENDERER), with NFSMW's D3D layer (src/nfsmw_motor) built into it so
# it reads the base's headers (gpu/...). NFSMW_MOTOR_BASE selects NFSMW's device layout in the base's d3d.h. The base's
# own D3D hooks stay unregistered (KATAMARI_RENUT_HOOKS off): NFSMW's D3D runs and its layer feeds the base's queue.
function(nfsmw_motor_base_setup TARGET)
    target_include_directories(${TARGET} PRIVATE "${NFSMW_287_APP_DIR}" "${REXSDK_DIR}/src/ui/shaders"
                               "${CMAKE_SOURCE_DIR}/src/renut_engine" "${CMAKE_SOURCE_DIR}/src/nfsmw_motor")
    target_compile_definitions(${TARGET} PRIVATE NFSMW_APP_287=1 NFSMW_DEKO3D=1 NFSMW_DEKO3D_D3D=1 NFSMW_MOTOR_BASE=1)
    # nfsmw-nx (2026-12-18): the base's game menu (A+B+X+Y+L+R), with NFSMW's rows.
    target_sources(${TARGET} PRIVATE "${CMAKE_SOURCE_DIR}/src/game_menu.cpp" "${NFSMW_287_APP_DIR}/nfsmw_menu_base.cpp"
                   "${NFSMW_287_APP_DIR}/nfsmw_actualizacion.cpp" "${NFSMW_287_APP_DIR}/nfsmw_actualizacion_toml.cpp"
                   "${NFSMW_287_APP_DIR}/nfsmw_vincular_mega.cpp")
    # nfsmw-nx (2026-12-19): the new version's notice and the update from the console: this build's version and the
    # nfsmw.toml it ships with (what the player changed is told from it).
    target_compile_definitions(${TARGET} PRIVATE NFSMW_VERSION="${NFSMW_VERSION}")
    set(_nfsmw_toml "${CMAKE_SOURCE_DIR}/nfsmw.toml")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_nfsmw_toml}")
    file(READ "${_nfsmw_toml}" _nfsmw_toml_texto)
    file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/nfsmw_version/nfsmw_toml_de_serie.h" CONTENT
"// Made by app/cmake/nfsmw_287_app.cmake from app/nfsmw.toml.
#pragma once
inline constexpr const char* kTomlDeSerie = R\"NFSMWTOML(@_nfsmw_toml_texto@)NFSMWTOML\";
" @ONLY)
    target_include_directories(${TARGET} PRIVATE "${CMAKE_BINARY_DIR}/nfsmw_version")
    file(GLOB _nfsmw_motor_sources "${CMAKE_SOURCE_DIR}/src/nfsmw_motor/*.cpp")
    target_sources(banjo_renut_gpu PRIVATE ${_nfsmw_motor_sources}
                   # banjo_renut_tuning.cpp's thread ticks (the base's app builds it; NFSMW's did not)
                   "${CMAKE_SOURCE_DIR}/src/profiler/cpu_profiler_switch.cpp"
                   # port 1863 (tools/cast_sites.py; banjo_renut_tuning.cpp's A/B switches it)
                   "${CMAKE_SOURCE_DIR}/src/cpu/cast_sites.cpp")
    target_compile_definitions(banjo_renut_gpu PRIVATE NFSMW_MOTOR_BASE=1)
    target_include_directories(banjo_renut_gpu PRIVATE "${CMAKE_SOURCE_DIR}/src/nfsmw_motor")
    # The app's older native renderer (src/nfsmw/nfsmw_dk_*, idle with deko3d_d3d but still linked by
    # nfsmw_nativo_sistema.cpp): its GLSL and uam, as nfsmw_287_app_setup gives them.
    if(NOT TARGET uamlib)
        add_subdirectory("${NFSMW_287_RENDER_DIR}/thirdparty/uam_sdk" nfsmw_uam EXCLUDE_FROM_ALL)
    endif()
    set(SPIRV_CROSS_CLI OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_HLSL OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_MSL OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_CPP OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_REFLECT OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_C_API OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_UTIL OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
    if(NOT TARGET spirv-cross-glsl)
        add_subdirectory("${NFSMW_287_RENDER_DIR}/thirdparty/SPIRV-Cross" nfsmw_spirv_cross EXCLUDE_FROM_ALL)
    endif()
    target_link_libraries(${TARGET} PRIVATE uamlib spirv-cross-glsl spirv-cross-core)
    # NFSMW's link options (Deko3D-NFSMW's gpu_nfsmw.cmake): the luminance read and LockRect hooks of the app keep the
    # game's functions under other names, and the occlusion query read (8258F998) goes through the layer's hook even
    # for direct calls.
    get_target_property(_nfsmw_source_dir ${TARGET} SOURCE_DIR)
    set_property(SOURCE "${_nfsmw_source_dir}/src/nfsmw/nfsmw_render_targets.cpp" APPEND PROPERTY COMPILE_DEFINITIONS
                 sub_82223308=nfsmw_luminancia_anterior)
    set_property(SOURCE "${_nfsmw_source_dir}/src/nfsmw/nfsmw_video_bridge.cpp" APPEND PROPERTY COMPILE_DEFINITIONS
                 sub_82589DF0=nfsmw_lockrect_anterior)
    target_link_options(${TARGET} PRIVATE "LINKER:--wrap=__imp__sub_8258F998")
    target_compile_definitions(renut_recomp PRIVATE __imp__sub_8258F998=sub_8258F998)
    get_target_property(_nfsmw_recomp_sources renut_recomp SOURCES)
    get_target_property(_nfsmw_recomp_dir renut_recomp SOURCE_DIR)
    foreach(_nfsmw_recomp_source IN LISTS _nfsmw_recomp_sources)
        get_filename_component(_nfsmw_abs "${_nfsmw_recomp_source}" ABSOLUTE BASE_DIR "${_nfsmw_recomp_dir}")
        if(EXISTS "${_nfsmw_abs}" AND _nfsmw_abs MATCHES "renut_recomp[.][0-9]+[.]cpp$")
            file(STRINGS "${_nfsmw_abs}" _nfsmw_query_definition REGEX [[^DEFINE_REX_FUNC\(sub_8258F998\)]])
            if(_nfsmw_query_definition)
                set_property(SOURCE "${_nfsmw_abs}" TARGET_DIRECTORY renut_recomp
                             APPEND PROPERTY COMPILE_OPTIONS -U__imp__sub_8258F998)
            endif()
        endif()
    endforeach()
    # FFmpeg's WMV3 decoder for the movies (nfsmw_video_wmv3.cpp).
    target_link_libraries(${TARGET} PRIVATE libavcodec)
    # nfsmw-nx (2026-12-17): the MEGA music stream (nfsmw_musica_mega.cpp): devkitPro's curl (switch-curl, the console's
    # SSL service) and nlohmann::json (the copy inja ships).
    target_include_directories(${TARGET} PRIVATE "${REXSDK_DIR}/thirdparty/inja/third_party/include")
    if(REXGLUE_PLATFORM_SWITCH)
        target_include_directories(${TARGET} PRIVATE "${DEVKITPRO}/portlibs/switch/include")
        target_link_libraries(${TARGET} PRIVATE "${DEVKITPRO}/portlibs/switch/lib/libcurl.a"
                              "${DEVKITPRO}/portlibs/switch/lib/libz.a"
                              # nfsmw_vincular_mega.cpp: ECDH, HKDF and AES-GCM
                              "${DEVKITPRO}/portlibs/switch/lib/libmbedcrypto.a")
    endif()
endfunction()

function(nfsmw_287_app_setup TARGET)
    target_include_directories(${TARGET} PRIVATE "${NFSMW_287_APP_DIR}" "${REXSDK_DIR}/src/ui/shaders")
    target_compile_definitions(${TARGET} PRIVATE NFSMW_APP_287=1 NFSMW_DEKO3D=1 NFSMW_DEKO3D_D3D=1)
    # The 287's deko3d D3D renderer (Deko3D-NFSMW): its engine, plume (deko3d only), shader cache and GLSL package.
    set(DEKO3D_NFSMW_DIR "${NFSMW_287_RENDER_DIR}" CACHE PATH "The 287's render stack (app/nfsmw_render)" FORCE)
    include("${NFSMW_287_RENDER_DIR}/src/gpu/gpu_nfsmw.cmake")
    deko3d_nfsmw_gpu_setup(${TARGET})
    # The console's GLSL to DKSH step (uamlib, the SDK copy the 287's app linked) and SPIR-V to GLSL (SPIRV-Cross).
    if(NOT TARGET uamlib)
        add_subdirectory("${NFSMW_287_RENDER_DIR}/thirdparty/uam_sdk" nfsmw_uam EXCLUDE_FROM_ALL)
    endif()
    set(SPIRV_CROSS_CLI OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_HLSL OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_MSL OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_CPP OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_REFLECT OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_C_API OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_UTIL OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
    if(NOT TARGET spirv-cross-glsl)
        add_subdirectory("${NFSMW_287_RENDER_DIR}/thirdparty/SPIRV-Cross" nfsmw_spirv_cross EXCLUDE_FROM_ALL)
    endif()
    target_link_libraries(${TARGET} PRIVATE uamlib spirv-cross-glsl spirv-cross-core)
    # FFmpeg's WMV3 decoder for the movies (nfsmw_video_wmv3.cpp).
    target_link_libraries(${TARGET} PRIVATE libavcodec)
    # nfsmw-nx (2026-12-17): the MEGA music stream (nfsmw_musica_mega.cpp): devkitPro's curl (switch-curl, the console's
    # SSL service) and nlohmann::json (the copy inja ships).
    target_include_directories(${TARGET} PRIVATE "${REXSDK_DIR}/thirdparty/inja/third_party/include")
    if(REXGLUE_PLATFORM_SWITCH)
        target_include_directories(${TARGET} PRIVATE "${DEVKITPRO}/portlibs/switch/include")
        target_link_libraries(${TARGET} PRIVATE "${DEVKITPRO}/portlibs/switch/lib/libcurl.a"
                              "${DEVKITPRO}/portlibs/switch/lib/libz.a")
    endif()
endfunction()
