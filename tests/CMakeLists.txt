# Byte-identity gates. The tiny synthetic models are generated at test time by
# scripts/make-tiny-moe.py (requires python3 with the gguf package); if it is
# unavailable the tests are skipped rather than failing the build. One model per expert
# layout the streamer supports: qwen3moe (split gate/up/down), gemma4 (fused gate_up) and
# nemotron_h_moe (gate-less up/down).

add_executable(bmoe_moe_gates moe_gates.cpp)
target_link_libraries(bmoe_moe_gates PRIVATE bmoe_core)
# G16 probes the loopback rpc-server port before registering it.
if(WIN32)
    target_link_libraries(bmoe_moe_gates PRIVATE ws2_32)
endif()
target_include_directories(bmoe_moe_gates PRIVATE ${CMAKE_SOURCE_DIR}/core/src/moe ${CMAKE_SOURCE_DIR}/core/src/io)

# A real Session::open with the full device confirmation and a page-aware fake mlock allowance.
# The test adapter object supplies the production platform_io symbols, so the static archive's
# copy is not selected; syscall substitutions never reach the production library.
if(UNIX AND NOT ANDROID)
    add_executable(bmoe_startup_pin_fit_test startup_pin_fit_test.cpp startup_pin_platform_io.cpp)
    target_link_libraries(bmoe_startup_pin_fit_test PRIVATE bmoe_core)
    # The same substitution for one syscall, pread: a real session whose expert reads can be refused.
    add_executable(bmoe_expert_read_failure_test expert_read_failure_test.cpp expert_read_failure_platform_io.cpp)
    target_link_libraries(bmoe_expert_read_failure_test PRIVATE bmoe_core)
endif()

add_executable(bmoe_lock_limits_test lock_limits_test.cpp)
target_link_libraries(bmoe_lock_limits_test PRIVATE bmoe_core)
target_include_directories(bmoe_lock_limits_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/io)
add_test(NAME lock_limits COMMAND bmoe_lock_limits_test)

# A release unpacked under a folder whose name is not ASCII (#677): the programs find the backends
# beside themselves through that path. The whole output folder is copied, since the libraries the
# CLI loads sit in it, and the CLI is asked to probe a device that does not exist: it loads the
# backends first, and says so only if it got that far.
if(TARGET bmoe-cli)
    set(BMOE_NON_ASCII_BIN "${CMAKE_BINARY_DIR}/bin-日本語-ünï")
    add_test(NAME non_ascii_install_path_setup
             COMMAND ${CMAKE_COMMAND} -E copy_directory $<TARGET_FILE_DIR:bmoe-cli> "${BMOE_NON_ASCII_BIN}")
    add_test(NAME non_ascii_install_path
             COMMAND "${BMOE_NON_ASCII_BIN}/$<TARGET_FILE_NAME:bmoe-cli>" --probe-device no-such-device)
    add_test(NAME non_ascii_install_path_cleanup
             COMMAND ${CMAKE_COMMAND} -E remove_directory "${BMOE_NON_ASCII_BIN}")
    set_tests_properties(non_ascii_install_path_setup PROPERTIES FIXTURES_SETUP non_ascii_bin)
    set_tests_properties(non_ascii_install_path_cleanup PROPERTIES FIXTURES_CLEANUP non_ascii_bin)
    set_tests_properties(non_ascii_install_path PROPERTIES FIXTURES_REQUIRED non_ascii_bin
                         PASS_REGULAR_EXPRESSION "device not found or would not open")
endif()

# Reasoning-parser wiring regression (issue #49). Needs no model — it drives the extracted
# bmoe::detail::build_parse_params directly — so it runs unconditionally, unlike the gates below.
add_executable(bmoe_chat_parse_test chat_parse_test.cpp)
target_link_libraries(bmoe_chat_parse_test PRIVATE bmoe_core)
target_include_directories(bmoe_chat_parse_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/engine)
target_compile_definitions(bmoe_chat_parse_test PRIVATE
    BMOE_QWEN3_TEMPLATE_PATH="${CMAKE_SOURCE_DIR}/third_party/llama.cpp/models/templates/Qwen3.5-4B.jinja")
add_test(NAME chat_parse COMMAND bmoe_chat_parse_test)

# The backend entry points the engine asks ggml's registries for by name are still in the pinned
# llama.cpp: a renamed one returns null at run time and its feature stops without a word, so a bump
# that renames one fails here (core/src/util/backend_procs.h, tests/llama_contract.cmake).
add_test(NAME llama_contract
         COMMAND ${CMAKE_COMMAND} -DHEADER=${CMAKE_SOURCE_DIR}/core/src/util/backend_procs.h
                 -DGGML_SRC=${CMAKE_SOURCE_DIR}/third_party/llama.cpp/ggml/src -P ${CMAKE_CURRENT_SOURCE_DIR}/llama_contract.cmake)

# Tool calls through the engine's chat types (bmoe/chat.h): tools into a real vendored template, a
# call parsed back out, the template's grammar holding a call to its syntax, and the next prompt
# extending the previous one. Needs no model: the grammar runs over llama.cpp's vendored vocab file.
add_executable(bmoe_chat_messages_test chat_messages_test.cpp)
target_link_libraries(bmoe_chat_messages_test PRIVATE bmoe_core)
target_include_directories(bmoe_chat_messages_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/engine)
target_compile_definitions(bmoe_chat_messages_test PRIVATE
    BMOE_QWEN3_AUTO_TEMPLATE_PATH="${CMAKE_SOURCE_DIR}/third_party/llama.cpp/models/templates/Qwen-Qwen3-0.6B.jinja"
    BMOE_QWEN3_TEMPLATE_PATH="${CMAKE_SOURCE_DIR}/third_party/llama.cpp/models/templates/Qwen3.5-4B.jinja"
    BMOE_QWEN35_VOCAB_PATH="${CMAKE_SOURCE_DIR}/third_party/llama.cpp/models/ggml-vocab-qwen35.gguf")
add_test(NAME chat_messages COMMAND bmoe_chat_messages_test)

# A turn read back as the session reads it, for every template family llama.cpp vendors with its
# vocabulary: the output carries its token ids, which a template's parser may match markers by
# (Gemma 4 in v0.51.0). Needs no model. Run on every submodule bump (docs/seam.md).
add_executable(bmoe_chat_turn_parse_test chat_turn_parse_test.cpp)
target_link_libraries(bmoe_chat_turn_parse_test PRIVATE bmoe_core)
target_include_directories(bmoe_chat_turn_parse_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/engine)
target_compile_definitions(bmoe_chat_turn_parse_test PRIVATE
    BMOE_TEMPLATES_DIR="${CMAKE_SOURCE_DIR}/third_party/llama.cpp/models/templates"
    BMOE_MODELS_DIR="${CMAKE_SOURCE_DIR}/third_party/llama.cpp/models")
add_test(NAME chat_turn_parse COMMAND bmoe_chat_turn_parse_test)

# The prompt stream: a prompt with images as the KV bookkeeping sees it (prefix reuse, positions,
# cuts). Pure data, no model.
add_executable(bmoe_prompt_stream_test prompt_stream_test.cpp)
target_link_libraries(bmoe_prompt_stream_test PRIVATE bmoe_core)
target_include_directories(bmoe_prompt_stream_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/engine)
add_test(NAME prompt_stream COMMAND bmoe_prompt_stream_test)

add_executable(bmoe_backend_sampler_test backend_sampler_test.cpp)
target_link_libraries(bmoe_backend_sampler_test PRIVATE bmoe_core)
target_include_directories(bmoe_backend_sampler_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/engine)
add_test(NAME backend_sampler COMMAND bmoe_backend_sampler_test)

# The whole-model answer check's rules (core/src/engine/device_answer.h): how two computations of a
# model are judged to agree, the graphs the sequence goes through, the configuration a session
# reopens with. Pure policy, no model; the check itself on a loaded model is gate G28.
add_executable(bmoe_device_answer_test device_answer_test.cpp)
target_link_libraries(bmoe_device_answer_test PRIVATE bmoe_core)
target_include_directories(bmoe_device_answer_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/engine)
add_test(NAME device_answer COMMAND bmoe_device_answer_test)

# The real Session path must apply request-local grammar to both token selection sites.
# The drafter source over two fixtures: the tiny MoE and a tiny draft model made for it.
add_executable(bmoe_drafter_session_test drafter_session_test.cpp)
target_link_libraries(bmoe_drafter_session_test PRIVATE bmoe_core)

add_executable(bmoe_lora_session_test lora_session_test.cpp)
target_link_libraries(bmoe_lora_session_test PRIVATE bmoe_core)

add_executable(bmoe_output_constraint_session_test output_constraint_session_test.cpp)
target_link_libraries(bmoe_output_constraint_session_test PRIVATE bmoe_core)
target_include_directories(bmoe_output_constraint_session_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/engine)

# The request that makes a context reserve its compute buffers again (compute_reservation.h): a
# llama.cpp behaviour the prefill device depends on, checked on the tiny model every build.
add_executable(bmoe_compute_reservation_test compute_reservation_test.cpp)
target_link_libraries(bmoe_compute_reservation_test PRIVATE bmoe_core)
target_include_directories(bmoe_compute_reservation_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/engine)

# Thinking-control tests (issue #82). Drives bmoe::detail::probe_think_control and the prefill
# against real vendored templates, so it needs no model and runs unconditionally.
add_executable(bmoe_think_control_test think_control_test.cpp)
target_link_libraries(bmoe_think_control_test PRIVATE bmoe_core)
target_include_directories(bmoe_think_control_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/engine)
set(_tmpl_dir "${CMAKE_SOURCE_DIR}/third_party/llama.cpp/models/templates")
target_compile_definitions(bmoe_think_control_test PRIVATE
    BMOE_TMPL_QWEN3="${_tmpl_dir}/Qwen3.5-4B.jinja"
    BMOE_TMPL_LFM25="${_tmpl_dir}/LFM2.5-8B-A1B.jinja"
    BMOE_TMPL_GPTOSS="${_tmpl_dir}/openai-gpt-oss-120b.jinja"
    BMOE_TMPL_LFM2="${_tmpl_dir}/LFM2-8B-A1B.jinja"
    BMOE_TMPL_LFM25_INSTRUCT="${_tmpl_dir}/LFM2.5-Instruct.jinja"
    BMOE_TMPL_GEMMA4="${_tmpl_dir}/google-gemma-4-31B-it.jinja")
add_test(NAME think_control COMMAND bmoe_think_control_test)

# validate() unit tests (issue #51 + the pre-existing rules). Pure config, no model — runs
# unconditionally, and makes good on config.h's "unit-tested" claim.
add_executable(bmoe_config_test config_test.cpp)
target_link_libraries(bmoe_config_test PRIVATE bmoe_core)
add_test(NAME config_validate COMMAND bmoe_config_test)

# The parameter table (bmoe/params.h): every flag the CLI used to parse by hand must set the same
# field to the same value, and to_args() must read back into the config it came from. Pure policy.
add_executable(bmoe_params_test params_test.cpp)
target_link_libraries(bmoe_params_test PRIVATE bmoe_core)
add_test(NAME params_table COMMAND bmoe_params_test)

# bmoe-cli's own policy: the session's request lines read as JSON, and a bad command line ending
# the run with an exit code rather than inside the parser. No model.
if(TARGET bmoe_cli_lib)
    add_executable(bmoe_cli_test cli_test.cpp)
    target_link_libraries(bmoe_cli_test PRIVATE bmoe_cli_lib)
    add_test(NAME cli_policy COMMAND bmoe_cli_test)
endif()

# bmoe-server's policy: the chat protocol, the turn queue, the settings layers and the JSON edges.
# No HTTP, no session, no model.
if(TARGET bmoe_server_core)
    add_executable(bmoe_server_test server_test.cpp)
    target_link_libraries(bmoe_server_test PRIVATE bmoe_server_core bmoe_frontend)
    target_compile_definitions(bmoe_server_test PRIVATE BMOE_CATALOG_PATH="${CMAKE_SOURCE_DIR}/catalog/models.json"
                                                        BMOE_DEVICES_PATH="${CMAKE_SOURCE_DIR}/catalog/devices.json"
                                                        BMOE_SOURCES_PATH="${CMAKE_SOURCE_DIR}/catalog/sources.json")
    add_test(NAME server_logic COMMAND bmoe_server_test)

    # The desktop app's server side: the signed release feed, backend packs, archives that would
    # leave their folder, the local-only routes, and the modules loaded from the pack folders. No
    # network, no driver; the install case runs the system's tar.
    add_executable(bmoe_feed_test feed_test.cpp)
    target_link_libraries(bmoe_feed_test PRIVATE bmoe_server_core bmoe_monocypher)
    add_test(NAME feed_and_packs COMMAND bmoe_feed_test)

    # What the server keeps for a person to read: the per-token metrics records written from its
    # own events, and the engine log's last lines. No HTTP, no session, no model.
    add_executable(bmoe_metrics_records_test metrics_records_test.cpp)
    target_link_libraries(bmoe_metrics_records_test PRIVATE bmoe_server_core)
    add_test(NAME metrics_records COMMAND bmoe_metrics_records_test)
endif()

# The desktop app's rules (desktop/app_core.h): preferences, server arguments, which pages the
# bridge answers, which file runs as an update. No window, no server.
if(TARGET bmoe_desktop_core)
    add_executable(bmoe_desktop_test desktop_test.cpp)
    target_link_libraries(bmoe_desktop_test PRIVATE bmoe_desktop_core)
    add_test(NAME desktop_rules COMMAND bmoe_desktop_test)
endif()

# The port the server listens on (server/listen_port.h): the fallback past ports in use, the probe
# for a port something answers on, the port file a launcher reads. Real sockets on loopback.
if(TARGET bmoe_server_platform)
    add_executable(bmoe_listen_port_test listen_port_test.cpp)
    target_link_libraries(bmoe_listen_port_test PRIVATE bmoe_server_platform cpp-httplib)
    add_test(NAME listen_port COMMAND bmoe_listen_port_test)
endif()

# bmoe-server's engine host: loads, turns, cancel and unload across threads, and which failures
# close the session, over a scripted session behind the host's seam (server/hosted_session.h).
# No model.
if(TARGET bmoe_server)
    add_executable(bmoe_engine_host_test engine_host_test.cpp)
    target_link_libraries(bmoe_engine_host_test PRIVATE bmoe_server)
    add_test(NAME engine_host COMMAND bmoe_engine_host_test)

    # The agent: its run loop over the engine host with a scripted session (approvals, denials, modes,
    # stop, the round limit, a short context, helpers, tasks), and the rules of its tools and stores.
    # No model, no network.
    add_executable(bmoe_agent_test agent_test.cpp)
    target_link_libraries(bmoe_agent_test PRIVATE bmoe_server)
    # The real client catalog, connected and disconnected in a home of its own.
    target_compile_definitions(bmoe_agent_test PRIVATE BMOE_CATALOG_DIR="${CMAKE_SOURCE_DIR}/catalog")
    add_test(NAME agent COMMAND bmoe_agent_test)

    # The server end to end over HTTP with the engine and the planner scripted (server.h, Embedding):
    # a planned load opened once on the plan as made, and its other side opened when its side does not.
    add_executable(bmoe_server_app_test server_app_test.cpp)
    target_link_libraries(bmoe_server_app_test PRIVATE bmoe_server cpp-httplib)
    add_test(NAME server_app COMMAND bmoe_server_app_test)

    # A server whose compute backend lost its device: it answers the turn, then ends to be started again
    # (k_exit_backend_lost), or stays where it runs inside an app. The engine scripted.
    add_executable(bmoe_backend_lost_server_test backend_lost_server_test.cpp)
    target_link_libraries(bmoe_backend_lost_server_test PRIVATE bmoe_server cpp-httplib)
    add_test(NAME backend_lost_server COMMAND bmoe_backend_lost_server_test)
endif()

# release_file_mappings: on Windows it must find and drop this process's own view + section of a
# file and leave the placeholders in place; on POSIX it must report unsupported and touch nothing.
add_executable(bmoe_mapping_release_test mapping_release_test.cpp)
target_link_libraries(bmoe_mapping_release_test PRIVATE bmoe_core)
target_include_directories(bmoe_mapping_release_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/io)
add_test(NAME mapping_release COMMAND bmoe_mapping_release_test)

# FileReader: a read delivers every byte asked for or fails; a range past the end of the file is
# an error, buffered and direct (#348). A scratch file, no model.
add_executable(bmoe_file_reader_test file_reader_test.cpp)
target_link_libraries(bmoe_file_reader_test PRIVATE bmoe_core)
target_include_directories(bmoe_file_reader_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/io)
add_test(NAME file_reader COMMAND bmoe_file_reader_test)

# self_path: the executable's own file with every link resolved, so a link on PATH (what install.sh
# puts there) still finds the backend modules beside the real file (#605). Starts itself again
# through a link; no model.
add_executable(bmoe_self_path_test self_path_test.cpp)
target_link_libraries(bmoe_self_path_test PRIVATE bmoe_core)
target_include_directories(bmoe_self_path_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/io)
add_test(NAME self_path COMMAND bmoe_self_path_test)

# The llama.cpp log bridge: DEBUG dropped unless asked, CONT following its message, a requested
# cancel's decode errors demoted while it is in flight. Drives the installed callback; no model.
add_executable(bmoe_llama_log_test llama_log_test.cpp)
target_link_libraries(bmoe_llama_log_test PRIVATE bmoe_core)
target_include_directories(bmoe_llama_log_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/engine)
add_test(NAME llama_log COMMAND bmoe_llama_log_test)

# probe_devices against this build's real ggml registry: an accelerator (BLAS, AMX, ...) is left out
# of the profile by its device type, every other device is kept. No model needed.
add_executable(bmoe_device_probe_test device_probe_test.cpp)
target_link_libraries(bmoe_device_probe_test PRIVATE bmoe_core)
# ggml's backend interfaces, for a device that fails its graphs: the test's own, never the engine's.
target_include_directories(bmoe_device_probe_test PRIVATE ${CMAKE_SOURCE_DIR}/third_party/llama.cpp/ggml/src)
add_test(NAME device_probe COMMAND bmoe_device_probe_test)

# Shared geometric check used by DeviceExpertArena::size_slots and probe_device_support (#936, #972).
add_executable(bmoe_expert_slot_layout_test expert_slot_layout_test.cpp)
target_link_libraries(bmoe_expert_slot_layout_test PRIVATE bmoe_core)
target_include_directories(bmoe_expert_slot_layout_test PRIVATE
    ${CMAKE_SOURCE_DIR}/core/src/moe
    ${CMAKE_SOURCE_DIR}/third_party/llama.cpp/ggml/src)
add_test(NAME expert_slot_layout COMMAND bmoe_expert_slot_layout_test)

# probe_bandwidth on the expert formats ggml cannot encode without importance weights (#321): the
# probe quantizes into the model's own type, and those formats used to abort `--auto`. Host only.
add_executable(bmoe_bandwidth_probe_test bandwidth_probe_test.cpp)
target_link_libraries(bmoe_bandwidth_probe_test PRIVATE bmoe_core)
add_test(NAME bandwidth_probe COMMAND bmoe_bandwidth_probe_test)

# How the Hexagon backend lays out a weight written one expert at a time, or read through a view (#904).
# The backend itself needs Qualcomm's SDK and a Snapdragon; its tilers are plain C++ and build here, so a
# bump that adds a format without its slot fails on the host. Not a source MSVC is meant to compile.
if(NOT MSVC)
    find_package(Threads REQUIRED)
    set(_hexagon_dir "${PROJECT_SOURCE_DIR}/third_party/llama.cpp/ggml/src/ggml-hexagon")
    add_executable(bmoe_hexagon_repack_test hexagon_repack_test.cpp "${_hexagon_dir}/htp-repack.cpp")
    # SYSTEM: these are llama.cpp's internal headers, held to its warnings rather than to ours
    target_include_directories(bmoe_hexagon_repack_test SYSTEM PRIVATE "${_hexagon_dir}" "${_hexagon_dir}/..")
    target_link_libraries(bmoe_hexagon_repack_test PRIVATE ggml-base Threads::Threads)
    add_test(NAME hexagon_repack COMMAND bmoe_hexagon_repack_test)
endif()

# The n-gram draft matcher. Pure policy over token ids (no llama.cpp, no model), so the drafting
# decision is covered exhaustively here; what it costs is a bench question, not a test.
add_executable(bmoe_ngram_test ngram_test.cpp)
target_link_libraries(bmoe_ngram_test PRIVATE bmoe_core)
add_test(NAME ngram_draft COMMAND bmoe_ngram_test)

# The interval-union stall clock. Injected timestamps, no wall clock, so overlap/nesting/
# separation and the open-interval snapshot rule are verified exactly (issue #98).
add_executable(bmoe_stall_union_test stall_union_test.cpp)
target_link_libraries(bmoe_stall_union_test PRIVATE bmoe_core)
target_include_directories(bmoe_stall_union_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/moe)
add_test(NAME stall_union COMMAND bmoe_stall_union_test)

# The discardable-cache policy against a fake kernel: which entries are offered and when, what a
# lookup finds after a drop, when a drop is measurable. No platform, no model, no timing.
add_executable(bmoe_discardable_entries_test discardable_entries_test.cpp)
target_link_libraries(bmoe_discardable_entries_test PRIVATE bmoe_core)
target_include_directories(bmoe_discardable_entries_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/moe)
add_test(NAME discardable_entries COMMAND bmoe_discardable_entries_test)

# How llama.cpp's tensor and graph-node names are read, and the fitter's expert-override patterns.
# Pure string rules over the conventions every reader shares, so they run without a model.
add_executable(bmoe_tensor_names_test tensor_names_test.cpp)
target_link_libraries(bmoe_tensor_names_test PRIVATE bmoe_core)
target_include_directories(bmoe_tensor_names_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/moe)
add_test(NAME tensor_names COMMAND bmoe_tensor_names_test)

# Which tensors of a file are its routed experts, from their shapes and the declared expert count:
# every layout the gates run, the companions that share a name but not a rank, and the refusals.
# Pure, so it runs without a model; the gates then prove each layout streams byte-identical.
add_executable(bmoe_expert_layout_test expert_layout_test.cpp)
target_link_libraries(bmoe_expert_layout_test PRIVATE bmoe_core)
add_test(NAME expert_layout COMMAND bmoe_expert_layout_test)

# The CSV `# summary` trailer serialization. Drives the sink directly with a filled RunSummary —
# no model, no llama.cpp — so the emitted key names and units are pinned by a test rather than by
# whatever script last read them. The prefill keys must match BMOE_DONE's, token for token.
add_executable(bmoe_csv_summary_test csv_summary_test.cpp)
target_link_libraries(bmoe_csv_summary_test PRIVATE bmoe_core)
add_test(NAME csv_summary COMMAND bmoe_csv_summary_test)

add_executable(bmoe_csv_memory_test csv_memory_test.cpp)
target_link_libraries(bmoe_csv_memory_test PRIVATE bmoe_core)
target_include_directories(bmoe_csv_memory_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/metrics)
add_test(NAME csv_memory COMMAND bmoe_csv_memory_test)

# The control-group remainder over fake hierarchies; plain files, so it runs on every POSIX host.
if(NOT WIN32)
    add_executable(bmoe_cgroup_memory_test cgroup_memory_test.cpp)
    target_link_libraries(bmoe_cgroup_memory_test PRIVATE bmoe_core)
    target_include_directories(bmoe_cgroup_memory_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/io)
    add_test(NAME cgroup_memory COMMAND bmoe_cgroup_memory_test)
endif()

if(APPLE AND NOT IOS)
    add_executable(bmoe_process_memory_test process_memory_test.cpp process_memory_platform_io.cpp)
    target_include_directories(bmoe_process_memory_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/io)
    target_compile_definitions(bmoe_process_memory_test PRIVATE task_info=bmoe_test_task_info)
    add_test(NAME process_memory COMMAND bmoe_process_memory_test)
endif()

# decide()'s policy (the prompt split, choice checks and scoring, when the prefix state is
# restored, stored or left alone) over a scripted fake backend. No model, no llama.cpp, so it runs
# unconditionally; the same path on a real model is gate G18.
add_executable(bmoe_decide_test decide_test.cpp)
target_link_libraries(bmoe_decide_test PRIVATE bmoe_core)
target_include_directories(bmoe_decide_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/engine/decide)
add_test(NAME decide_policy COMMAND bmoe_decide_test)

find_program(PYTHON3 NAMES python3 python)

if(PYTHON3 AND TARGET bmoe_server AND BMOE_BACKEND_MODULES AND NOT ANDROID AND NOT IOS)
    add_library(bmoe_hung_backend MODULE hung_backend.cpp)
    set_target_properties(bmoe_hung_backend PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fixture")
    add_executable(bmoe_backend_start_server backend_start_server.cpp)
    target_link_libraries(bmoe_backend_start_server PRIVATE bmoe_server)
    bmoe_utf8_process(bmoe_backend_start_server)
    add_test(NAME backend_start COMMAND ${PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/backend_start_test.py
             $<TARGET_FILE:bmoe_backend_start_server> $<TARGET_FILE:bmoe_hung_backend>)
    set_tests_properties(backend_start PROPERTIES TIMEOUT 90)
endif()

# The packs the app installed are the CLI's (installed_packs.h). Not on Windows, whose data folder is a
# known folder no environment entry moves.
if(PYTHON3 AND TARGET bmoe-cli AND BMOE_BACKEND_MODULES AND NOT WIN32 AND NOT ANDROID AND NOT IOS)
    add_test(NAME cli_packs COMMAND ${PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/cli_packs_test.py $<TARGET_FILE:bmoe-cli>)
endif()

# The overlap gates (G4, G5b, S2) need the fork's expert-ready hook, which a module build only finds
# at run time, in the CPU backend it loaded. By default they skip themselves where it is absent, so a
# build on stock upstream still passes its gates; the build whose job is to prove --overlap turns
# this on, and a missing hook is then a failure (CI's host-linux job).
option(BMOE_GATES_REQUIRE_HOOK "The byte-identity gates fail, instead of skipping, where the expert-ready hook is absent" OFF)
set(_gate_args)
if(BMOE_GATES_REQUIRE_HOOK)
    set(_gate_args --require-hook)
endif()

if(PYTHON3)
    # arch → (fixture id, gguf filename). Each gets a generate fixture + a gate run.
    foreach(spec "qwen3moe" "gemma4" "nemotron_h_moe" "inkling2_loop" "hy_v4_flash")
        set(_model "${CMAKE_CURRENT_BINARY_DIR}/tiny-moe-${spec}.gguf")
        set(_fixture "TINY_MOE_MODEL_${spec}")

        add_test(
            NAME moe_make_tiny_model_${spec}
            COMMAND ${PYTHON3} ${CMAKE_SOURCE_DIR}/scripts/make-tiny-moe.py --arch ${spec} --out ${_model}
        )
        set_tests_properties(moe_make_tiny_model_${spec} PROPERTIES FIXTURES_SETUP ${_fixture})

        add_test(NAME moe_gates_${spec} COMMAND bmoe_moe_gates ${_model} ${_gate_args})
        set_tests_properties(moe_gates_${spec} PROPERTIES FIXTURES_REQUIRED ${_fixture})

        # A LoRA adapter for the same model, and the session that applies it. The first layout's adapter
        # stands in for "another model's" on the ones after it.
        set(_lora "${CMAKE_CURRENT_BINARY_DIR}/tiny-lora-${spec}.gguf")
        add_test(
            NAME moe_make_tiny_lora_${spec}
            COMMAND ${PYTHON3} ${CMAKE_SOURCE_DIR}/scripts/make-tiny-lora.py --model ${_model} --out ${_lora}
        )
        set_tests_properties(moe_make_tiny_lora_${spec} PROPERTIES
                             FIXTURES_REQUIRED ${_fixture} FIXTURES_SETUP TINY_MOE_LORA_${spec})
        add_test(NAME lora_session_${spec} COMMAND bmoe_lora_session_test ${_model} ${_lora} ${_other_lora})
        set_tests_properties(lora_session_${spec} PROPERTIES
                             FIXTURES_REQUIRED "${_fixture};TINY_MOE_LORA_${spec};${_other_lora_fixture}")
        if(NOT _other_lora)
            set(_other_lora ${_lora})
            set(_other_lora_fixture "TINY_MOE_LORA_${spec}")
        endif()
    endforeach()

    # The benchmark a person runs and pastes (scripts/bench-report.py), on every system the tests run on.
    if(TARGET bmoe-cli AND TARGET bmoe-server)
        add_test(NAME bench_report COMMAND ${PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/bench_report_test.py
                 $<TARGET_FILE:bmoe-cli> $<TARGET_FILE:bmoe-server> "${CMAKE_CURRENT_BINARY_DIR}/tiny-moe-qwen3moe.gguf")
        set_tests_properties(bench_report PROPERTIES FIXTURES_REQUIRED TINY_MOE_MODEL_qwen3moe TIMEOUT 300)
    endif()

    # The looped fixture with its experts in NVFP4, a format whose scale is a tensor of its own (#888):
    # layers that run the same experts must find those scales on every path, the device cache's included.
    set(_nvfp4 "${CMAKE_CURRENT_BINARY_DIR}/tiny-moe-inkling2_loop-nvfp4.gguf")
    add_test(
        NAME moe_make_tiny_model_inkling2_loop_nvfp4
        COMMAND ${PYTHON3} ${CMAKE_SOURCE_DIR}/scripts/make-tiny-moe.py --arch inkling2_loop --nvfp4-experts
                --out ${_nvfp4}
    )
    set_tests_properties(moe_make_tiny_model_inkling2_loop_nvfp4 PROPERTIES
                         FIXTURES_SETUP TINY_MOE_MODEL_inkling2_loop_nvfp4)
    add_test(NAME moe_gates_inkling2_loop_nvfp4 COMMAND bmoe_moe_gates ${_nvfp4} ${_gate_args})
    set_tests_properties(moe_gates_inkling2_loop_nvfp4 PROPERTIES
                         FIXTURES_REQUIRED TINY_MOE_MODEL_inkling2_loop_nvfp4)

    add_executable(bmoe_chat_window_test chat_window_test.cpp)
    target_link_libraries(bmoe_chat_window_test PRIVATE bmoe_core)
    foreach(spec "qwen3moe" "nemotron_h_moe")
        add_test(NAME chat_window_${spec} COMMAND bmoe_chat_window_test
                 "${CMAKE_CURRENT_BINARY_DIR}/tiny-moe-${spec}.gguf")
        set_tests_properties(chat_window_${spec} PROPERTIES FIXTURES_REQUIRED TINY_MOE_MODEL_${spec})
    endforeach()

    add_test(NAME output_constraint_session COMMAND bmoe_output_constraint_session_test
             "${CMAKE_CURRENT_BINARY_DIR}/tiny-moe-qwen3moe.gguf")
    set_tests_properties(output_constraint_session PROPERTIES FIXTURES_REQUIRED TINY_MOE_MODEL_qwen3moe)

    if(TARGET bmoe_expert_read_failure_test)
        add_test(NAME expert_read_failure COMMAND bmoe_expert_read_failure_test
                 "${CMAKE_CURRENT_BINARY_DIR}/tiny-moe-qwen3moe.gguf")
        set_tests_properties(expert_read_failure PROPERTIES FIXTURES_REQUIRED TINY_MOE_MODEL_qwen3moe)
    endif()

    add_test(NAME compute_reservation COMMAND bmoe_compute_reservation_test
             "${CMAKE_CURRENT_BINARY_DIR}/tiny-moe-qwen3moe.gguf")
    set_tests_properties(compute_reservation PROPERTIES FIXTURES_REQUIRED TINY_MOE_MODEL_qwen3moe)
    # The real-layer probe's graphs against the layout llama.cpp's own have (#972), on a watched device.
    add_executable(bmoe_layer_probe_test layer_probe_test.cpp)
    target_link_libraries(bmoe_layer_probe_test PRIVATE bmoe_core)
    target_include_directories(bmoe_layer_probe_test PRIVATE
        ${CMAKE_SOURCE_DIR}/core/src/plan
        ${CMAKE_SOURCE_DIR}/third_party/llama.cpp/ggml/src)
    add_test(NAME layer_probe COMMAND bmoe_layer_probe_test "${CMAKE_CURRENT_BINARY_DIR}/tiny-moe-qwen3moe.gguf")
    set_tests_properties(layer_probe PROPERTIES FIXTURES_REQUIRED TINY_MOE_MODEL_qwen3moe)
    # A draft model for the qwen3moe fixture, and the session that drafts with it.
    set(_drafter "${CMAKE_CURRENT_BINARY_DIR}/tiny-moe-drafter.gguf")
    add_test(
        NAME moe_make_tiny_drafter
        COMMAND ${PYTHON3} ${CMAKE_SOURCE_DIR}/scripts/make-tiny-moe.py --arch dflash --out ${_drafter}
    )
    set_tests_properties(moe_make_tiny_drafter PROPERTIES FIXTURES_SETUP TINY_MOE_DRAFTER)
    add_test(NAME drafter_session COMMAND bmoe_drafter_session_test
             "${CMAKE_CURRENT_BINARY_DIR}/tiny-moe-qwen3moe.gguf" ${_drafter})
    set_tests_properties(drafter_session PROPERTIES FIXTURES_REQUIRED "TINY_MOE_MODEL_qwen3moe;TINY_MOE_DRAFTER")

    if(TARGET bmoe_startup_pin_fit_test)
        add_test(NAME startup_pin_fit COMMAND bmoe_startup_pin_fit_test
                 "${CMAKE_CURRENT_BINARY_DIR}/tiny-moe-qwen3moe.gguf")
        set_tests_properties(startup_pin_fit PROPERTIES
                             FIXTURES_REQUIRED TINY_MOE_MODEL_qwen3moe SKIP_RETURN_CODE 77)
    endif()

    # The same qwen3moe fixture, written as a 4-shard split gguf (metadata-only first shard —
    # the layout large models actually ship in, since Hugging Face rejects files above 50 GB).
    # 51 tensors at 20 per shard is deterministic: -00001-of-00004 .. -00004-of-00004. The gate
    # binary gets the FIRST shard, exactly as a user would pass it; the streamer must resolve
    # every expert tensor to its (shard, offset) and produce byte-identical output.
    add_test(
        NAME moe_make_tiny_model_split
        COMMAND ${PYTHON3} ${CMAKE_SOURCE_DIR}/scripts/make-tiny-moe.py --arch qwen3moe
                --split-max-tensors 20 --out "${CMAKE_CURRENT_BINARY_DIR}/tiny-moe-split.gguf"
    )
    set_tests_properties(moe_make_tiny_model_split PROPERTIES FIXTURES_SETUP TINY_MOE_MODEL_split)

    add_test(NAME moe_gates_split
             COMMAND bmoe_moe_gates "${CMAKE_CURRENT_BINARY_DIR}/tiny-moe-split-00001-of-00004.gguf" ${_gate_args})
    set_tests_properties(moe_gates_split PROPERTIES FIXTURES_REQUIRED TINY_MOE_MODEL_split)
else()
    message(WARNING "python3 not found: MoE gates will not run (models cannot be generated)")
endif()

# The hardware planner. Pure policy over synthetic machine profiles — no model, no llama.cpp, no
# device — which is the point: rules meant to hold on hardware we do not own are checked here.
add_executable(bmoe_planner_test planner_test.cpp)
target_link_libraries(bmoe_planner_test PRIVATE bmoe_core)
# The draft model's load parameters (draft_driver.h) follow the plan's draft home.
target_include_directories(bmoe_planner_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/engine)
# The rules' sources, read for the knob keys they ask the request about (pinned_keys_are_params).
target_compile_definitions(bmoe_planner_test PRIVATE BMOE_PLAN_SOURCE_DIR="${CMAKE_SOURCE_DIR}/core/src/plan")
# The planner's tests are one long main() whose locals (hundreds of whole plans) share one stack frame
# on a compiler that does not overlap disjoint scopes: past the 1 MiB a Windows executable gets by
# default it faults on entry, before a line is printed. The size every other platform here gives a
# main thread.
if(MSVC)
    target_link_options(bmoe_planner_test PRIVATE /STACK:8388608)
endif()
add_test(NAME planner COMMAND bmoe_planner_test)

# The routing trace the planner prices the cache from: its LRU replay against scripts/route-replay.py
# on the archived phone traces, the curve, the hottest experts and the text form. Pure policy.
add_executable(bmoe_routing_test routing_test.cpp)
target_link_libraries(bmoe_routing_test PRIVATE bmoe_core)
target_compile_definitions(bmoe_routing_test PRIVATE
    BMOE_ROUTE_TRACE_DIR="${CMAKE_SOURCE_DIR}/docs/bench-data/2026-07-15-route-trace")
add_test(NAME routing COMMAND bmoe_routing_test)

add_executable(bmoe_memory_topology_test memory_topology_test.cpp)
target_link_libraries(bmoe_memory_topology_test PRIVATE bmoe_core)
target_include_directories(bmoe_memory_topology_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/plan)
if(APPLE AND GGML_METAL)
    target_compile_definitions(bmoe_memory_topology_test PRIVATE BMOE_HAVE_METAL_MEMORY_PROBE=1)
endif()
if(GGML_OPENCL AND BMOE_OPENCL_INCLUDE)
    target_compile_definitions(bmoe_memory_topology_test PRIVATE BMOE_HAVE_OPENCL_MEMORY_PROBE=1)
endif()
if(GGML_VULKAN AND BMOE_VULKAN_INCLUDE)
    target_compile_definitions(bmoe_memory_topology_test PRIVATE BMOE_HAVE_VULKAN_MEMORY_PROBE=1)
endif()
add_test(NAME memory_topology COMMAND bmoe_memory_topology_test)

# The cache brake's policy, replayed on measured per-token compute traces.
# The plan's reading of available memory, taken once it stops rising: scripted readings, no clock.
add_executable(bmoe_memory_settle_test memory_settle_test.cpp)
target_link_libraries(bmoe_memory_settle_test PRIVATE bmoe_core)
target_include_directories(bmoe_memory_settle_test PRIVATE ${CMAKE_SOURCE_DIR}/core/src/io)
add_test(NAME memory_settle COMMAND bmoe_memory_settle_test)

add_executable(bmoe_cache_brake_test cache_brake_test.cpp)
target_link_libraries(bmoe_cache_brake_test PRIVATE bmoe_core)
add_test(NAME cache_brake COMMAND bmoe_cache_brake_test)

# The order a refused context is asked for again: pure policy, no llama.cpp.
add_executable(bmoe_context_fallback_test context_fallback_test.cpp)
target_link_libraries(bmoe_context_fallback_test PRIVATE bmoe_core)
add_test(NAME context_fallback COMMAND bmoe_context_fallback_test)

# Which contexts a session closes, and which it leaves because their backend can no longer be waited for
# (core/src/engine/context_close.h). No model.
add_executable(bmoe_context_close_test context_close_test.cpp)
target_link_libraries(bmoe_context_close_test PRIVATE bmoe_core)
add_test(NAME context_close COMMAND bmoe_context_close_test)

# Every native placement borrows the same open's cancellation flag; no model or backend needed.
add_executable(bmoe_opening_stop_test opening_stop_test.cpp)
target_include_directories(bmoe_opening_stop_test PRIVATE ${CMAKE_SOURCE_DIR}/core/include)
add_test(NAME opening_stop COMMAND bmoe_opening_stop_test)

# The knob trial's A/B policy (core/src/engine/knob_trial.h) on synthetic decode steps - noise, a real
# win, a tie inside the margin, drift, an outlier window, the cache settling - and the record its
# verdict is kept as (bmoe/measured_knobs.h). Pure policy, no model.
add_executable(bmoe_knob_trial_test knob_trial_test.cpp)
target_link_libraries(bmoe_knob_trial_test PRIVATE bmoe_core)
add_test(NAME knob_trial COMMAND bmoe_knob_trial_test)

