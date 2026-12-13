# bmoe_core — the streaming engine.
#
# Pure-policy sources (config validation, the expert layout read from tensor shapes, tensor naming, the n-gram draft
# matcher, the hardware planner, decide()'s policy) build with no native dependency. The streaming
# adapters compile only when llama.cpp is present, because they include its public headers
# (llama.h, ggml.h, gguf.h).

add_library(bmoe_core STATIC
    src/config.cpp
    src/params.cpp
    src/params_json.cpp
    src/params_rows_lossy.cpp
    src/params_rows_model.cpp
    src/params_rows_prefill.cpp
    src/params_rows_streaming.cpp
    src/log.cpp
    src/moe/expert_layout.cpp
    src/moe/tensor_names.cpp
    src/engine/ngram_draft.cpp
    src/plan/plan.cpp
    src/plan/allocate.cpp
    src/plan/planner.cpp
    src/plan/planning.cpp
    src/plan/cost_model.cpp
    src/plan/rule_device_tier.cpp
    src/plan/rule_expert_staging.cpp
    src/plan/rule_layers_home.cpp
    src/plan/rule_residency.cpp
    src/plan/rule_graph_width.cpp
    src/plan/rule_shared_device.cpp
    src/plan/rule_devices.cpp
    src/plan/rule_ledger.cpp
    src/plan/rule_prefill.cpp
    src/plan/rule_cache.cpp
    src/plan/rule_cache_warm.cpp
    src/plan/rule_io_runtime.cpp
    src/plan/rule_threads.cpp
    src/plan/rule_draft_home.cpp
    src/plan/rule_spec.cpp
    src/plan/backend_choice.cpp
    src/plan/routing.cpp
    src/plan/serving_side.cpp
    src/engine/logits.cpp
    src/engine/logit_agreement.cpp
    src/engine/cache_brake.cpp
    src/engine/context_fallback.cpp
    src/engine/knob_trial.cpp
    src/plan/measured_knobs.cpp
    src/plan/model_records.cpp
    src/io/memory_settle.cpp
    src/engine/decide/prompt_split.cpp
    src/engine/decide/choice_scorer.cpp
    src/engine/decide/prefix_cache.cpp
    src/engine/decide/decider.cpp
)

target_include_directories(bmoe_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(bmoe_core PUBLIC cxx_std_17)

# One source of truth for the version: the CMake project version reaches the code only here.
target_compile_definitions(bmoe_core PUBLIC BMOE_VERSION="${PROJECT_VERSION}")

if(BMOE_HAVE_LLAMA)
    target_sources(bmoe_core PRIVATE
        src/io/pio_cgroup.cpp
        src/io/pio_file.cpp
        src/io/pio_lock.cpp
        src/io/pio_memory.cpp
        src/io/pio_process.cpp
        src/io/pio_vm.cpp
        src/io/file_reader.cpp
        src/io/mapping_release.cpp
        src/io/parallel_copy.cpp
        src/moe/dense_weights.cpp
        src/moe/row_stream.cpp
        src/moe/gguf_offsets.cpp
        src/moe/cache_fill.cpp
        src/plan/hardware_probe.cpp
        src/plan/headroom_probe.cpp
        src/plan/bandwidth_probe.cpp
        src/plan/layer_probe.cpp
        src/plan/gate_probe.cpp
        src/plan/device_probe.cpp
        src/plan/isolated_probe.cpp
        src/plan/storage_probe.cpp
        src/plan/placement_probe.cpp
        src/plan/model_probe.cpp
        src/plan/auto_plan.cpp
        src/moe/discardable_entries.cpp
        src/moe/expert_stream_source.cpp
        src/moe/expert_stream_io.cpp
        src/moe/expert_stream_spec.cpp
        src/moe/expert_cache.cpp
        src/moe/gate_gemv.cpp
        src/moe/router_hook.cpp
        src/moe/router_drop.cpp
        src/moe/router_predict.cpp
        src/moe/router_route_ahead.cpp
        src/moe/router_trace.cpp
        src/moe/decide_probe.cpp
        src/moe/device_arena.cpp
        src/engine/session.cpp
        src/engine/session_bind.cpp
        src/engine/session_contexts.cpp
        src/engine/session_device.cpp
        src/engine/session_eval.cpp
        src/engine/session_load.cpp
        src/engine/session_open.cpp
        src/engine/session_trials.cpp
        src/engine/session_turn.cpp
        src/engine/turn_decode.cpp
        src/engine/turn_prompt.cpp
        src/engine/context_checkpoints.cpp
        src/engine/draft_driver.cpp
        src/engine/prompt_stream.cpp
        src/engine/media_input.cpp
        src/engine/lora_adapter.cpp
        src/engine/image_probe.cpp
        src/engine/llama_log.cpp
        src/engine/device_answer.cpp
        src/engine/prefill_device.cpp
        src/engine/prefill_path.cpp
        src/engine/compute_reservation.cpp
        src/engine/decide/llama_backend.cpp
        src/engine/chat_parse.cpp
        src/engine/chat_messages.cpp
        src/engine/thinking_control.cpp
        src/engine/runtime.cpp
        src/metrics/csv_metrics_sink.cpp
        src/metrics/memory_snapshot.cpp
        src/metrics/route_trace_sink.cpp
        src/metrics/decode_trace_sink.cpp
    )
    # `llama` is the stable public API the streaming seam uses. `llama-common` (llama.cpp's
    # `common` utils) supplies chat templates/parsing, speculative decoding and template-generated
    # grammars; it is not a stable API. It propagates the common/ and vendor/ includes.
    # `mtmd` (llama.cpp's tools/mtmd) is the multimodal projector library: it reads an mmproj file
    # and encodes images into the embeddings the model decodes (media_input.cpp). Public API of the
    # tool, built standalone through upstream's own LLAMA_BUILD_MTMD hook; not patched.
    target_link_libraries(bmoe_core PUBLIC llama llama-common mtmd)
    # The image header probe (image_probe.cpp) reads with the same stb_image the library decodes with.
    target_link_libraries(bmoe_core PRIVATE vendor::stb)
    target_compile_definitions(bmoe_core PUBLIC BMOE_HAVE_LLAMA=1)
    find_package(Threads REQUIRED)
    target_link_libraries(bmoe_core PUBLIC Threads::Threads)

    # The native memory-topology answers (memory_topology.h): one source per API, compiled where the
    # backend is, and nothing linked for them - OpenCL is read through the library its backend loaded.
    target_sources(bmoe_core PRIVATE src/plan/native_memory_probe.cpp)
    if(GGML_OPENCL)
        find_path(BMOE_OPENCL_INCLUDE CL/cl.h HINTS ${OpenCL_INCLUDE_DIR} ${OpenCL_INCLUDE_DIRS})
        if(BMOE_OPENCL_INCLUDE)
            target_sources(bmoe_core PRIVATE src/plan/opencl_memory_probe.cpp)
            target_include_directories(bmoe_core PRIVATE ${BMOE_OPENCL_INCLUDE})
            target_compile_definitions(bmoe_core PRIVATE BMOE_HAVE_OPENCL_MEMORY_PROBE=1)
            if(NOT WIN32)
                target_link_libraries(bmoe_core PRIVATE ${CMAKE_DL_LIBS})
            endif()
        else()
            message(STATUS "bmoe: OpenCL headers not found; the OpenCL memory-topology answer is left out")
        endif()
    endif()

    # Vulkan's device-local heaps (memory_topology.h): read through the loader the backend loaded, with
    # the headers the backend itself was built against; nothing is linked for it.
    if(GGML_VULKAN)
        find_path(BMOE_VULKAN_INCLUDE vulkan/vulkan.h HINTS ${Vulkan_INCLUDE_DIR} ${Vulkan_INCLUDE_DIRS})
        if(BMOE_VULKAN_INCLUDE)
            target_sources(bmoe_core PRIVATE src/plan/vulkan_memory_probe.cpp)
            target_include_directories(bmoe_core PRIVATE ${BMOE_VULKAN_INCLUDE})
            target_compile_definitions(bmoe_core PRIVATE BMOE_HAVE_VULKAN_MEMORY_PROBE=1)
            if(NOT WIN32)
                target_link_libraries(bmoe_core PRIVATE ${CMAKE_DL_LIBS})
            endif()
        else()
            message(STATUS "bmoe: Vulkan headers not found; the Vulkan device-local memory answer is left out")
        endif()
    endif()

    if(APPLE AND GGML_METAL)
        target_sources(bmoe_core PRIVATE src/plan/metal_memory_probe.mm)
        set_source_files_properties(src/plan/metal_memory_probe.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        target_compile_definitions(bmoe_core PRIVATE BMOE_HAVE_METAL_MEMORY_PROBE=1)
        target_link_libraries(bmoe_core PUBLIC "-framework Metal" "-framework Foundation")
    endif()

    if(ANDROID)
        # libandroid carries AHardwareBuffer_*, Android's reclaim-exempt allocation behind
        # `--dense-weights pinned` (pio::pinned_alloc; Darwin's needs no extra library).
        target_link_libraries(bmoe_core PUBLIC android)
        # The API is 26 and up. A build for an older minimum (Termux's toolchain targets 24, where the
        # header marks the calls unavailable) binds it weakly, and pio_lock.cpp asks the device in one
        # place before any use. The error turns a call without that check into a build failure instead
        # of a crash on an older device. At a minimum of 26 or more neither changes anything. Every
        # platform_io file gets both: they share one header block (pio_internal.h).
        set(_bmoe_pio_sources src/io/pio_cgroup.cpp src/io/pio_file.cpp src/io/pio_lock.cpp src/io/pio_memory.cpp
                              src/io/pio_process.cpp src/io/pio_vm.cpp)
        set_property(SOURCE ${_bmoe_pio_sources} APPEND PROPERTY COMPILE_DEFINITIONS
                     __ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__)
        set_property(SOURCE ${_bmoe_pio_sources} APPEND PROPERTY COMPILE_OPTIONS -Werror=unguarded-availability)
    endif()
    if(WIN32)
        # QueryWorkingSetEx, behind the dense residency sensor (pio::vm_resident_sample). Newer SDKs
        # resolve it from kernel32; the import library covers the ones that do not.
        target_link_libraries(bmoe_core PUBLIC psapi)
    endif()

    # Intra-layer I/O–compute overlap needs the fork's expert-ready hook in the CPU backend. It is
    # not detected here: the engine asks the CPU backend's registry for it at run time
    # (`ggml_backend_reg_get_proc_address`), which is what lets the backend be a module loaded
    # from beside the executable, and lets a build on stock upstream run with overlap refused
    # rather than fail to link. See bmoe/probe.h (expert_ready_hook_available) and docs/seam.md.
endif()
