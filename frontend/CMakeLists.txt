# What every front-end does the same way: where a person's data goes (user_dirs.h), so a model's
# measurements kept by one are read by the others; what the compute backends are told before they
# load (backend_env.h), so every front-end starts them alike; and what a start asks about a backend
# module whose load may never return before it loads it (probe_backends.h), so a front-end's
# decision and its load stay one decision. bmoe-cli, bmoe-server and the apps link it.
add_library(bmoe_frontend STATIC user_dirs.cpp backend_env.cpp probe_backends.cpp)
target_include_directories(bmoe_frontend PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(bmoe_frontend PUBLIC cxx_std_17)
# The module list is core's (bmoe/probe.h) and the child runs through platform_io's run_self: the
# deciding and the remembering are a front-end's, the asking about modules goes through the engine's
# own ports. No cycle: core does not link this.
target_link_libraries(bmoe_frontend PUBLIC bmoe_core)
if(WIN32)
    target_link_libraries(bmoe_frontend PUBLIC shell32 ole32)
endif()
