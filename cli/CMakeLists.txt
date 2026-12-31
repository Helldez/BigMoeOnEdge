# The CLI as a library (cli.h) beside its main(), so the tests drive its flags and its line protocol.
add_library(bmoe_cli_lib STATIC
    cli_args.cpp
    cli_env.cpp
    cli_session.cpp
    cli_ppl.cpp
    cli_plan.cpp
)
target_link_libraries(bmoe_cli_lib PUBLIC bmoe_core bmoe_backend_start bmoe_installed_packs)
target_include_directories(bmoe_cli_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# nlohmann/json reads the session's request lines: upstream's code, upstream's warnings.
target_include_directories(bmoe_cli_lib SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/third_party/llama.cpp/vendor)

# On iOS the harness (examples/ios/harness) compiles main.cpp into an app over this library instead.
if(NOT IOS)
    add_executable(bmoe-cli main.cpp)
    target_link_libraries(bmoe-cli PRIVATE bmoe_cli_lib bmoe_core bmoe_frontend)
    bmoe_utf8_process(bmoe-cli)
endif()
