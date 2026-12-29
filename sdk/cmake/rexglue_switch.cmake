#==========================================================
# rexglue_switch.cmake - Nintendo Switch (devkitA64 + libnx)
#
#   rexglue_switch_configure_target(<target> [GPU_PLUGINS ...])
#       what rexglue_configure_target does on Switch
#   rexglue_switch_add_nro(<target> [NAME ..] [AUTHOR ..] [VERSION ..] [ICON ..])
#       packages <target>.nro next to the executable
#
# Requires the switch-devkitA64.cmake toolchain (DEVKITPRO, compiler, specs).
#==========================================================
include_guard(GLOBAL)
# dmc_devil-nx (4858b474): this folder, for patch_nacp_utf8.py (rexglue_switch_add_nro).
set(_REXGLUE_SWITCH_CMAKE_DIR "${CMAKE_CURRENT_LIST_DIR}" CACHE INTERNAL "rexglue switch cmake dir")
# ssasr-nx (2026-11-25; renut-ultimate): nacptool through rexglue_nacp.cmake, with no shell between (a title with "&").
option(REXGLUE_NACP_SCRIPT "nacptool through rexglue_nacp.cmake, no shell (a title with an &)" ON)
# OFF: every std::mutex and clock call is the library's (sdk/src/core/CMakeLists.txt leaves the files out too), and newlib's second
# printf and scanf come back (port 1925).
option(REXGLUE_SWITCH_LIBRARY_CALLS "std::mutex and the C++ clocks in one step each (port 1489, library_calls_switch.cpp)" ON)
option(DMC_NACP_UTF8 "The NRO's title, author and version in UTF-8 (patch_nacp_utf8.py after nacptool)" ON)

# banjo-nx (2026-10-20): the Switch build without the Vulkan driver (the user's request: deko3d only).
# nfsmw-nx (2026-12-01): Mesa's NVK taken out altogether (the user's decision: it is not used any more).
# switch_vulkan_stubs.c stands in for it: every Vulkan entry point the code references returns "not available"
# (VK_ERROR_INITIALIZATION_FAILED, NULL), so the Vulkan renderers (Renut on Vulkan, the emulated Xenos GPU) cannot
# start and the deko3d path is the only one. rex::switch_libs is the libraries every Switch title links.
if(NOT TARGET rex::switch_libs)
    add_library(rexglue_switch_libs INTERFACE)
    add_library(rex::switch_libs ALIAS rexglue_switch_libs)
    target_link_directories(rexglue_switch_libs INTERFACE
        "${DEVKITPRO}/portlibs/switch/lib"
        "${DEVKITPRO}/libnx/lib")
    # Port 1495 (host code round, 2026-12-27): no libzstd. Without NVK nothing here needs devkitPro's (Renut has its own copy,
    # renut_zstd), and with it on the line (port 194: when the switch-zstd portlib is installed) the program took that one.
    # Port 901 (ncaa14-nx, 2026-12-08): libz the same way (only with the switch-zlib portlib): without NVK nothing links
    # zlib, and a devkitPro without switch-zlib stopped the link at "cannot find -lz". With the portlib it is linked as
    # before; without it, a link that really needed zlib says "undefined reference" instead of "-lz".
    if(EXISTS "${DEVKITPRO}/portlibs/switch/lib/libz.a")
        target_link_libraries(rexglue_switch_libs INTERFACE z)
    endif()
    target_link_libraries(rexglue_switch_libs INTERFACE nx stdc++ m)
    target_link_options(rexglue_switch_libs INTERFACE -pthread)
endif()

# Startup objects every title needs, built here, in the SDK's scope, where C is
# enabled: a title project may declare CXX only, and CMake cannot compile a C
# source added to a target of that directory. Linked as an OBJECT library, the
# objects reach the executable directly, never through an archive:
#   runtime_switch.cpp  libnx startup constants (applet type, heap, exception
#                       stack); they override weak libnx symbols
#   switch_crash_hooks.c  abort()/exit() reports and stderr to the SD; abort
#                       must be defined before libc.a is searched
#   switch_vulkan_stubs.c  "not available" for every Vulkan entry point (no driver)
if(NOT TARGET rexglue_switch_startup)
    add_library(rexglue_switch_startup OBJECT
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/runtime_switch.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_crash_hooks.c"
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_vulkan_stubs.c"
        # kameo-nx (2026-11-05): the NRO's code on 2 MB blocks.
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_code_blocks.cpp"
        # Port 1018 (sims3-nx): a relaunch, or an exit to the dashboard, through the system.
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_restart.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_perf.cpp"
        # FPS and resolution for the console overlays (SaltyNX) and Reverse-NX reading.
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_saltynx.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_sysclk.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_apm.cpp")
    # switch_perf.cpp registers every thread (the profiler needs their handles)
    # by wrapping libnx's threadCreate/threadClose, which pthread goes through.
    # It also counts the libnx calls that cost IPC or walk memory (fences,
    # submissions, NvMap, GPU addresses and mappings, armDCacheClean, the window
    # queue and svcSleepThread) and the time the calling threads spend inside.
    # banjo-nx (2026-10-27): svcSetThreadCoreMask, to keep the game threads off the system core when the process
    # is granted four cores (threading_switch.cpp, banjo_system_core).
    target_link_options(rexglue_switch_startup INTERFACE
        "LINKER:--wrap=threadCreate,--wrap=threadClose"
        "LINKER:--wrap=nvFenceWait,--wrap=nvGpuChannelKickoff,--wrap=nvMapCreate"
        # Port 1280 (nfsmw-nx): how many NvMaps are alive (switch_perf.cpp).
        "LINKER:--wrap=nvMapClose"
        "LINKER:--wrap=nvAddressSpaceAllocFixed,--wrap=nvioctlNvhostAsGpu_MapBufferEx"
        "LINKER:--wrap=armDCacheClean,--wrap=nwindowQueueBuffer,--wrap=bqDequeueBuffer"
        # renut-ultimate (2026-11-16, port 145): async present (switch_perf.cpp, banjo_async_present).
        "LINKER:--wrap=nwindowDequeueBuffer"
        "LINKER:--wrap=svcSleepThread,--wrap=svcSetThreadCoreMask"
        # blur-nx (2026-11-23, the boot crash): deko3d's aborts write rex_crash.log and leave a record on the stack
        # (switch_perf.cpp, __wrap_diagAbortWithResult).
        "LINKER:--wrap=diagAbortWithResult")
    if(REXGLUE_SWITCH_LIBRARY_CALLS)  # port 1489: std::mutex in one step (sdk/src/core/library_calls_switch.cpp)
        target_link_options(rexglue_switch_startup INTERFACE
            "LINKER:--wrap=pthread_mutex_lock,--wrap=pthread_mutex_unlock,--wrap=pthread_mutex_trylock"
            "LINKER:--wrap=pthread_cond_signal,--wrap=pthread_cond_broadcast"  # port 1698: a notify with nobody waiting
            "LINKER:--wrap=pthread_cond_wait"  # port 1699: a wait in one step
            "LINKER:--wrap=eventWait"  # port 1698: a wait for one event (libnx's own callers too)
            # Port 1925: newlib's second printf and scanf (without floating point) and its wide strftime: library_text_switch.cpp.
            "LINKER:--wrap=_svfiprintf_r,--wrap=_vfiprintf_r,--wrap=__ssvfiscanf_r,--wrap=__svfiscanf_r,--wrap=wcsftime")
    endif()
endif()

function(rexglue_switch_configure_target target_name)
    cmake_parse_arguments(ARG "" "" "GPU_PLUGINS" ${ARGN})

    target_sources(${target_name} PRIVATE
        ${REXGLUE_SHARE_DIR}/windowed_app_main_switch.cpp
        ${REXGLUE_SHARE_DIR}/rex_app.cpp)
    target_link_libraries(${target_name} PRIVATE rexglue_switch_startup)

    target_compile_definitions(${target_name} PRIVATE
        REXGLUE_BUILD_CONFIG="$<CONFIG>")
    # The SDK headers the title includes use C++23 (std::byteswap in rex/types.h).
    target_compile_features(${target_name} PRIVATE cxx_std_23)

    # Every object of the runtime and of the GPU plugin goes into the title, as
    # the object files of the SDL build would. From an archive the linker only
    # pulls members that resolve an undefined symbol, and several do nothing
    # but override a weak libnx symbol (__libnx_exception_handler, which the
    # guest memory needs), register themselves from a static constructor
    # (cvars, kernel exports) or serve the plugin entry point.
    set(_whole "$<TARGET_FILE:rexruntime>")
    set(_libs rexruntime)
    foreach(_plugin IN LISTS ARG_GPU_PLUGINS)
        if(NOT TARGET rexgpu-${_plugin})
            message(FATAL_ERROR
                "rexglue_switch_configure_target: unknown GPU plugin '${_plugin}' "
                "(no target rexgpu-${_plugin})")
        endif()
        list(APPEND _whole "$<TARGET_FILE:rexgpu-${_plugin}>")
        list(APPEND _libs rexgpu-${_plugin})
    endforeach()
    string(JOIN "," _whole_csv ${_whole})
    target_link_options(${target_name} PRIVATE
        "LINKER:--whole-archive,${_whole_csv},--no-whole-archive")
    set_property(TARGET ${target_name} APPEND PROPERTY LINK_DEPENDS ${_whole})
    # Still linked normally, for the build order and their own dependencies
    # (glslang, FFmpeg, ...), which stay regular archives.
    target_link_libraries(${target_name} PRIVATE ${_libs} rex::switch_libs)

    # rex_app.cpp includes imgui.h. rexruntime links imgui privately, so its
    # include path does not reach the title; take the path alone, since imgui's
    # objects are already inside rexruntime.
    target_include_directories(${target_name} PRIVATE
        $<TARGET_PROPERTY:imgui,INTERFACE_INCLUDE_DIRECTORIES>)
endfunction()

#----------------------------------------------------------
# street12-nx (2026-11-28; the original Street12-NX's SDK, nx-mod/rexglue-sdk-nx's rexglue_switch_link_module, adapted
# to the base's static module registry of port 334): a game's other guest modules (a manifest's [[modules]]) in the
# NRO. Elsewhere each is a shared library that kernel_state.cpp loads by name and enters through ReXModule_Register and
# ReXModule_GetImageInfo; an NRO has no dlopen and every module exports those same two names, so each module (a static
# archive here: REXGLUE_MODULE_LIBRARY_TYPE) is:
#   1. merged into one relocatable object with ld -r --force-group-allocation (COMDAT groups resolved inside the module,
#      or the final link could keep another copy of a group whose symbols step 2 made local);
#   2. given local hidden symbols by objcopy --localize-hidden (modules build with hidden visibility), so modules and
#      the title cannot clash on sub_* or helper names, and its two entry points renamed after the module;
#   3. registered under its library name by a generated source (RexSwitchRegisterStaticModule, sdk/src/core/
#      dynlib_switch.cpp), so DynamicLibrary::Load finds it as on the PC.
# A hook of a function in such a module must be compiled into the module's own target (its symbols are local after 2).
#----------------------------------------------------------
# Port 691: REXGLUE_SWITCH_LINK_MODULES (ON) is the switch. OFF: the modules stay SHARED libraries and nothing here runs, as
# before (an NRO cannot load them: a game with a second module needs this ON). A game without other modules: no effect.
# renut-ultimate (2026-12-10, the merge of port 691): OFF by default, the base's rule for what can break another game:
# a game that links its own modules (dmc_devil-nx) would link them twice with it ON. A game with a second module turns
# it ON in its own CMake call (Street12-NX does).
option(REXGLUE_SWITCH_LINK_MODULES "A game's other guest modules are linked into the NRO (ld -r, local symbols, registered by name)" OFF)
if(REXGLUE_SWITCH_LINK_MODULES)
    set(REXGLUE_MODULE_LIBRARY_TYPE STATIC CACHE STRING "Library type of a game's other guest modules (the Switch: STATIC, linked into the NRO)")
endif()
function(rexglue_switch_link_module target_name)
    if(NOT REXGLUE_SWITCH_LINK_MODULES)
        return()
    endif()
    cmake_parse_arguments(ARG "" "HOST" "" ${ARGN})
    if(NOT ARG_HOST)
        message(FATAL_ERROR "rexglue_switch_link_module: ${target_name} needs HOST (the title target)")
    endif()
    find_program(REXGLUE_SWITCH_LD aarch64-none-elf-ld HINTS "${DEVKITPRO}/devkitA64/bin" NO_DEFAULT_PATH REQUIRED)
    find_program(REXGLUE_SWITCH_OBJCOPY aarch64-none-elf-objcopy HINTS "${DEVKITPRO}/devkitA64/bin" NO_DEFAULT_PATH
                 REQUIRED)
    string(MAKE_C_IDENTIFIER "${target_name}" _id)
    set(_dir "${CMAKE_CURRENT_BINARY_DIR}/rexglue_modules")
    set(_merged "${_dir}/${target_name}.merged.o")
    set(_object "${_dir}/${target_name}.o")
    set(_register "${_dir}/${target_name}_register.cpp")
    file(MAKE_DIRECTORY "${_dir}")
    add_custom_command(OUTPUT "${_object}"
        COMMAND "${REXGLUE_SWITCH_LD}" -r --force-group-allocation
            --whole-archive "$<TARGET_FILE:${target_name}>" --no-whole-archive -o "${_merged}"
        COMMAND "${REXGLUE_SWITCH_OBJCOPY}" --localize-hidden
            --redefine-sym "ReXModule_Register=ReXModule_Register_${_id}"
            --redefine-sym "ReXModule_GetImageInfo=ReXModule_GetImageInfo_${_id}"
            "${_merged}" "${_object}"
        DEPENDS ${target_name}
        COMMENT "Linking guest module ${target_name} into the NRO"
        VERBATIM)
    file(CONFIGURE OUTPUT "${_register}" @ONLY CONTENT [=[
// Generated by rexglue_switch_link_module (sdk/cmake/rexglue_switch.cmake): guest module @target_name@, linked into the
// NRO. Its two entry points were renamed by objcopy; only their addresses are taken here.
extern "C" void ReXModule_Register_@_id@();
extern "C" void ReXModule_GetImageInfo_@_id@();
extern "C" void RexSwitchRegisterStaticModule(const char* name, void* register_fn, void* image_info_fn);
namespace {
const bool kRegistered = (RexSwitchRegisterStaticModule("@target_name@",
                                                        reinterpret_cast<void*>(&ReXModule_Register_@_id@),
                                                        reinterpret_cast<void*>(&ReXModule_GetImageInfo_@_id@)),
                          true);
}  // namespace
]=])
    set_source_files_properties("${_object}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    # The title may be declared after its modules (dll_targets.cmake is included first).
    cmake_language(EVAL CODE
        "cmake_language(DEFER CALL target_sources ${ARG_HOST} PRIVATE \"${_object}\" \"${_register}\")")
endfunction()

function(rexglue_switch_add_nro target_name)
    cmake_parse_arguments(ARG "" "NAME;AUTHOR;VERSION;ICON" "" ${ARGN})
    if(NOT ARG_NAME)
        set(ARG_NAME "${target_name}")
    endif()
    if(NOT ARG_AUTHOR)
        set(ARG_AUTHOR "ReXGlue")
    endif()
    if(NOT ARG_VERSION)
        set(ARG_VERSION "${PROJECT_VERSION}")
        if(NOT ARG_VERSION)
            set(ARG_VERSION "1.0.0")
        endif()
    endif()
    if(NOT ARG_ICON)
        set(ARG_ICON "${DEVKITPRO}/libnx/default_icon.jpg")
    endif()

    find_program(REXGLUE_NACPTOOL nacptool HINTS "${DEVKITPRO}/tools/bin" NO_DEFAULT_PATH REQUIRED)
    find_program(REXGLUE_ELF2NRO elf2nro HINTS "${DEVKITPRO}/tools/bin" NO_DEFAULT_PATH REQUIRED)

    # Changing the icon must re-run packaging even when executable sources are unchanged.
    set_property(TARGET ${target_name} APPEND PROPERTY LINK_DEPENDS "${ARG_ICON}")
    set(_dir "$<TARGET_FILE_DIR:${target_name}>")
    # dmc_devil-nx (4858b474): nacptool.exe gets its arguments in the Windows ANSI code page, so a title or author
    # outside ASCII (the port's author name) reached the NACP as other bytes. The three strings go to a UTF-8 file here and
    # patch_nacp_utf8.py writes them after nacptool; ASCII strings leave nacptool's file as it is. DMC_NACP_UTF8 OFF, or
    # no Python: nacptool's bytes alone, as before.
    set(_nacp_patch_cmd)
    if(DMC_NACP_UTF8)
        set(_nacp_meta "${CMAKE_CURRENT_BINARY_DIR}/${target_name}_nacp_meta.txt")
        file(WRITE "${_nacp_meta}" "${ARG_NAME}\n${ARG_AUTHOR}\n${ARG_VERSION}\n")
        set(_nacp_py "${Python3_EXECUTABLE}")
        if(NOT _nacp_py)
            find_package(Python3 COMPONENTS Interpreter QUIET)
            set(_nacp_py "${Python3_EXECUTABLE}")
        endif()
        if(_nacp_py)
            set(_nacp_patch_cmd COMMAND "${_nacp_py}" -I "${_REXGLUE_SWITCH_CMAKE_DIR}/patch_nacp_utf8.py"
                "${_dir}/${target_name}.nacp" "${_nacp_meta}")
        else()
            message(STATUS "rexglue: no Python found: ${target_name}.nacp keeps nacptool's bytes (DMC_NACP_UTF8)")
        endif()
    endif()
    # ssasr-nx (2026-11-25): nacptool through rexglue_nacp.cmake (no shell), the title's "&" as __AMP__: cmd.exe split
    # "Sonic & SEGA All-Stars Racing" at the "&" in the POST_BUILD line. renut-ultimate: REXGLUE_NACP_SCRIPT OFF, the
    # direct call as before (the same nacptool arguments for a title without "&").
    if(REXGLUE_NACP_SCRIPT)
        string(REPLACE "&" "__AMP__" _nacp_name "${ARG_NAME}")
        set(_nacp_create_cmd COMMAND "${CMAKE_COMMAND}" "-DNACPTOOL=${REXGLUE_NACPTOOL}" "-DNAME=${_nacp_name}"
            "-DAUTHOR=${ARG_AUTHOR}" "-DVERSION=${ARG_VERSION}" "-DOUT=${_dir}/${target_name}.nacp"
            -P "${_REXGLUE_SWITCH_CMAKE_DIR}/rexglue_nacp.cmake")
    else()
        set(_nacp_create_cmd COMMAND "${REXGLUE_NACPTOOL}" --create "${ARG_NAME}" "${ARG_AUTHOR}" "${ARG_VERSION}"
            "${_dir}/${target_name}.nacp")
    endif()
    add_custom_command(TARGET ${target_name} POST_BUILD
        ${_nacp_create_cmd}
        ${_nacp_patch_cmd}
        COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:${target_name}>"
            "${_dir}/${target_name}.stripped.elf"
        COMMAND "${CMAKE_STRIP}" --strip-all "${_dir}/${target_name}.stripped.elf"
        COMMAND "${REXGLUE_ELF2NRO}" "${_dir}/${target_name}.stripped.elf"
            "${_dir}/${target_name}.nro" "--nacp=${_dir}/${target_name}.nacp" "--icon=${ARG_ICON}"
        COMMENT "Packaging ${target_name}.nro"
        VERBATIM)
endfunction()
