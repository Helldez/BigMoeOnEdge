# What the pinned llama.cpp builds for, taken from its own build: no target list is written in this
# repository. Included by the top-level CMakeLists right after llama.cpp's subdirectory, so every
# value below is the one llama.cpp's CMake has already settled.
#
# llama.cpp's own release passes no architecture list for these two backends: CUDA builds ggml's
# default list, and the Hexagon release builds and installs every DSP skel ggml-hexagon declares.
# We read the same two things, from the same place, instead of copying them. A hand-written copy
# fell behind once: it ended at v81 while the backend asked a v85 phone for libggml-htp-v85.so, and
# that phone ran on the CPU with nothing in the log (#767).

set(_bmoe_ggml_src "${CMAKE_CURRENT_SOURCE_DIR}/third_party/llama.cpp/ggml/src")

# --- Hexagon: one DSP skel per NPU generation ggml-hexagon declares --------------------------------
#
# The skels are ExternalProjects, and llama.cpp is EXCLUDE_FROM_ALL here, so nothing builds them
# unless asked. `bmoe-htp-skels` asks for all of them, from ggml-hexagon's own list (HTP_PROJECTS),
# and htp-skels.txt names the files it makes (HTP_SKELS, the list upstream installs), relative to
# the build folder, for the packaging steps to copy and check: they never name a generation.
if(TARGET ggml-hexagon)
    get_directory_property(_bmoe_htp_projects DIRECTORY "${_bmoe_ggml_src}/ggml-hexagon" DEFINITION HTP_PROJECTS)
    get_directory_property(_bmoe_htp_skels DIRECTORY "${_bmoe_ggml_src}/ggml-hexagon" DEFINITION HTP_SKELS)
    if(NOT _bmoe_htp_projects OR NOT _bmoe_htp_skels)
        message(FATAL_ERROR "ggml-hexagon declares no DSP skels (HTP_PROJECTS / HTP_SKELS are empty): "
                            "llama.cpp changed how it builds them, and this file must follow")
    endif()
    add_custom_target(bmoe-htp-skels)
    add_dependencies(bmoe-htp-skels ${_bmoe_htp_projects})
    set(_bmoe_htp_list "")
    foreach(_skel IN LISTS _bmoe_htp_skels)
        file(RELATIVE_PATH _rel "${CMAKE_BINARY_DIR}" "${_skel}")
        string(APPEND _bmoe_htp_list "${_rel}\n")
    endforeach()
    file(WRITE "${CMAKE_BINARY_DIR}/htp-skels.txt" "${_bmoe_htp_list}")
    message(STATUS "bmoe: Hexagon DSP skels from ggml-hexagon: ${_bmoe_htp_projects}")
endif()

# --- Libraries a backend downloads at configure, shipped beside it --------------------------------
#
# The OpenCL backend loads a vendor's precompiled kernel library from beside itself where the vendor
# publishes one for the target (ggml-opencl's ADRENO_BIN_KERNELS_PACKAGE); llama.cpp downloads it at
# configure, checks its hash, and copies it and its licence (LICENSE-*.txt) into the binaries'
# folder. A failed download is only a warning there, so two builds of one tag could ship different
# backends: here a build for a target the library is published for stops instead. bundled-libs.txt
# names what was fetched, for the packaging steps to copy beside the backends unchanged (it is not
# ours to strip) and to check; each licence beside it travels with it.
set(_bmoe_bundled "")
if(TARGET ggml-opencl)
    set(_bmoe_ocl_dir "${_bmoe_ggml_src}/ggml-opencl")
    get_directory_property(_bmoe_ocl_package DIRECTORY "${_bmoe_ocl_dir}" DEFINITION ADRENO_BIN_KERNELS_PACKAGE)
    get_directory_property(_bmoe_ocl_lib DIRECTORY "${_bmoe_ocl_dir}" DEFINITION ADRENO_BIN_KERNELS_LIB)
    get_directory_property(_bmoe_ocl_lib_name DIRECTORY "${_bmoe_ocl_dir}" DEFINITION ADRENO_BIN_KERNELS_LIB_NAME)
    if(GGML_OPENCL_USE_ADRENO_BIN_KERNELS AND GGML_OPENCL_ADRENO_BIN_KERNELS_FETCH AND _bmoe_ocl_package)
        if(NOT _bmoe_ocl_lib OR NOT EXISTS "${_bmoe_ocl_lib}")
            message(FATAL_ERROR "the OpenCL backend's kernel library ${_bmoe_ocl_package} was not fetched (see the "
                                "warning above): a build for this target ships it. Configure again once it can be "
                                "downloaded, or pass -DGGML_OPENCL_ADRENO_BIN_KERNELS_FETCH=OFF for a build without it")
        endif()
        list(APPEND _bmoe_bundled "${_bmoe_ocl_lib_name}")
        message(STATUS "bmoe: the OpenCL backend ships with ${_bmoe_ocl_package}")
    endif()
endif()
list(JOIN _bmoe_bundled "\n" _bmoe_bundled_text)
if(_bmoe_bundled_text)
    string(APPEND _bmoe_bundled_text "\n")
endif()
file(WRITE "${CMAKE_BINARY_DIR}/bundled-libs.txt" "${_bmoe_bundled_text}")

# --- CUDA: ggml's architectures, each also as machine code ----------------------------------------
#
# ggml ships some architectures as PTX only (`XX-virtual`). PTX is compiled by the driver when the
# module loads, which only a driver as new as the toolkit can do (R575 for CUDA 12.9), so a Turing
# card on Debian's R550 lost CUDA (#694). Machine code runs on any driver the toolkit supports, so
# each PTX-only architecture is built as both (`XX`). And where ggml builds Pascal at all, the P100's
# sm_60 too: machine code runs only on its own major architecture at the same or a later minor, so
# nothing in ggml's list runs on a P100 as machine code, and it misses sm_60's FP16 intrinsics on
# Maxwell's PTX. A source build for sm_60 ran Qwen3.6-35B-A3B at 42-47 tok/s on a rented P100.
#
# Only for the shipped pack (BMOE_CUDA_PACK, which gpu-modules.yml sets): the machine code for every
# architecture multiplies the compile time, which a build for one's own card does not need. And only
# ggml's default list is changed: an explicit -DCMAKE_CUDA_ARCHITECTURES, or GGML_NATIVE's build for
# the GPUs present, is left as given. The list is read from the ggml-cuda target, after ggml has
# settled it.
option(BMOE_CUDA_PACK "Build the CUDA module as the shipped pack: every architecture also as machine code" OFF)
if(BMOE_CUDA_PACK AND TARGET ggml-cuda AND (BMOE_CUDA_ARCHS_GIVEN OR GGML_NATIVE))
    message(FATAL_ERROR "BMOE_CUDA_PACK reshapes ggml's default CUDA list: leave CMAKE_CUDA_ARCHITECTURES unset and GGML_NATIVE off")
endif()
if(BMOE_CUDA_PACK AND TARGET ggml-cuda)
    get_target_property(_bmoe_cuda_ggml ggml-cuda CUDA_ARCHITECTURES)
    set(_bmoe_cuda "")
    set(_bmoe_cuda_majors "")
    foreach(_arch IN LISTS _bmoe_cuda_ggml)
        string(REPLACE "-virtual" "" _arch "${_arch}")
        list(APPEND _bmoe_cuda "${_arch}")
        # The bare number, for the Pascal test below: 61-real, 120a-real -> 61, 120.
        string(REPLACE "-real" "" _num "${_arch}")
        string(REPLACE "a" "" _num "${_num}")
        string(REPLACE "f" "" _num "${_num}")
        list(APPEND _bmoe_cuda_majors "${_num}")
    endforeach()
    if("61" IN_LIST _bmoe_cuda_majors AND NOT "60" IN_LIST _bmoe_cuda_majors)
        list(APPEND _bmoe_cuda "60-real")
    endif()
    set_target_properties(ggml-cuda PROPERTIES CUDA_ARCHITECTURES "${_bmoe_cuda}")
    message(STATUS "bmoe: CUDA architectures ${_bmoe_cuda} (ggml's ${_bmoe_cuda_ggml}, PTX-only ones also as machine code)")
endif()
