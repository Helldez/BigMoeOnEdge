# What every front-end does the same way: where a person's data goes (user_dirs.h), so a model's
# measurements kept by one are read by the others, and what the compute backends are told before they
# load (backend_env.h), so every front-end starts them alike. bmoe-cli, bmoe-server and the apps link it.
add_library(bmoe_frontend STATIC user_dirs.cpp backend_env.cpp)
target_include_directories(bmoe_frontend PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(bmoe_frontend PUBLIC cxx_std_17)
if(WIN32)
    target_link_libraries(bmoe_frontend PUBLIC shell32 ole32)
endif()

# The backend packs installed in the data folder (installed_packs.h): the server installs them, and the
# server and the CLI load them. Not in bmoe_frontend: it reads the engine's version and nlohmann/json.
if(BMOE_HAVE_LLAMA)
    add_library(bmoe_installed_packs STATIC installed_packs.cpp)
    target_link_libraries(bmoe_installed_packs PUBLIC bmoe_frontend PRIVATE bmoe_core)
    target_include_directories(bmoe_installed_packs SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/third_party/llama.cpp/vendor)
endif()

# Only the server and CLI load compute modules. The desktop supervisor also uses
# bmoe_frontend but must not link the engine or its driver dependencies.
if(BMOE_HAVE_LLAMA)
    add_library(bmoe_backend_start STATIC backend_start.cpp)
    target_link_libraries(bmoe_backend_start PUBLIC bmoe_frontend PRIVATE bmoe_core)
    target_include_directories(bmoe_backend_start PRIVATE ${CMAKE_SOURCE_DIR}/core/src/io)
    if(BMOE_BACKEND_MODULES AND NOT ANDROID AND NOT IOS)
        target_compile_definitions(bmoe_backend_start PRIVATE BMOE_PROBE_MODULES=1)
    endif()
endif()
