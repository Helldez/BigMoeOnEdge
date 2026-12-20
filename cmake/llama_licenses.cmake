# Every third-party licence the pinned llama.cpp brings into this build is reproduced in
# THIRD_PARTY_LICENSES, or the configure stops. Included by the top-level CMakeLists right after
# llama.cpp's subdirectory, so what is read below is what llama.cpp's CMake has settled for this
# build: its backends, its vendored libraries and the files they download.
#
# llama.cpp keeps its licences in two places, and both are read here instead of a list of names:
#   - license_add_file() (cmake/license.cmake) registers, in the global LICENSE_TEXT, the licence of
#     each library a build of its takes in, under a title "License for <name>". A component that only
#     some builds take in (a downloaded kernel library, a fetched runtime) is registered only by
#     those builds: such a section must exist in THIRD_PARTY_LICENSES, its title starting with
#     <name>, before a build that takes it in configures.
#   - licenses/LICENSE-<id> holds the licence of a library that is linked in without registering it
#     (Vulkan's shader compiler, the JSON library). THIRD_PARTY_LICENSES names each such file by its
#     path, third_party/llama.cpp/licenses/LICENSE-<id>, beside the text it reproduces.
#
# A bump that adds either kind fails here with the name to add, instead of shipping a binary whose
# notice is missing: the Adreno kernel library went out in one archive that way.

set(_bmoe_licenses_file "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_LICENSES")
set(_bmoe_llama_dir "${CMAKE_CURRENT_SOURCE_DIR}/third_party/llama.cpp")

# The section titles: the first non-empty line after a rule of dashes.
file(STRINGS "${_bmoe_licenses_file}" _bmoe_license_lines)
set(_bmoe_license_titles "")
set(_bmoe_after_rule OFF)
foreach(_line IN LISTS _bmoe_license_lines)
    if(_line MATCHES "^-----+$")
        set(_bmoe_after_rule ON)
    elseif(_bmoe_after_rule AND NOT _line STREQUAL "")
        list(APPEND _bmoe_license_titles "${_line}")
        set(_bmoe_after_rule OFF)
    endif()
endforeach()
file(READ "${_bmoe_licenses_file}" _bmoe_license_text)

set(_bmoe_missing_licenses "")

# A title is the line license_add_file() writes before a licence's text, underlined with "=": the
# same words inside a licence's own text are not one.
get_property(_bmoe_registered GLOBAL PROPERTY LICENSE_TEXT)
string(REGEX MATCHALL "License for [^\n]+\n=+\n" _bmoe_registered_titles "${_bmoe_registered}")
foreach(_title IN LISTS _bmoe_registered_titles)
    string(REGEX REPLACE "^License for ([^\n]+)\n.*$" "\\1" _name "${_title}")
    set(_found OFF)
    foreach(_section IN LISTS _bmoe_license_titles)
        string(FIND "${_section}" "${_name}" _at)
        if(_at EQUAL 0)
            set(_found ON)
            break()
        endif()
    endforeach()
    if(NOT _found)
        list(APPEND _bmoe_missing_licenses "a section titled \"${_name}\" (registered by llama.cpp for this build)")
    endif()
endforeach()

file(GLOB _bmoe_license_files RELATIVE "${_bmoe_llama_dir}" "${_bmoe_llama_dir}/licenses/LICENSE-*")
foreach(_file IN LISTS _bmoe_license_files)
    string(FIND "${_bmoe_license_text}" "third_party/llama.cpp/${_file}" _at)
    if(_at EQUAL -1)
        list(APPEND _bmoe_missing_licenses "the text of third_party/llama.cpp/${_file}, named by that path")
    endif()
endforeach()

if(_bmoe_missing_licenses)
    list(JOIN _bmoe_missing_licenses "\n  - " _bmoe_missing_text)
    message(FATAL_ERROR "THIRD_PARTY_LICENSES lacks a licence this build of llama.cpp carries:\n  - ${_bmoe_missing_text}\n"
                        "Reproduce it there (see cmake/llama_licenses.cmake), or turn off the llama.cpp option that "
                        "takes the component in.")
endif()
