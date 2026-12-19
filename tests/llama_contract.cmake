# The backend entry points the engine asks for by name (core/src/util/backend_procs.h) are still
# exported by the pinned llama.cpp. A lookup by name returns null for a name no backend has, and the
# engine then goes on without the feature, so a rename upstream would pass every build and gate that
# does not happen to load that backend. This reads each name from the header and finds it, quoted as a
# registry spells it, in ggml's backend sources.
#
#   cmake -DHEADER=<backend_procs.h> -DGGML_SRC=<third_party/llama.cpp/ggml/src> -P llama_contract.cmake

if(NOT EXISTS "${HEADER}" OR NOT IS_DIRECTORY "${GGML_SRC}")
    message(FATAL_ERROR "llama_contract: HEADER and GGML_SRC must name the header and ggml's sources")
endif()

file(STRINGS "${HEADER}" _decls REGEX "inline constexpr const char \\* k_[a-z0-9_]+ = \"[a-z0-9_]+\";")
if(NOT _decls)
    message(FATAL_ERROR "llama_contract: no names read from ${HEADER}: its declarations changed shape")
endif()

file(GLOB_RECURSE _sources "${GGML_SRC}/*.c" "${GGML_SRC}/*.cpp" "${GGML_SRC}/*.cu" "${GGML_SRC}/*.m")
set(_text "")
foreach(_f IN LISTS _sources)
    file(READ "${_f}" _t)
    string(APPEND _text "${_t}")
endforeach()

set(_missing "")
set(_count 0)
foreach(_decl IN LISTS _decls)
    string(REGEX REPLACE ".*= \"([a-z0-9_]+)\";.*" "\\1" _name "${_decl}")
    math(EXPR _count "${_count} + 1")
    string(FIND "${_text}" "\"${_name}\"" _at)
    if(_at EQUAL -1)
        list(APPEND _missing "${_name}")
    endif()
endforeach()

if(_missing)
    list(JOIN _missing ", " _list)
    message(FATAL_ERROR "llama_contract: the pinned llama.cpp exports no ${_list}: a backend renamed or dropped it, "
                        "and the engine would go on without it. Follow the rename in core/src/util/backend_procs.h.")
endif()
message(STATUS "llama_contract: ${_count} backend entry points found in the pinned llama.cpp")
