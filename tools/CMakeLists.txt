# Standalone diagnostics. These link the I/O layer and the log port directly rather than bmoe_core,
# because neither has a llama.cpp dependency (only stdlib + OS headers) — so a tool builds in seconds
# and can be cross-compiled for a device without building the engine at all.
# The platform I/O layer is split across the pio_*.cpp files (pio_internal.h holds their shared header
# block); the tool compiles every one of them, as core does.
set(_bmoe_tools_pio_sources
    ${CMAKE_SOURCE_DIR}/core/src/io/pio_cgroup.cpp
    ${CMAKE_SOURCE_DIR}/core/src/io/pio_file.cpp
    ${CMAKE_SOURCE_DIR}/core/src/io/pio_lock.cpp
    ${CMAKE_SOURCE_DIR}/core/src/io/pio_memory.cpp
    ${CMAKE_SOURCE_DIR}/core/src/io/pio_process.cpp
    ${CMAKE_SOURCE_DIR}/core/src/io/pio_vm.cpp)
add_executable(bmoe-iobench
    iobench.cpp
    ${CMAKE_SOURCE_DIR}/core/src/io/file_reader.cpp
    ${_bmoe_tools_pio_sources}
    ${CMAKE_SOURCE_DIR}/core/src/log.cpp
)
target_include_directories(bmoe-iobench PRIVATE ${CMAKE_SOURCE_DIR}/core/src/io ${CMAKE_SOURCE_DIR}/core/include)
target_compile_features(bmoe-iobench PRIVATE cxx_std_17)
find_package(Threads REQUIRED)
target_link_libraries(bmoe-iobench PRIVATE Threads::Threads ${CMAKE_DL_LIBS})

# Memory-side counterpart: bandwidth of the allocations the dense weights can live in. It links
# nothing at all beyond the stdlib — the question is about the allocator and the memory it returns,
# not about any bmoe code — so it also builds on the host, where the `anon` row still runs and the
# `ahwb` row reports itself unavailable.
add_executable(bmoe-membench membench.cpp)
target_compile_features(bmoe-membench PRIVATE cxx_std_17)
target_link_libraries(bmoe-membench PRIVATE Threads::Threads)
if(ANDROID)
    # AHardwareBuffer_* live in libandroid.so.
    target_link_libraries(bmoe-membench PRIVATE android)
    # Bound weakly and used behind a check of the device's API level, as in core/CMakeLists.txt. A
    # source property holds only in the directory that sets it, so this one sets it for its own
    # compile of the platform I/O files too.
    set_property(SOURCE membench.cpp ${_bmoe_tools_pio_sources} APPEND
                 PROPERTY COMPILE_DEFINITIONS __ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__)
    set_property(SOURCE membench.cpp ${_bmoe_tools_pio_sources} APPEND
                 PROPERTY COMPILE_OPTIONS -Werror=unguarded-availability)
endif()

# The planner's bench: record everything `--auto` measured on a machine as a text file, and plan
# again from such a file anywhere, with no model and no device (docs/plan-records.md). A developer's
# instrument: it is not installed and no release carries it. Unlike the two above it is the engine
# itself that it drives, so it needs llama.cpp.
if(BMOE_HAVE_LLAMA)
    add_executable(bmoe-planlab planlab/main.cpp planlab/plan_record.cpp planlab/env_probe.cpp
                                planlab/simulate.cpp planlab/sim_device.cpp planlab/sim_speed.cpp planlab/sim_parts.cpp planlab/serve.cpp)
    target_link_libraries(bmoe-planlab PRIVATE bmoe_core llama ggml)
    # The simulated device implements ggml's backend interface, which ggml keeps in its own sources
    # (ggml-backend-impl.h): a developer tool's dependency, never the engine's (sim_device.h).
    target_include_directories(bmoe-planlab PRIVATE ${CMAKE_SOURCE_DIR}/third_party/llama.cpp/ggml/src)
endif()
