project(XenosRecomp)

if (WIN32)
    option(XENOS_RECOMP_DXIL "Generate DXIL shader cache" ON)
endif()

option(XENOS_RECOMP_RENUT "Recompile for reNut (Banjo-Kazooie: Nuts & Bolts)" OFF)

set(SMOLV_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../thirdparty/smol-v/source")

add_executable(XenosRecomp 
    constant_table.h
    dxc_compiler.cpp
    dxc_compiler.h
    main.cpp
    pch.h
    shader.h
    shader_code.h
    shader_recompiler.cpp
    shader_recompiler.h
    "${SMOLV_SOURCE_DIR}/smolv.cpp")

target_link_libraries(XenosRecomp PRIVATE
    Microsoft::DirectXShaderCompiler
    xxHash::xxhash
    libzstd_static
    fmt::fmt)

target_include_directories(XenosRecomp PRIVATE ${SMOLV_SOURCE_DIR})

target_precompile_headers(XenosRecomp PRIVATE pch.h)

if (CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
    target_compile_options(XenosRecomp PRIVATE -Wno-switch -Wno-unused-variable -Wno-null-arithmetic -fms-extensions)

    include(CheckCXXSymbolExists)
    check_cxx_symbol_exists(_LIBCPP_VERSION version LIBCPP)
    if(LIBCPP)
        # Allows using std::execution
        target_compile_options(XenosRecomp PRIVATE -fexperimental-library)
    endif()
endif()

if (WIN32)
    target_compile_definitions(XenosRecomp PRIVATE _CRT_SECURE_NO_WARNINGS)
    add_custom_command(TARGET XenosRecomp POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_RUNTIME_DLLS:XenosRecomp> $<TARGET_FILE_DIR:XenosRecomp>
        COMMAND_EXPAND_LISTS
    )
endif()

if (XENOS_RECOMP_DXIL)
    target_compile_definitions(XenosRecomp PRIVATE XENOS_RECOMP_DXIL)
    target_link_libraries(XenosRecomp PRIVATE Microsoft::DXIL)
endif()

if (XENOS_RECOMP_RENUT)
    target_compile_definitions(XenosRecomp PRIVATE RENUT_RECOMP)
endif()

# nfsmw-nx (2026-12-02): COLOR2-COLOR5 as interpolators (shader_recompiler.cpp INTERPOLATORS). Need for Speed: Most
# Wanted's shaders pass and read them; without them 28 of its 152 shaders do not compile. Every shader declares every
# interpolator, so this re-keys every shader: a port that needs it turns it on (app/cmake/banjo_renut_gpu.cmake).
option(XENOS_RECOMP_COLOR2_5 "COLOR2-COLOR5 as interpolators" OFF)
# nfsmw-nx (2026-12-09; Deko3D-NFSMW's build 282, nfsmw_quad_lod.h): a pixel shader's texture fetches out of the
# predicated blocks, so their derivatives (and the LOD) are the whole quad's, as the 360's.
option(XENOS_RECOMP_QUAD_LOD "Pixel shader fetches with the whole quad's derivatives (Need for Speed: Most Wanted)" OFF)
if (XENOS_RECOMP_QUAD_LOD)
    target_compile_definitions(XenosRecomp PRIVATE NFSMW_QUAD_LOD)
endif()
if (XENOS_RECOMP_COLOR2_5)
    target_compile_definitions(XenosRecomp PRIVATE RENUT_INTERPOLATOR_COLOR2_5)
endif()

# nfsmw-nx (2026-12-02; the 285's xmul): Xenos products (0 times Inf or NaN is 0) in every MUL, MAD and DP, with the
# guards a local proof shows unneeded left out (xenos_product.h). Changes every shader's text: a port turns it on.
option(XENOS_RECOMP_XMUL "Xenos products: a zero factor gives 0 even times Inf or NaN" OFF)
if (XENOS_RECOMP_XMUL)
    target_compile_definitions(XenosRecomp PRIVATE RENUT_XENOS_XMUL)
endif()
