add_library(rexfilesystem OBJECT
    device.cpp
    entry.cpp
    virtual_file_system.cpp
    devices/disc_image_device.cpp
    devices/disc_image_entry.cpp
    devices/disc_image_file.cpp
    devices/host_path_device.cpp
    devices/host_path_entry.cpp
    devices/host_path_file.cpp
    devices/host_path_index.cpp
    devices/host_path_listed_switch.cpp
    devices/null_device.cpp
    devices/null_entry.cpp
    devices/null_file.cpp
    devices/startup_trace.cpp
    devices/stfs_container_device.cpp
    devices/stfs_container_entry.cpp
    devices/stfs_container_file.cpp
    lz4_blocks.cpp
    mods.cpp  # port 1950: the mods folder
    opus_decoder.cpp  # rr6-nx (2026-11-21): NAME.opcm, raw PCM as Opus (base port 259)
    opus_pcm.cpp
    read_filter.cpp   # port 630 (nier-nx): an app's filter of the game's file reads
    sfd_hevc.cpp      # rr6-nx (2026-11-21): NAME.hevc[.lz4b], the movies as H.265
    xmo.cpp           # culdcept-nx (2026-11-20) / sasrt-nx (2026-11-21): NAME.xmo / NAME.xmop[.lz4b], XMA as Opus
)
add_library(rex::filesystem ALIAS rexfilesystem)

rex_target_pch(rexfilesystem
    <mutex>
    <rex/math.h>
    <rex/string.h>
    <rex/memory.h>
    <rex/filesystem.h>
    <rex/thread/mutex.h>
    <rex/system/xtypes.h>
    <rex/system/xmemory.h>
)

target_link_libraries(rexfilesystem PUBLIC rexcore)
target_include_directories(rexfilesystem PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_include_directories(rexfilesystem PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/devices)

# rr6-nx (2026-11-11, the user's hybrid; base port 259): lz4_blocks.cpp's block decoders: LZ4 1.10.0 (lib/lz4.c, BSD-2)
# for version-1 .lz4b files and ZXC 0.15.0 (BSD-3; its rapidhash header MIT) for version-2 ones. The same sources as
# the installers' WebAssembly. C sources, built apart from the C++ PCH. ZXC's block API needs no threads (zxc_driver.c,
# the FILE pipeline, is left out) and no runtime dispatch (ZXC_ONLY_DEFAULT: the portable path on x86; on AArch64 NEON
# is ZXC's baseline and is used).
set(_rex_zxc "${PROJECT_SOURCE_DIR}/thirdparty/zxc")
add_library(rexblockcodecs STATIC
    ${_rex_zxc}/src/lib/zxc_common.c
    ${_rex_zxc}/src/lib/zxc_pivco_tables.c
    ${_rex_zxc}/src/lib/zxc_dict.c
    ${_rex_zxc}/src/lib/zxc_dispatch.c
    ${_rex_zxc}/src/lib/zxc_pstream.c
    ${_rex_zxc}/src/lib/zxc_seekable.c
    ${_rex_zxc}/src/lib/zxc_compress.c
    ${_rex_zxc}/src/lib/zxc_decompress.c
    ${_rex_zxc}/src/lib/zxc_huffman.c
    ${PROJECT_SOURCE_DIR}/thirdparty/lz4/lz4.c
)
set_target_properties(rexblockcodecs PROPERTIES C_STANDARD 11)
target_compile_definitions(rexblockcodecs PUBLIC ZXC_STATIC_DEFINE PRIVATE ZXC_ONLY_DEFAULT ZXC_FUNCTION_SUFFIX=_default
    RENUT_ZXC_SMALL)  # port 1923: blocks without dictionaries; a table made by the first context
target_include_directories(rexblockcodecs
    PUBLIC ${_rex_zxc}/include ${PROJECT_SOURCE_DIR}/thirdparty/lz4
    PRIVATE ${_rex_zxc}/src/lib ${_rex_zxc}/src/lib/vendors)
target_link_libraries(rexfilesystem PRIVATE rexblockcodecs)

# Base port 259: libopus (BSD-3) for the Opus re-encodes, one target for both users: rr6-nx's NAME.opcm
# (opus_decoder.cpp, here) and culdcept-nx / sasrt-nx's NAME.xmo / NAME.xmop (src/audio's xmo_opus.cpp). devkitPro's
# portlibs build (switch-libopus) linked in on the Switch; a PC loads one at run time (none: those sounds are silent).
# Port 597 (Theft4-NX U43, 2acd7a2): REX_SWITCH_OPUS ON (the default): switch-libopus is required and linked, as
# before (a toolchain without it stops here). OFF, for a port with no Opus media built where devkitPro has no
# switch-libopus (Theft4-NX's GTA IV): not linked; the Switch takes the PC's run-time load path, which finds nothing
# there, so NAME.opcm / NAME.xmo / NAME.xmop read as silence (a warning here and at the first such file).
option(REX_SWITCH_OPUS "Switch: link devkitPro's switch-libopus (Opus media); OFF: none, such media silent" ON)
add_library(rexopus INTERFACE)
set(REX_CELT_SHORT_ON OFF CACHE INTERNAL "src/audio/celt_short.cpp in front of libopus (port 1681)")
if(REXGLUE_PLATFORM_SWITCH)
    set(_rex_opus_pl "$ENV{DEVKITPRO}/portlibs/switch")
    if(DEFINED DEVKITPRO)
        set(_rex_opus_pl "${DEVKITPRO}/portlibs/switch")
    endif()
    if(REX_SWITCH_OPUS)
        if(NOT EXISTS "${_rex_opus_pl}/lib/libopus.a")
            message(FATAL_ERROR "libopus not found in ${_rex_opus_pl} (devkitPro's switch-libopus; or configure with "
                                "-DREX_SWITCH_OPUS=OFF for a port with no Opus media: such media would be silent)")
        endif()
        target_include_directories(rexopus INTERFACE "${_rex_opus_pl}/include/opus")
        target_link_libraries(rexopus INTERFACE "${_rex_opus_pl}/lib/libopus.a")
        target_compile_definitions(rexopus INTERFACE REX_OPUS_LINKED=1)
        # Port 1681 (host code round 2, 2026-12-27): src/audio/celt_short.cpp decodes the usual packets in place of the library's
        # celt_decode_with_ec, on the library's own structures and with its machine code's very float operations: only in front of the one
        # build of libopus it was held against (tools/tests/opus_bits_test.py). With any other libopus.a the library decodes alone.
        set(_rex_opus_known fc929b9b3794dbb831b21cda9ce3c52c7a77f1ecc4e13baec3fa6deb26550fe3)  # switch-libopus 1.3
        file(SHA256 "${_rex_opus_pl}/lib/libopus.a" _rex_opus_sum)
        # nfsmw-nx (2026-12-29): port 1681 stays out with the rest of the sound's (docs/sync-2082-progress.md): src/audio has no
        # celt_short.cpp here, so the wrap would have nothing behind it.
        if(_rex_opus_sum STREQUAL _rex_opus_known AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../audio/celt_short.cpp")
            set(REX_CELT_SHORT_ON ON CACHE INTERNAL "src/audio/celt_short.cpp in front of libopus (port 1681)")
            target_compile_definitions(rexopus INTERFACE REX_CELT_SHORT=1)
            target_link_options(rexopus INTERFACE "LINKER:--wrap=celt_decode_with_ec")
        else()
            message(STATUS "libopus.a is not the switch-libopus 1.3 that src/audio/celt_short.cpp knows: Opus decoded by the library alone")
        endif()
    else()
        message(WARNING "REX_SWITCH_OPUS is OFF: libopus is not linked, Opus media (.opcm, .xmo, .xmop) reads as silence")
    endif()
endif()
target_link_libraries(rexfilesystem PUBLIC rexopus)
