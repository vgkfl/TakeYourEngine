# Reviewed offline input: upstream Jolt 5.6.0, e77f175595e64cb44218cc9d9d56fc365ad0e36a.
# Source archive SHA256: 1f32328fb763135de10a244568d6ccb2ed9b1e6593fafe6dc6db5b2719d330bd.
# Configuration/build never downloads dependencies.
include_guard(GLOBAL)
get_filename_component(_tye_jolt_repo "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(TYE_JOLT_SOURCE_DIR
    "${_tye_jolt_repo}/.cache/third-party/jolt/5.6.0/JoltPhysics-e77f175595e64cb44218cc9d9d56fc365ad0e36a"
    CACHE PATH "Reviewed local Jolt 5.6.0 sources")
set(TYE_JOLT_ARCHIVE "${_tye_jolt_repo}/.cache/third-party/jolt/5.6.0/source.tar.gz"
    CACHE FILEPATH "Official pinned Jolt source archive, retained for offline verification")
find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${_tye_jolt_repo}/tools/build/prepare_jolt.py"
    --verify --source "${TYE_JOLT_SOURCE_DIR}" --archive "${TYE_JOLT_ARCHIVE}"
    RESULT_VARIABLE _tye_jolt_verified OUTPUT_VARIABLE _tye_jolt_verification ERROR_VARIABLE _tye_jolt_error)
if(NOT _tye_jolt_verified EQUAL 0)
    message(FATAL_ERROR "Offline Jolt input verification failed: ${_tye_jolt_error}\nRun tools/build/prepare_jolt.py explicitly; see docs/modules/Physics.md")
endif()
foreach(_input IN ITEMS Jolt/Jolt.h LICENSE Build/CMakeLists.txt)
    if(NOT EXISTS "${TYE_JOLT_SOURCE_DIR}/${_input}")
        message(FATAL_ERROR "Missing offline Jolt 5.6.0 input: ${TYE_JOLT_SOURCE_DIR}/${_input}; see docs/modules/Physics.md")
    endif()
endforeach()
file(SHA256 "${TYE_JOLT_SOURCE_DIR}/Jolt/Jolt.h" _tye_jolt_header)
file(SHA256 "${TYE_JOLT_SOURCE_DIR}/LICENSE" _tye_jolt_license)
file(SHA256 "${TYE_JOLT_SOURCE_DIR}/Build/CMakeLists.txt" _tye_jolt_build)
if(NOT _tye_jolt_header STREQUAL "89c813bf878553fbb8c328d424c287de833bdda32a88ec4e9cf961af5a071c93" OR
   NOT _tye_jolt_license STREQUAL "800abe35d64ad9defd636ff1ee8c961e06f0ebca3ef8d10083e8aa0e8ef86ac3" OR
   NOT _tye_jolt_build STREQUAL "0dca39876ddad61e23e62a1d279b04cbe7eeffdc1762a06227628bf3d89a9da0")
    message(FATAL_ERROR "Jolt input does not match reviewed 5.6.0 sources")
endif()
set(JPH_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(OVERRIDE_CXX_FLAGS OFF CACHE BOOL "" FORCE)
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
set(CROSS_PLATFORM_DETERMINISTIC ON CACHE BOOL "" FORCE)
set(CPP_EXCEPTIONS_ENABLED ON CACHE BOOL "" FORCE)
set(CPP_RTTI_ENABLED ON CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
set(ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_OBJECT_STREAM OFF CACHE BOOL "" FORCE)
set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(PROFILER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
foreach(_option IN ITEMS JPH_USE_DX12 JPH_USE_VK JPH_USE_MTL JPH_USE_CPU_COMPUTE
        USE_AVX USE_AVX2 USE_AVX512 USE_F16C USE_FMADD USE_LZCNT USE_TZCNT
        TARGET_UNIT_TESTS TARGET_HELLO_WORLD TARGET_PERFORMANCE_TEST TARGET_SAMPLES TARGET_VIEWER)
    set(${_option} OFF CACHE BOOL "" FORCE)
endforeach()
add_subdirectory("${TYE_JOLT_SOURCE_DIR}/Build" "${CMAKE_BINARY_DIR}/third-party/jolt" EXCLUDE_FROM_ALL)
set_target_properties(Jolt PROPERTIES POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES TYE_PLATFORM_LIBRARY TRUE)
