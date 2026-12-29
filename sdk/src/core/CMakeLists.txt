# rexcore - Core utilities library
# Foundation types, data structures, and threading primitives

add_library(rexcore OBJECT
    arena.cpp
    bit_map.cpp
    bit_stream.cpp
    byte_stream.cpp
    clock.cpp
    cold_sort.cpp
    cvar.cpp
    exception_handler.cpp
    filesystem.cpp
    filesystem_wildcard.cpp
    frame_latency.cpp
    hash.cpp
    logging.cpp
    memory.cpp
    mutex.cpp
    ppc_exact_log.cpp  # renut-ultimate (2026-11-16, port 144): exact_fp_log / fp_origin_log reports (tw2de_nx)
    ppc_estimates.cpp  # renut-ultimate (2026-11-16, port 144): the 360's estimate tables (tw2de_nx, Xenia)
    ring_buffer.cpp
    string_buffer.cpp
    threading.cpp
    timer_queue.cpp
    trail.cpp  # renut-ultimate (port 779): the memory predictor's helper thread
    runahead.cpp  # the redesign table's T14: the run-ahead helper (rex/runahead.h)
    utf8.cpp
    vec128.cpp
)
add_library(rex::core ALIAS rexcore)

if(APPLE)
    # Apple's libc++ still gates std::jthread/std::stop_token behind the
    # experimental-library feature flag. Only timer_queue.cpp uses them, and
    # neither type crosses a header boundary.
    set_source_files_properties(timer_queue.cpp PROPERTIES
        COMPILE_OPTIONS "-fexperimental-library")
endif()

# Platform-specific sources
if(WIN32)
    target_sources(rexcore PRIVATE
        atomic_win.cpp
        clock_win.cpp
        dbg_win.cpp
        dynlib_win.cpp
        exception_handler_win.cpp
        filesystem_win.cpp
        fiber_win32.cpp
        mapped_memory_win.cpp
        math_msvc.cpp
        memory_win.cpp
        platform/console_win.cpp
        platform/env_win.cpp
        seh_win.cpp
        socket_win.cpp
        system_win.cpp
        threading_win.cpp
    )
    target_compile_definitions(rexcore PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
elseif(REXGLUE_PLATFORM_SWITCH)
    # Port 400 (sleeping-dogs-nx's kernel waits on Horizon; OFF): threading_posix_horizon_waits.cpp instead of
    # threading_posix.cpp (its header says what changes). The base's own waits by default.
    option(REX_THREADING_HORIZON_WAITS "Switch: sleeping-dogs-nx's kernel waits (address waits, lock order)" OFF)
    if(REX_THREADING_HORIZON_WAITS)
        set(REX_THREADING_POSIX_SOURCE threading_posix_horizon_waits.cpp)
        message(STATUS "rexcore: REX_THREADING_HORIZON_WAITS ON (threading_posix_horizon_waits.cpp)")
    else()
        set(REX_THREADING_POSIX_SOURCE threading_posix.cpp)
    endif()
    # Nintendo Switch (Horizon, libnx, devkitA64). CMAKE_SYSTEM_NAME is Generic,
    # so neither WIN32 nor UNIX is defined and a branch of its own is needed.
    # Most of the POSIX layer compiles as is on newlib; what Horizon lacks goes
    # into the *_switch.cpp files. The reasons for each are in
    # docs/platform-notes.md.
    target_sources(rexcore PRIVATE
        atomic_posix.cpp
        clock_posix.cpp
        dbg_posix.cpp
        filesystem_posix.cpp          # patched: 64-bit off_t without *64 variants
        platform/console_posix.cpp
        platform/env_posix.cpp
        socket_posix.cpp
        system_posix.cpp
        ${REX_THREADING_POSIX_SOURCE}  # patched: suspension through svcSetThreadActivity (port 400: the waits' choice)
        threading_switch.cpp          # filler: affinity, priority, cpu_set_t, gettid
        dynlib_switch.cpp             # an NRO has no dlopen
        exception_handler_switch.cpp  # a single __libnx_exception_handler
        fiber_switch.cpp              # context switch in assembly, without ucontext
        fixed_ctx_switch.cpp          # the way from host code into the generated code (game-code idea 267)
        quiet_calls_switch.cpp        # shared routines that leave the caller's registers alone (game-code ideas 233, 245)
        guest_memory_switch.cpp       # core: window, mirrors and protection by unmapping
        mem_where_switch.cpp          # renut_mem_where: what a trip to the memory costs, and where things lie (port 1540)
        mapped_memory_switch.cpp      # no file mmap: read into RAM with a cap
        memory_switch.cpp             # rex::memory API on top of the core
        seh_switch.cpp                # SEH interface; faults inside SEH scopes are fatal
        switch_libc_supplement.c      # pread, pwrite and friends: newlib declares them, libnx does not
    )
    if(REXGLUE_SWITCH_LIBRARY_CALLS)  # cmake/rexglue_switch.cmake, which has the link's --wrap for it (port 1489)
        target_sources(rexcore PRIVATE library_calls_switch.cpp   # std::mutex and the clocks in one step each
                                       library_text_switch.cpp)   # one printf and one scanf of each kind (port 1925)
    endif()
elseif(UNIX)
    # Linux and macOS/Darwin share the POSIX sources; Darwin-specific behavior
    # is selected inside them with #if defined(__APPLE__).
    target_sources(rexcore PRIVATE
        atomic_posix.cpp
        clock_posix.cpp
        dbg_posix.cpp
        dynlib_posix.cpp
        exception_handler_posix.cpp
        filesystem_posix.cpp
        fiber_posix.cpp
        mapped_memory_posix.cpp
        memory_posix.cpp
        platform/console_posix.cpp
        platform/env_posix.cpp
        seh_posix.cpp
        socket_posix.cpp
        system_posix.cpp
        threading_posix.cpp
    )
endif()

# Xenos data-format layer (stateless; headers under include/rex/graphics/).
# The GPU emulation consuming it lives in the rexgpu-xenos plugin.
target_sources(rexcore PRIVATE
    ${PROJECT_SOURCE_DIR}/src/graphics/xenos.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/info.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/info_formats.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/extent.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/util.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/conversion.cpp
)

target_include_directories(rexcore PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_include_directories(rexcore PRIVATE
    ${PROJECT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}/thirdparty/cli11/include
)

if(APPLE)
    target_link_libraries(rexcore PRIVATE pthread)
elseif(UNIX)
    target_link_libraries(rexcore PRIVATE pthread rt dl)
endif()

target_link_libraries(rexcore
    PUBLIC
        fmt::fmt
        simde
        tomlplusplus
        spdlog::spdlog
    PRIVATE
        disruptorplus
        utf8cpp
        xxHash::xxhash
)

if(REXGLUE_USE_D3D12)
    target_compile_definitions(rexcore PUBLIC REX_HAS_D3D12=1)
endif()
if(REXGLUE_USE_VULKAN)
    target_compile_definitions(rexcore PUBLIC REX_HAS_VULKAN=1)
endif()
# Port 1491 (host code round, 2026-12-27): a Switch build without the Vulkan driver (REXGLUE_SWITCH_NVK OFF, the
# default) says so to every unit: Renut's renderer on deko3d is its only one, so the choice of renderer and back end is
# a constant there and nothing of the native Vulkan renderer, the emulated Xenos GPU or plume's Vulkan is linked.
if(REXGLUE_PLATFORM_SWITCH AND NOT REXGLUE_SWITCH_NVK)
    target_compile_definitions(rexcore PUBLIC BANJO_SWITCH_NO_VULKAN=1)
endif()

if(REXGLUE_ENABLE_TRACY)
    target_link_libraries(rexcore PUBLIC
        $<$<NOT:$<CONFIG:Release>>:$<TARGET_NAME:TracyClient>>)
    target_compile_definitions(rexcore PUBLIC
        $<$<NOT:$<CONFIG:Release>>:REXGLUE_ENABLE_PROFILING>)
endif()

if(REXGLUE_ENABLE_PERF_COUNTERS)
    target_sources(rexcore PRIVATE perf/counter.cpp)
    target_compile_definitions(rexcore PUBLIC
        $<$<NOT:$<CONFIG:Release>>:REXGLUE_ENABLE_PERF_COUNTERS>)
endif()
